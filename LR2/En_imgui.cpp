#include "structure.h" // first, like the rest of the game (winsock2 before windows.h)
#include "En_imgui.h"
#include "En_input.h"
#include "LR2_scene.h"
#include "Unrandomizer_SeedMap5K.h"
#include "Unrandomizer_SeedMap7K.h"

#include <DxLib.h>

#include <d3d9.h>
#include <d3d11.h>

#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

// Declared in imgui_impl_win32.h only inside '#if 0', so it has to be declared here.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

enum class Renderer { None, DX9, DX11 };

game* s_game = nullptr;
std::atomic<bool> s_ready{false};     // ImGui context + Win32 backend are set up
Renderer s_renderer = Renderer::None; // which Direct3D backend is set up
const void* s_device = nullptr;       // device the Direct3D backend was set up with

bool s_visible = false;
bool s_waitingForKey = false;         // "press a key" mode for rebinding the open/close key
int s_newKeyHeld = 0;                 // key just bound as open/close key, until it's released
std::chrono::steady_clock::time_point s_startTime; // when the game finished starting up, for the timer
std::atomic<bool> s_blockMouse{false};
std::atomic<bool> s_blockKeyboard{false};

ImGuiStyle s_baseStyle;
float s_scale = 0.0f;

// Unrandomizer window state (same controls as LR2HackBox's Unrandomizer).
// Kept in memory only: nothing is saved to disk.
struct Unrandomizer {
	std::array<int, 7> laneOrder{ 1, 2, 3, 4, 5, 6, 7 }; // key shown on each column, left to right
	int keymode = 7;            // 5 or 7, follows the selected song
	bool trainerEnabled = false;
	bool trackCurrentRandom = false;
	// Per column: true = number hidden, the column gets any blue or white key (by its colour).
	std::array<bool, 7> colourOnly{};

	struct HistoryEntry {
		std::string title;
		std::string random; // e.g. "2143657"
	};
	std::deque<HistoryEntry> history; // newest first

	// What the trainer last put into the game's forced random ("" = nothing).
	std::string appliedLayout;
	int appliedKeymode = 0;
};
Unrandomizer s_unrandomizer;
constexpr size_t MAX_HISTORY = 500;

// Random results reported by chart loading (possibly from the loading thread),
// picked up on the main thread by ProcessRandomResults.
struct RandomResult {
	int keymode;
	std::string random;
	std::string title;
};
std::mutex s_resultsMutex;
std::vector<RandomResult> s_pendingResults;

int ToggleKey() {
	const int vk = s_game ? s_game->config.system.imguiToggleKey : 0;
	return ImGuiOverlay_IsAllowedToggleKey(vk) ? vk : VK_INSERT;
}

// After a rebind the new key is usually still held down. Keep the game's keyboard
// blocked until it's released, so the game doesn't take that press as its own.
bool NewKeyStillHeld() {
	if (s_newKeyHeld != 0 && (GetAsyncKeyState(s_newKeyHeld) & 0x8000) == 0) s_newKeyHeld = 0;
	return s_newKeyHeld != 0;
}

std::string KeyName(int vk) {
	UINT scanCode = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
	switch (vk) { // keys that need the "extended" flag to get the right name
	case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
	case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
	case VK_DIVIDE: case VK_NUMLOCK: case VK_RCONTROL: case VK_RMENU:
		scanCode |= 0x100;
		break;
	}
	char name[64]{};
	if (scanCode != 0 && GetKeyNameTextA(static_cast<LONG>(scanCode << 16), name, sizeof(name)) > 0) return name;
	return "Key " + std::to_string(vk);
}

void SetVisible(bool visible) {
	if (s_visible == visible) return;
	s_visible = visible;
	s_waitingForKey = false;
	if (!visible) {
		s_blockMouse = false;
		s_blockKeyboard = NewKeyStillHeld();
	}
	// Forget input collected while the window was in the other state.
	ImGuiIO& io = ImGui::GetIO();
	io.ClearEventsQueue();
	io.ClearInputKeys();
}

void ShutdownRenderer() {
	if (s_renderer == Renderer::DX9) ImGui_ImplDX9_Shutdown();
	else if (s_renderer == Renderer::DX11) ImGui_ImplDX11_Shutdown();
	s_renderer = Renderer::None;
	s_device = nullptr;
}

// DxLib calls this before it resets or recreates the Direct3D device
// (skin resolution change, window/fullscreen switch, lost device).
// Let go of the device; EnsureRenderer sets the backend up again on the next frame.
void OnDeviceLost(void*) {
	ShutdownRenderer();
}

bool EnsureRenderer() {
	const int version = GetUseDirect3DVersion();
	const void* device = nullptr;
	if (version == DX_DIRECT3D_11) device = GetUseDirect3D11Device();
	else if (version == DX_DIRECT3D_9 || version == DX_DIRECT3D_9EX) device = GetUseDirect3DDevice9();

	if (device == nullptr) { // software rendering or no device right now
		ShutdownRenderer();
		return false;
	}
	if (s_renderer != Renderer::None && device == s_device) return true;

	ShutdownRenderer();
	if (version == DX_DIRECT3D_11) {
		auto* d3d11Device = static_cast<ID3D11Device*>(const_cast<void*>(device));
		auto* d3d11Context = static_cast<ID3D11DeviceContext*>(const_cast<void*>(GetUseDirect3D11DeviceContext()));
		if (d3d11Context == nullptr || !ImGui_ImplDX11_Init(d3d11Device, d3d11Context)) return false;
		s_renderer = Renderer::DX11;
	}
	else {
		if (!ImGui_ImplDX9_Init(static_cast<IDirect3DDevice9*>(const_cast<void*>(device)))) return false;
		s_renderer = Renderer::DX9;
	}
	s_device = device;
	return true;
}

// Bigger skins (HD, Full HD) get a bigger window, so it looks about the same size on screen.
void UpdateScale(int screenHeight) {
	const float scale = screenHeight > 0 ? std::max(1.0f, screenHeight / 480.0f) : 1.0f;
	if (scale == s_scale) return;
	s_scale = scale;
	ImGuiStyle& style = ImGui::GetStyle();
	style = s_baseStyle;
	style.ScaleAllSizes(scale);
	style.FontScaleMain = scale;
}

LRESULT CALLBACK HookWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	if (!s_ready) return 0;

	const bool isKeyPress = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && (lParam & (1 << 30)) == 0; // ignore key repeat
	if (isKeyPress) {
		const int vk = static_cast<int>(wParam);
		if (s_waitingForKey) {
			// A key that isn't allowed (Escape) is ignored and we keep waiting, so the
			// keyboard stays blocked and the game never sees it. Click the button again to cancel.
			if (ImGuiOverlay_IsAllowedToggleKey(vk)) {
				s_game->config.system.imguiToggleKey = vk;
				s_waitingForKey = false;
				s_newKeyHeld = vk;
			}
			return 0;
		}
		if (vk == ToggleKey()) {
			SetVisible(!s_visible);
			return 0;
		}
	}

	if (!s_visible) return 0;

	switch (msg) {
	// The mouse position is taken from the game instead (it already accounts for
	// window scaling and fullscreen stretching), so don't let ImGui read it from these.
	case WM_MOUSEMOVE:
	case WM_MOUSELEAVE:
	case WM_NCMOUSEMOVE:
	case WM_NCMOUSELEAVE:
		return 0;
	}
	ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
	return 0; // DxLib still handles every message as usual
}

void HelpMarker(const char* text) {
	ImGui::TextDisabled("(?)");
	if (ImGui::IsItemHovered()) {
		ImGui::BeginTooltip();
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
		ImGui::TextUnformatted(text);
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}
}

// Lane order as a number, e.g. 2143657 (only the first 'keymode' columns).
int LaneOrderNumber(const Unrandomizer& u) {
	int number = 0;
	for (int i = 0; i < u.keymode; i++) number = number * 10 + u.laneOrder[i];
	return number;
}

// Whether LR2's random generator can produce this lane order at all.
// With some numbers removed the shown numbers are only placeholders, so there is nothing to check.
bool IsLaneOrderPossible(const Unrandomizer& u) {
	if (std::any_of(u.colourOnly.begin(), u.colourOnly.begin() + u.keymode, [](bool b) { return b; })) return true;
	const int number = LaneOrderNumber(u);
	if (u.keymode == 5) return GetSeed5K(number * 100 + 67) != 0xFFFF;
	return GetSeed7K(number) != 0xFFFF;
}

void SetLaneOrder(Unrandomizer& u, const std::string& order) {
	if (static_cast<int>(order.size()) != u.keymode) return;
	std::array<int, 7> newOrder{ 1, 2, 3, 4, 5, 6, 7 };
	for (int i = 0; i < u.keymode; i++) {
		const int key = order[i] - '0';
		if (key < 1 || key > u.keymode) return;
		newOrder[i] = key;
	}
	u.laneOrder = newOrder;
	u.colourOnly = {};
}

void ResetLanes(Unrandomizer& u) {
	u.laneOrder = { 1, 2, 3, 4, 5, 6, 7 };
	u.colourOnly = {};
}

// The lane buttons in OpenLR2's /random format, e.g. "2143657", or with some numbers
// removed "2w4bw5w" (b = any blue key, w = any white key, by the button's colour).
std::string TrainerLayoutString(const Unrandomizer& u) {
	std::string layout;
	for (int i = 0; i < u.keymode; i++) {
		if (u.colourOnly[i]) layout += (u.laneOrder[i] % 2 == 0) ? 'b' : 'w';
		else layout += static_cast<char>('0' + u.laneOrder[i]);
	}
	return layout;
}

// Put the trainer's lane order into the game's forced random (the same setting /random uses),
// or take it out again when the trainer is turned off. Only touches the game when something changed.
void ApplyTrainer(Unrandomizer& u) {
	const std::string wanted = u.trainerEnabled ? TrainerLayoutString(u) : std::string();
	if (wanted == u.appliedLayout && (wanted.empty() || u.appliedKeymode == u.keymode)) return;

	gameplay& gp = s_game->gameplay;
	if (!u.appliedLayout.empty()) {
		if (u.appliedKeymode == 5) gp.forceRandomLayout5k.reset();
		else gp.forceRandomLayout7k.reset();
	}
	u.appliedLayout.clear();
	u.appliedKeymode = 0;
	if (wanted.empty()) return;

	if (u.keymode == 5) {
		if (auto layout = KeyLayoutRandomizer<5>::from_string(wanted)) gp.forceRandomLayout5k = *layout;
		else return;
	}
	else {
		if (auto layout = KeyLayoutRandomizer<7>::from_string(wanted)) gp.forceRandomLayout7k = *layout;
		else return;
	}
	u.appliedLayout = wanted;
	u.appliedKeymode = u.keymode;
}

// Add results from chart loading to the history, and follow them with Track Current Random.
void ProcessRandomResults() {
	std::vector<RandomResult> results;
	{
		std::lock_guard lock(s_resultsMutex);
		results.swap(s_pendingResults);
	}
	if (results.empty()) return;

	Unrandomizer& u = s_unrandomizer;
	for (auto& result : results) {
		if (u.trackCurrentRandom) {
			if (result.keymode != u.keymode) {
				u.keymode = result.keymode;
				ResetLanes(u);
			}
			SetLaneOrder(u, result.random);
		}
		u.history.push_front({ std::move(result.title), std::move(result.random) });
		if (u.history.size() > MAX_HISTORY) u.history.pop_back();
	}
	ApplyTrainer(u);
}

void DrawLaneButtons(Unrandomizer& u) {
	ImGui::TextUnformatted("Random Select");
	ImGui::SameLine();
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(196, 196, 196, 255));
	ImGui::TextUnformatted("(drag and drop to reorder lanes)");
	ImGui::PopStyleColor();
	if (ImGui::Button("Mirror")) {
		std::reverse(u.laneOrder.begin(), u.laneOrder.begin() + u.keymode);
		std::reverse(u.colourOnly.begin(), u.colourOnly.begin() + u.keymode);
	}
	ImGui::SameLine();
	if (ImGui::Button("B/W")) {
		// Remove every number, or bring them all back if they are all removed already.
		const bool allRemoved = std::all_of(u.colourOnly.begin(), u.colourOnly.begin() + u.keymode, [](bool b) { return b; });
		std::fill(u.colourOnly.begin(), u.colourOnly.begin() + u.keymode, !allRemoved);
	}
	ImGui::SameLine();
	HelpMarker("A key without a number becomes a random 'blue' or 'white' key (by its colour) rather than a specific number.\n\n"
		"B/W: remove all numbers, or bring them all back.\n"
		"Right click a key: remove or bring back just that key's number.");

	const ImVec2 buttonSize(50.0f * s_scale, 80.0f * s_scale);
	for (int i = 0; i < u.keymode; i++) {
		ImGui::PushID(i);
		if (i > 0) ImGui::SameLine();
		const bool isBlue = u.laneOrder[i] % 2 == 0;
		ImGui::PushStyleColor(ImGuiCol_Button, isBlue ? IM_COL32(0, 0, 139, 255) : IM_COL32(230, 230, 230, 255));
		ImGui::PushStyleColor(ImGuiCol_Text, isBlue ? IM_COL32(230, 230, 230, 255) : IM_COL32(49, 49, 49, 255));
		// A colour-only key just shows its colour, without a number.
		const std::string label = u.colourOnly[i] ? std::string() : std::to_string(u.laneOrder[i]);
		ImGui::Button(label.c_str(), buttonSize);
		ImGui::PopStyleColor(2);
		if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) u.colourOnly[i] = !u.colourOnly[i];

		if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
			ImGui::SetDragDropPayload("OLR2_LANE", &i, sizeof(int));
			if (u.colourOnly[i]) ImGui::TextUnformatted(u.laneOrder[i] % 2 == 0 ? "blue" : "white");
			else ImGui::Text("%d", u.laneOrder[i]);
			ImGui::EndDragDropSource();
		}
		if (ImGui::BeginDragDropTarget()) {
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("OLR2_LANE")) {
				const int from = *static_cast<const int*>(payload->Data);
				if (from >= 0 && from < u.keymode) {
					std::swap(u.laneOrder[i], u.laneOrder[from]);
					std::swap(u.colourOnly[i], u.colourOnly[from]);
				}
			}
			ImGui::EndDragDropTarget();
		}
		ImGui::PopID();
	}
}

void DrawRandomHistory(Unrandomizer& u, float width) {
	const bool open = ImGui::TreeNode("Random History");
	ImGui::SameLine();
	HelpMarker("Double click the contents of a row to select it as the current random");
	if (!open) return;

	const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
		| ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchSame;
	const float height = ImGui::GetTextLineHeightWithSpacing() * 8;
	if (ImGui::BeginTable("RandomHistory", 2, flags, ImVec2(width, height))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Song Title");
		ImGui::TableSetupColumn("Random");
		ImGui::TableHeadersRow();
		std::string selected;
		for (const auto& entry : u.history) {
			ImGui::TableNextRow();
			for (int column = 0; column < 2; column++) {
				ImGui::TableSetColumnIndex(column);
				ImGui::TextUnformatted(column == 0 ? entry.title.c_str() : entry.random.c_str());
				if (ImGui::IsItemHovered()) {
					ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(110, 90, 20, 255));
					if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) selected = entry.random;
				}
			}
		}
		ImGui::EndTable();
		if (!selected.empty()) SetLaneOrder(u, selected);
	}
	ImGui::TreePop();
}

void DrawUnrandomizer() {
	Unrandomizer& u = s_unrandomizer;

	const int songKeymode = s_game->sSelect.metaSelected.keymode;
	if (songKeymode != 0 && songKeymode != 5 && songKeymode != 7) {
		ImGui::TextUnformatted("Only 7K and 5K mode is currently implemented.");
		u.trainerEnabled = false;
		ApplyTrainer(u);
		return;
	}
	// Follow the selected song's key mode (0 = nothing selected: keep the last one).
	if (songKeymode != 0 && songKeymode != u.keymode) {
		u.keymode = songKeymode;
		ResetLanes(u);
	}

	DrawLaneButtons(u);
	const ImGuiStyle& style = ImGui::GetStyle();
	const float lanesWidth = u.keymode * 50.0f * s_scale + (u.keymode - 1) * style.ItemSpacing.x;
	DrawRandomHistory(u, std::max(lanesWidth, 300.0f * s_scale));

	ImGui::TextUnformatted("Controls");
	if (!IsLaneOrderPossible(u)) {
		ImGui::TextUnformatted("This arrange is missing from the seed map...");
		u.trainerEnabled = false;
	}
	else {
		ImGui::Checkbox("Trainer Enabled", &u.trainerEnabled);
	}
	ImGui::SameLine();
	HelpMarker("When enabled the RANDOM play option will produce the selected random until disabled.\n\n"
		"The selected random can be changed and the trainer toggled on or off between quick retries without needing to return to song select");
	ImGui::Checkbox("Track Current Random", &u.trackCurrentRandom);
	ImGui::SameLine();
	HelpMarker("While enabled, this option will update the key display to reflect the current random");

	ApplyTrainer(u);
}

void DrawWindows() {
	ImGui::SetNextWindowPos(ImVec2(16.0f * s_scale, 16.0f * s_scale), ImGuiCond_FirstUseEver);
	bool open = true;
	if (ImGui::Begin("OpenLR2", &open, ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Open/close key:");
		ImGui::SameLine();
		std::string label = s_waitingForKey ? std::string("Press a key (click to cancel)") : KeyName(ToggleKey());
		label += "##togglekey";
		if (ImGui::Button(label.c_str())) s_waitingForKey = !s_waitingForKey;

		// How long the game has been running (HH:MM:SS), on the right end of this line.
		const long long seconds = std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::steady_clock::now() - s_startTime).count();
		char uptime[32];
		std::snprintf(uptime, sizeof(uptime), "%02lld:%02lld:%02lld", seconds / 3600, (seconds / 60) % 60, seconds % 60);
		ImGui::SameLine();
		const float freeSpace = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(uptime).x;
		if (freeSpace > 0.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + freeSpace);
		ImGui::TextUnformatted(uptime);

		if (ImGui::CollapsingHeader("Unrandomizer", ImGuiTreeNodeFlags_DefaultOpen)) DrawUnrandomizer();
	}
	ImGui::End();
	if (!open) SetVisible(false);
}

// ImGui's built-in font has no Japanese letters, so song titles would show as "???".
// Merge in a Japanese font that Windows already has (nothing is added to the game folder).
void LoadFonts(ImGuiIO& io) {
	io.Fonts->AddFontDefault();
	char windowsDir[MAX_PATH]{};
	const UINT length = GetWindowsDirectoryA(windowsDir, MAX_PATH);
	if (length == 0 || length >= MAX_PATH) return;
	for (const char* fontFile : { "meiryo.ttc", "msgothic.ttc", "YuGothM.ttc" }) {
		const std::string path = std::string(windowsDir) + "\\Fonts\\" + fontFile;
		if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
		ImFontConfig config;
		config.MergeMode = true;
		if (io.Fonts->AddFontFromFileTTF(path.c_str(), 0.0f, &config) != nullptr) return;
	}
}

} // namespace

void ImGuiOverlay_Init(game* g) {
	s_game = g;
	s_startTime = std::chrono::steady_clock::now();
	const HWND hWnd = GetMainWindowHandle();
	if (hWnd == nullptr) return;

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr; // no imgui.ini in the game folder
	io.LogFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange; // the game manages the cursor
	io.MouseDrawCursor = false;
	ImGui::StyleColorsDark();
	s_baseStyle = ImGui::GetStyle();
	LoadFonts(io);

	if (!ImGui_ImplWin32_Init(hWnd)) {
		ImGui::DestroyContext();
		return;
	}
	s_ready = true;
	SetGraphicsDeviceLostCallbackFunction(OnDeviceLost, nullptr);
	SetHookWinProc(HookWndProc);
}

void ImGuiOverlay_Shutdown() {
	if (!s_ready) return;
	SetHookWinProc(nullptr);
	SetGraphicsDeviceLostCallbackFunction(nullptr, nullptr);
	ShutdownRenderer();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();
	s_ready = false;
	s_visible = false;
	s_blockMouse = false;
	s_blockKeyboard = false;
}

void ImGuiOverlay_Render() {
	// Runs even while the window is closed, so history and tracking keep up.
	if (s_ready) ProcessRandomResults();

	if (!s_ready || !s_visible || !EnsureRenderer()) {
		s_blockMouse = false;
		s_blockKeyboard = s_waitingForKey || NewKeyStillHeld();
		return;
	}

	// Finish the game's pending drawing, then draw on the game's back screen.
	RenderVertex();
	const int prevDrawScreen = GetDrawScreen();
	const bool switchedScreen = prevDrawScreen != DX_SCREEN_BACK;
	if (switchedScreen) SetDrawScreen(DX_SCREEN_BACK);
	RefreshDxLibDirect3DSetting();

	if (s_renderer == Renderer::DX9) ImGui_ImplDX9_NewFrame();
	else ImGui_ImplDX11_NewFrame();
	ImGui_ImplWin32_NewFrame();

	// Work in the game's own screen size and mouse coordinates, like the skin does.
	ImGuiIO& io = ImGui::GetIO();
	int screenW = 0, screenH = 0;
	GetDrawScreenSize(&screenW, &screenH);
	io.DisplaySize = ImVec2(static_cast<float>(screenW), static_cast<float>(screenH));
	int mouseX = 0, mouseY = 0;
	GetSkinMousePoint(&mouseX, &mouseY);
	io.AddMousePosEvent(static_cast<float>(mouseX), static_cast<float>(mouseY));
	UpdateScale(screenH);

	ImGui::NewFrame();
	DrawWindows();
	// The skin's own cursor is drawn under the window, so draw ImGui's cursor
	// while the mouse is over the window or something in it is being dragged.
	io.MouseDrawCursor = s_visible && (ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) || ImGui::IsAnyItemActive());
	ImGui::Render();

	if (s_renderer == Renderer::DX9) {
		auto* device = static_cast<IDirect3DDevice9*>(const_cast<void*>(s_device));
		// DxLib may or may not be inside BeginScene here. If it isn't, open a scene just for ImGui.
		const bool beganScene = SUCCEEDED(device->BeginScene());
		ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
		if (beganScene) device->EndScene();
	}
	else {
		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
	}

	// Put DxLib's Direct3D state back the way it expects it.
	RefreshDxLibDirect3DSetting();
	if (switchedScreen) SetDrawScreen(prevDrawScreen);

	s_blockMouse = s_visible && io.WantCaptureMouse;
	s_blockKeyboard = (s_visible && (io.WantCaptureKeyboard || s_waitingForKey)) || NewKeyStillHeld();
}

bool ImGuiOverlay_BlocksMouse() {
	return s_blockMouse;
}

bool ImGuiOverlay_BlocksKeyboard() {
	return s_blockKeyboard;
}

void ImGuiOverlay_OnRandomResult(int keymode, int layout, const char* title, const char* subtitle) {
	if (!s_ready || s_game == nullptr) return;
	if (s_game->procSelecter != SCENE_PLAY) return; // only real plays, like LR2HackBox
	if (keymode != 5 && keymode != 7) return;

	std::string random = std::to_string(layout);
	if (static_cast<int>(random.size()) != keymode) return;

	std::string fullTitle = title ? title : "";
	if (subtitle != nullptr && subtitle[0] != '\0') {
		fullTitle += ' ';
		fullTitle += subtitle;
	}
	std::lock_guard lock(s_resultsMutex);
	s_pendingResults.push_back({ keymode, std::move(random), std::move(fullTitle) });
}
