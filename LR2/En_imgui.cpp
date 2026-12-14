#include "structure.h" // first, like the rest of the game (winsock2 before windows.h)
#include "En_imgui.h"
#include "En_discord.h"
#include "En_input.h"
#include "LR2_skinobject.h"
#include "LR2_scene.h"
#include "Unrandomizer_SeedMap5K.h"
#include "Unrandomizer_SeedMap7K.h"
#include "extras/Extras.h"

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
#include <cmath>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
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
		bool operator==(const HistoryEntry&) const = default;
	};
	std::deque<HistoryEntry> history; // newest first
	std::deque<HistoryEntry> pinned;  // newest first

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

// Hit error bar. Hits are judged on the game thread and handed over through
// s_pendingHits; ProcessHits picks them up on the main thread.
struct PendingHit {
	int offset;     // ms, negative = early
	int judge;      // 5 PGREAT, 4 GREAT, 3 GOOD, 2 BAD
	int goodWindow; // judge windows in ms when the hit happened
	int badWindow;
};
std::mutex s_hitsMutex;
std::vector<PendingHit> s_pendingHits; // guarded by s_hitsMutex
bool s_hitsReset = false;              // guarded by s_hitsMutex: a new play started
constexpr size_t MAX_PENDING_HITS = 1024;

struct HitLine {
	int offset;
	int judge;
	double time; // seconds (NowSeconds) when it was shown
};
struct HitError {
	std::deque<HitLine> lines; // oldest first
	double ema = 0.0;          // running average of the offsets
	double shownEma = 0.0;     // where the average marker is drawn ("Smooth average" glides it)
	bool hasEma = false;
	int goodWindow = 120;      // last known judge windows, for the bar's range
	int badWindow = 200;
	bool editing = false;      // "Edit position": show the bar and let it be dragged while the popup is open
	float grabX = 0.0f, grabY = 0.0f; // mouse position relative to the bar centre when the drag started
};
HitError s_hitError;
constexpr size_t MAX_HIT_LINES = 128;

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

ImVec4 RgbToVec4(int rgb, float alpha = 1.0f) {
	return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha);
}

// Put the popup's colours from the config into ImGui's style. ImGui has about 60 colours. They all start
// as its dark theme, and then everything blue follows the accent colour, keeping its shade and transparency.
// A colour that is still the default changes nothing, so the default theme is exactly ImGui's.
void ApplyTheme() {
	const CONFIG_POPUPTHEME& cfg = s_game->config.popupTheme;
	const CONFIG_POPUPTHEME def{};
	ImGuiStyle dark;
	ImGui::StyleColorsDark(&dark);
	ImVec4* colors = dark.Colors;

	if (cfg.accent != def.accent) {
		const ImVec4 from = RgbToVec4(def.accent), to = RgbToVec4(cfg.accent);
		float fromH, fromS, fromV, toH, toS, toV;
		ImGui::ColorConvertRGBtoHSV(from.x, from.y, from.z, fromH, fromS, fromV);
		ImGui::ColorConvertRGBtoHSV(to.x, to.y, to.z, toH, toS, toV);
		for (int i = 0; i < ImGuiCol_COUNT; i++) {
			ImVec4& c = colors[i];
			float h, s, v;
			ImGui::ColorConvertRGBtoHSV(c.x, c.y, c.z, h, s, v);
			if (s < 0.3f || h < 0.5f || h > 0.7f) continue; // not blue
			h += toH - fromH;
			h -= std::floor(h);
			s = std::min(1.0f, s * toS / fromS);
			v = std::min(1.0f, v * toV / fromV);
			ImGui::ColorConvertHSVtoRGB(h, s, v, c.x, c.y, c.z);
		}
	}

	const ImVec4 background = RgbToVec4(cfg.background), text = RgbToVec4(cfg.text);
	if (cfg.background != def.background) {
		auto shade = [&](float change, float alpha) {
			return ImVec4(std::clamp(background.x + change, 0.0f, 1.0f), std::clamp(background.y + change, 0.0f, 1.0f),
				std::clamp(background.z + change, 0.0f, 1.0f), alpha);
		};
		colors[ImGuiCol_WindowBg] = shade(0.0f, colors[ImGuiCol_WindowBg].w);
		colors[ImGuiCol_PopupBg] = shade(0.02f, colors[ImGuiCol_PopupBg].w);
		colors[ImGuiCol_TitleBg] = shade(-0.02f, colors[ImGuiCol_TitleBg].w);
		colors[ImGuiCol_TitleBgCollapsed] = shade(-0.02f, colors[ImGuiCol_TitleBgCollapsed].w);
	}
	if (cfg.text != def.text) {
		colors[ImGuiCol_Text] = text;
		colors[ImGuiCol_InputTextCursor] = text;
	}
	if (cfg.background != def.background || cfg.text != def.text) {
		auto between = [&](float part) { // 0 = background, 1 = text
			return ImVec4(background.x + (text.x - background.x) * part, background.y + (text.y - background.y) * part,
				background.z + (text.z - background.z) * part, 1.0f);
		};
		colors[ImGuiCol_TextDisabled] = between(0.47f);
		colors[ImGuiCol_TableHeaderBg] = between(0.14f);
	}

	std::copy(colors, colors + ImGuiCol_COUNT, s_baseStyle.Colors);
	std::copy(colors, colors + ImGuiCol_COUNT, ImGui::GetStyle().Colors);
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

bool IsPinned(const Unrandomizer& u, const Unrandomizer::HistoryEntry& entry) {
	return std::find(u.pinned.begin(), u.pinned.end(), entry) != u.pinned.end();
}

void TogglePinned(Unrandomizer& u, const Unrandomizer::HistoryEntry& entry) {
	const auto it = std::find(u.pinned.begin(), u.pinned.end(), entry);
	if (it != u.pinned.end()) u.pinned.erase(it);
	else u.pinned.push_front(entry);
}

// The rows of the history or of the pinned randoms. What was clicked is copied, so that the
// lists can be changed once the table is done.
struct RandomTableClicks {
	std::optional<Unrandomizer::HistoryEntry> selected; // double click
	std::optional<Unrandomizer::HistoryEntry> toggled;  // right click: pin or unpin
};

void DrawRandomRows(const Unrandomizer& u, const std::deque<Unrandomizer::HistoryEntry>& entries, bool highlightPinned, RandomTableClicks& clicks) {
	for (const auto& entry : entries) {
		ImGui::TableNextRow();
		if (highlightPinned && IsPinned(u, entry)) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(150, 120, 0, 255));
		for (int column = 0; column < 2; column++) {
			ImGui::TableSetColumnIndex(column);
			ImGui::TextUnformatted(column == 0 ? entry.title.c_str() : entry.random.c_str());
			if (ImGui::IsItemHovered()) {
				ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(110, 90, 20, 255));
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) clicks.selected = entry;
				if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) clicks.toggled = entry;
			}
		}
	}
}

void DrawRandomHistory(Unrandomizer& u) {
	const bool open = ImGui::TreeNode("Random History");
	ImGui::SameLine();
	HelpMarker("Double click the contents of a row to select it as the current random.\n\n"
		"Right click the contents of a row to pin it. Pinned randoms are yellow in the history and also get their own list above it. "
		"Right click again to unpin.\n\n"
		"The history and the pins are cleared when the game closes.");
	if (!open) return;

	const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
		| ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchSame;
	const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
	RandomTableClicks clicks;

	if (!u.pinned.empty()) {
		// As tall as its rows, up to 5. With more it scrolls.
		const bool scrolls = u.pinned.size() > 5;
		const ImGuiTableFlags pinnedFlags = scrolls ? flags | ImGuiTableFlags_ScrollY : flags;
		if (ImGui::BeginTable("PinnedRandoms", 2, pinnedFlags, ImVec2(0.0f, scrolls ? lineHeight * 6 : 0.0f))) {
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("Pinned");
			ImGui::TableSetupColumn("Random");
			ImGui::TableHeadersRow();
			DrawRandomRows(u, u.pinned, false, clicks);
			ImGui::EndTable();
		}
		ImGui::Dummy(ImVec2(0.0f, 4.0f * s_scale));
	}

	if (ImGui::BeginTable("RandomHistory", 2, flags | ImGuiTableFlags_ScrollY, ImVec2(0.0f, lineHeight * 8))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Song Title");
		ImGui::TableSetupColumn("Random");
		ImGui::TableHeadersRow();
		DrawRandomRows(u, u.history, true, clicks);
		ImGui::EndTable();
	}

	if (clicks.selected) SetLaneOrder(u, clicks.selected->random);
	if (clicks.toggled) TogglePinned(u, *clicks.toggled);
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
	DrawRandomHistory(u);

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

double NowSeconds() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - s_startTime).count();
}

// Take the hits judged since the last frame (and a new-play reset) from the game thread.
void ProcessHits() {
	std::vector<PendingHit> hits;
	bool reset = false;
	{
		std::lock_guard lock(s_hitsMutex);
		hits.swap(s_pendingHits);
		reset = s_hitsReset;
		s_hitsReset = false;
	}
	HitError& h = s_hitError;
	if (reset) {
		h.lines.clear();
		h.ema = h.shownEma = 0.0;
		h.hasEma = false;
	}
	if (hits.empty()) return;

	const double alpha = s_game->config.hiterror.emaStrength / 100.0;
	const double now = NowSeconds();
	for (const PendingHit& hit : hits) {
		h.lines.push_back({ hit.offset, hit.judge, now });
		if (h.lines.size() > MAX_HIT_LINES) h.lines.pop_front();
		if (h.hasEma) h.ema = alpha * hit.offset + (1.0 - alpha) * h.ema;
		else h.ema = h.shownEma = hit.offset; // the first hit of a play starts the average
		h.hasEma = true;
		if (hit.goodWindow > 0) h.goodWindow = hit.goodWindow;
		if (hit.badWindow > 0) h.badWindow = hit.badWindow;
	}
}

ImU32 RgbToColor(int rgb, float alpha) {
	const int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
	return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, a);
}

int JudgeColor(const CONFIG_HITERROR& cfg, int judge) {
	switch (judge) {
	case 5: return cfg.colorPgreat;
	case 4: return cfg.colorGreat;
	case 3: return cfg.colorGood;
	default: return cfg.colorBad;
	}
}

// Where the bar is on screen, in the game's screen pixels.
struct BarRect {
	float centreX, centreY, halfWidth, halfHeight;
};
BarRect HitErrorRect(const CONFIG_HITERROR& cfg, const ImVec2& screen) {
	return { screen.x * cfg.x / 10000.0f, screen.y * cfg.y / 10000.0f,
		cfg.width * s_scale / 2.0f, cfg.height * s_scale / 2.0f };
}

// x position of a hit 'offset' ms early (negative) or late (positive) on the bar.
float HitErrorX(const CONFIG_HITERROR& cfg, const BarRect& bar, double offset) {
	const HitError& h = s_hitError;
	const double range = cfg.range == 1 ? h.goodWindow : cfg.range == 2 ? 128.0 : h.badWindow;
	const double t = range > 0.0 ? std::clamp(offset / range, -1.0, 1.0) : 0.0;
	return bar.centreX + static_cast<float>(t) * bar.halfWidth;
}

// Draw the bar. Outside of play (while editing) it shows made-up sample hits.
void DrawHitErrorBar(const CONFIG_HITERROR& cfg, const BarRect& bar, bool sample) {
	HitError& h = s_hitError;
	ImDrawList* drawList = ImGui::GetBackgroundDrawList(); // above the game, below the popup
	const float top = bar.centreY - bar.halfHeight;
	const float bottom = bar.centreY + bar.halfHeight;
	const float halfLine = std::max(1.0f, cfg.thickness * s_scale) / 2.0f;
	auto drawLine = [&](float x, ImU32 color, float halfWidth, float overhang) {
		drawList->AddRectFilled(ImVec2(x - halfWidth, top - overhang), ImVec2(x + halfWidth, bottom + overhang), color);
	};

	if (h.editing && s_visible) {
		drawList->AddRectFilled(ImVec2(bar.centreX - bar.halfWidth, top), ImVec2(bar.centreX + bar.halfWidth, bottom), IM_COL32(0, 0, 0, 110));
		drawList->AddRect(ImVec2(bar.centreX - bar.halfWidth, top), ImVec2(bar.centreX + bar.halfWidth, bottom), IM_COL32(255, 255, 255, 160));
	}

	if (cfg.showLines) {
		if (sample) {
			static constexpr int SAMPLE[][2] = { { -150, 2 }, { -90, 3 }, { -45, 4 }, { -20, 4 }, { -8, 5 },
				{ -2, 5 }, { 5, 5 }, { 13, 5 }, { 30, 4 }, { 70, 3 } };
			for (const auto& s : SAMPLE) drawLine(HitErrorX(cfg, bar, s[0]), RgbToColor(JudgeColor(cfg, s[1]), 1.0f), halfLine, 0.0f);
		}
		else {
			const double now = NowSeconds();
			const double fade = cfg.fadeMs / 1000.0;
			const size_t count = std::min(h.lines.size(), static_cast<size_t>(cfg.lines));
			for (size_t i = h.lines.size() - count; i < h.lines.size(); i++) { // newest drawn last (on top)
				const HitLine& line = h.lines[i];
				const float alpha = static_cast<float>(1.0 - (now - line.time) / fade);
				if (alpha <= 0.0f) continue;
				drawLine(HitErrorX(cfg, bar, line.offset), RgbToColor(JudgeColor(cfg, line.judge), alpha), halfLine, 0.0f);
			}
		}
	}

	drawLine(bar.centreX, IM_COL32(255, 255, 255, 255), halfLine, 0.0f); // perfect timing

	if (cfg.showEma && (sample || h.hasEma)) {
		double shown = 6.0;
		if (!sample) {
			if (cfg.smoothEma) {
				const double step = std::min(1.0, static_cast<double>(ImGui::GetIO().DeltaTime) * 8.0);
				h.shownEma += (h.ema - h.shownEma) * step;
			}
			else {
				h.shownEma = h.ema;
			}
			shown = h.shownEma;
		}
		drawLine(HitErrorX(cfg, bar, shown), RgbToColor(cfg.colorEma, 1.0f), halfLine * 1.5f, 2.0f * s_scale);
	}
}

// "Edit position": an invisible window over the bar that can be dragged with the mouse.
void DragHitErrorBar(CONFIG_HITERROR& cfg, const BarRect& bar, const ImVec2& screen) {
	HitError& h = s_hitError;
	const float padding = 4.0f * s_scale; // easier to grab than the bar itself
	const float halfGrabHeight = std::max(bar.halfHeight, 8.0f * s_scale) + padding;
	const ImVec2 size(2.0f * (bar.halfWidth + padding), 2.0f * halfGrabHeight);
	ImGui::SetNextWindowPos(ImVec2(bar.centreX - size.x / 2.0f, bar.centreY - size.y / 2.0f), ImGuiCond_Always);
	ImGui::SetNextWindowSize(size, ImGuiCond_Always);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus;
	if (ImGui::Begin("##HitErrorDrag", nullptr, flags)) {
		ImGui::InvisibleButton("bar", size);
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		if (ImGui::IsItemActivated()) {
			h.grabX = mouse.x - bar.centreX;
			h.grabY = mouse.y - bar.centreY;
		}
		if (ImGui::IsItemActive() && screen.x > 0.0f && screen.y > 0.0f) {
			cfg.x = std::clamp(static_cast<int>(std::lround((mouse.x - h.grabX) / screen.x * 10000.0f)), 0, 10000);
			cfg.y = std::clamp(static_cast<int>(std::lround((mouse.y - h.grabY) / screen.y * 10000.0f)), 0, 10000);
		}
	}
	ImGui::End();
	ImGui::PopStyleVar(3);
}

// Whether the bar should be on screen this frame.
bool HitErrorVisible() {
	const bool inPlay = s_game->procSelecter == SCENE_PLAY;
	return (s_game->config.hiterror.enabled && inPlay) || (s_visible && s_hitError.editing);
}

void DrawHitError(const ImVec2& screen) {
	if (!HitErrorVisible()) return;
	CONFIG_HITERROR& cfg = s_game->config.hiterror;
	if (s_visible && s_hitError.editing) DragHitErrorBar(cfg, HitErrorRect(cfg, screen), screen);
	DrawHitErrorBar(cfg, HitErrorRect(cfg, screen), s_game->procSelecter != SCENE_PLAY);
}

bool ColorEditRgb(const char* label, int& rgb) {
	float color[3] = { ((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f };
	if (!ImGui::ColorEdit3(label, color, ImGuiColorEditFlags_NoInputs)) return false;
	auto toByte = [](float c) { return static_cast<int>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f)); };
	rgb = (toByte(color[0]) << 16) | (toByte(color[1]) << 8) | toByte(color[2]);
	return true;
}

void DrawThemeSettings() {
	CONFIG_POPUPTHEME& cfg = s_game->config.popupTheme;
	ImGui::PushID("theme");
	ImGui::SeparatorText("Theme");
	bool changed = ColorEditRgb("Accent", cfg.accent);
	ImGui::SameLine();
	changed |= ColorEditRgb("Background", cfg.background);
	ImGui::SameLine();
	changed |= ColorEditRgb("Text", cfg.text);
	ImGui::SameLine();
	HelpMarker("The colours of this window. Click a square to change it.\n\n"
		"Accent: buttons, section headers, sliders, checkboxes and the title bar.\n"
		"Background: the window, and windows like this one.\n"
		"Text: all text. Greyed-out text follows it.");
	// Always white on black with a white border, so it can be read whatever the theme is.
	ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 255));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(64, 64, 64, 255));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(96, 96, 96, 255));
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
	ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(255, 255, 255, 255));
	ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, std::floor(s_scale)));
	const bool reset = ImGui::Button("Reset colours");
	ImGui::PopStyleVar();
	ImGui::PopStyleColor(5); // before ApplyTheme, or this would put the old colours back
	if (reset) {
		cfg = CONFIG_POPUPTHEME{};
		changed = true;
	}
	if (changed) ApplyTheme();
	ImGui::PopID();
}

// How the finished picture is scaled up to the monitor in full screen (openlr2-config.xml <system>).
// Does the same as a skin's own buttons for these (400 and 401).
void DrawFullscreenSettings() {
	CONFIG_SYSTEM& cfg = s_game->config.system;
	ImGui::PushID("fullscreen");
	ImGui::SeparatorText("Full screen");
	const char* const filters[] = { "Smooth (bilinear)", "Sharp pixels (nearest)", "CRT" };
	ImGui::SetNextItemWidth(180.0f * s_scale);
	bool changed = ImGui::Combo("Filter", &cfg.fullscreenfilter, filters, IM_ARRAYSIZE(filters));
	ImGui::SameLine();
	HelpMarker("How the picture is smoothed when it is scaled to fill the screen. This window is part of the picture, so it changes too.");
	changed |= ImGui::Checkbox("Stretch to fill", &cfg.fullscreenfitstretch);
	ImGui::SameLine();
	HelpMarker("What to do when the picture and the monitor are not the same shape.\n\n"
		"Off: keep the picture's shape. Bars may appear on the sides or on the top and bottom.\n"
		"On: stretch the picture until it fills the screen. It may look wider or taller than it should.");
	if (changed) {
		SetFullScreenScalingMode(cfg.fullscreenfilter, cfg.fullscreenfitstretch ? 1 : 0);
		// Keep the skin's own labels for these right, if it has them.
		TextStruct& txt = s_game->txtStruct;
		const size_t filter = static_cast<size_t>(cfg.fullscreenfilter), stretch = cfg.fullscreenfitstretch ? 1 : 0;
		if (filter < txt.option_fullscreenfilter.size()) SetObjectString(300, txt.option_fullscreenfilter[filter].c_str(), txt.objectStr);
		if (stretch < txt.option_fullscreenfitstretch.size()) SetObjectString(301, txt.option_fullscreenfitstretch[stretch].c_str(), txt.objectStr);
	}
	ImGui::PopID();
}

// The game's own frame limiter, which is the VSYNC option (config.xml <system> <vsync>). Real VSync is never used.
void DrawFrameRateSettings() {
	int& vsync = s_game->config.system.vsync;
	ImGui::SeparatorText("Frame rate");
	bool limit = vsync == 1;
	if (ImGui::Checkbox("Frame limiter", &limit)) {
		vsync = limit ? 1 : 0;
		// Keep the skin's own label for this right, if it has one.
		TextStruct& txt = s_game->txtStruct;
		SetObjectString(78, txt.option_str[11].str[vsync], txt.objectStr);
	}
	ImGui::SameLine();
	HelpMarker("Limits the FPS during play to slightly more than your monitor can show, so the graphics card has less work to do. "
		"Key presses are still checked all the time.\n\n"
		"It does nothing in song select and the menus. Press F7 to see the FPS.\n\n"
		"Skins that have a button for this call it VSYNC, but it isn't real VSync.");
}

void DrawDiscordSettings() {
	bool& enabled = s_game->config.system.discordPresence;
	ImGui::SeparatorText("Discord");
	ImGui::Checkbox("Discord Rich Presence", &enabled);
	ImGui::SameLine();
	HelpMarker("Shows on your Discord profile which song you're playing and the folder or search you opened it from. "
		"Others can click it to open the song's page on STELLAVERSE IR.\n\n"
		"Needs the Discord app on this PC. While this is off, the game doesn't contact Discord.");
	if (enabled && !DiscordPresence_IsConnected()) ImGui::TextDisabled("Looking for Discord...");
}

// A slider with a small R button that puts the default back. Together they are as wide as a plain slider,
// so the labels stay lined up.
void SliderWithReset(const char* label, int& value, int min, int max, const char* format, int defaultValue) {
	const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
	const float button = ImGui::GetFrameHeight();
	ImGui::PushID(label);
	ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - gap - button);
	ImGui::SliderInt("##slider", &value, min, max, format, ImGuiSliderFlags_AlwaysClamp);
	ImGui::SameLine(0.0f, gap);
	if (ImGui::Button("R", ImVec2(button, button))) value = defaultValue;
	ImGui::SameLine(0.0f, gap);
	ImGui::TextUnformatted(label);
	ImGui::PopID();
}

void DrawHitErrorSettings() {
	const CONFIG_HITERROR defaults{};
	CONFIG_HITERROR& cfg = s_game->config.hiterror;
	HitError& h = s_hitError;
	const ImGuiSliderFlags clamp = ImGuiSliderFlags_AlwaysClamp;
	ImGui::PushID("hiterror");
	ImGui::PushItemWidth(160.0f * s_scale);

	ImGui::Checkbox("Enabled", &cfg.enabled);
	ImGui::SameLine();
	HelpMarker("Shows how early or late each note was hit during play.\n\n"
		"The white line in the middle is a perfect hit. Early hits go to the left, late hits to the right. Misses are not shown.");
	ImGui::Checkbox("Edit position", &h.editing);
	ImGui::SameLine();
	HelpMarker("While this window is open, shows the bar so it can be dragged with the mouse.\n"
		"Outside of play it shows made-up sample hits.");

	ImGui::Checkbox("Show hits", &cfg.showLines);
	ImGui::SameLine();
	HelpMarker("A line for each recent hit, coloured by its judgement. The lines fade out.");
	ImGui::Checkbox("Show average", &cfg.showEma);
	ImGui::SameLine();
	HelpMarker("A marker at your running average timing (EMA). It shows whether you tend to hit early or late.");
	ImGui::BeginDisabled(!cfg.showEma);
	ImGui::Checkbox("Smooth average", &cfg.smoothEma);
	SliderWithReset("Average strength", cfg.emaStrength, 1, 100, "%d%%", defaults.emaStrength);
	ImGui::SameLine();
	HelpMarker("How much each new hit moves the average. Higher reacts faster, lower is steadier.");
	ImGui::EndDisabled();

	const char* const ranges[] = { "BAD window", "GOOD window", "128 ms" };
	ImGui::Combo("Range", &cfg.range, ranges, IM_ARRAYSIZE(ranges));
	ImGui::SameLine();
	HelpMarker("What the ends of the bar stand for.\n\n"
		"BAD window: a hit at the end barely got a BAD. Follows the chart's judge rank.\n"
		"GOOD window: a hit at the end barely got a GOOD.\n"
		"128 ms: always 128 ms early or late.");

	float xPercent = cfg.x / 100.0f;
	if (ImGui::SliderFloat("X", &xPercent, 0.0f, 100.0f, "%.1f%%", clamp)) cfg.x = static_cast<int>(std::lround(xPercent * 100.0f));
	float yPercent = cfg.y / 100.0f;
	if (ImGui::SliderFloat("Y", &yPercent, 0.0f, 100.0f, "%.1f%%", clamp)) cfg.y = static_cast<int>(std::lround(yPercent * 100.0f));
	SliderWithReset("Width", cfg.width, 20, 640, "%d", defaults.width);
	SliderWithReset("Height", cfg.height, 2, 100, "%d", defaults.height);
	SliderWithReset("Thickness", cfg.thickness, 1, 20, "%d", defaults.thickness);
	ImGui::BeginDisabled(!cfg.showLines);
	SliderWithReset("Hits shown", cfg.lines, 1, static_cast<int>(MAX_HIT_LINES), "%d", defaults.lines);
	SliderWithReset("Fade time", cfg.fadeMs, 100, 10000, "%d ms", defaults.fadeMs);
	ImGui::EndDisabled();
	ImGui::PopItemWidth();

	ImGui::BeginDisabled(!cfg.showLines);
	ColorEditRgb("PGREAT", cfg.colorPgreat);
	ImGui::SameLine();
	ColorEditRgb("GREAT", cfg.colorGreat);
	ImGui::SameLine();
	ColorEditRgb("GOOD", cfg.colorGood);
	ImGui::SameLine();
	ColorEditRgb("BAD", cfg.colorBad);
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(!cfg.showEma);
	ColorEditRgb("Average", cfg.colorEma);
	ImGui::EndDisabled();
	if (ImGui::Button("Reset colours")) {
		cfg.colorPgreat = defaults.colorPgreat;
		cfg.colorGreat = defaults.colorGreat;
		cfg.colorGood = defaults.colorGood;
		cfg.colorBad = defaults.colorBad;
		cfg.colorEma = defaults.colorEma;
	}

	ImGui::PopID();
}

// What is being typed into a number box, until it's done.
struct TypedNumber {
	bool typing = false;
	int number = 0;
};

// A slider with a box next to it for typing the number. Returns true when the value changed.
bool SliderWithBox(const char* label, int& value, int min, int max, TypedNumber& typed) {
	ImGui::PushID(label);
	ImGui::SetNextItemWidth(160.0f * s_scale);
	bool changed = ImGui::SliderInt("##slider", &value, min, max, "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
	ImGui::SameLine();
	// The number only counts once it's finished (Enter, Tab or a click elsewhere), not after every digit.
	if (!typed.typing) typed.number = value;
	ImGui::SetNextItemWidth(50.0f * s_scale);
	ImGui::InputInt("##box", &typed.number, 0, 0);
	typed.typing = ImGui::IsItemActive();
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		value = std::clamp(typed.number, min, max);
		changed = true;
	}
	ImGui::SameLine();
	ImGui::TextUnformatted(label);
	ImGui::PopID();
	return changed;
}

// The limit on how far the game's judge timing autoadjust can go (openlr2-config.xml <play>).
void DrawAutoadjustSettings() {
	CONFIG_PLAY& cfg = s_game->config.play;
	constexpr int LIMIT = 199; // the game's own range for the judge timing
	ImGui::PushID("autoadjust");

	ImGui::Checkbox("Limit autoadjust", &cfg.autoadjustClamp);
	ImGui::SameLine();
	HelpMarker("Keeps autoadjust from moving the judge timing below the lowest or above the highest value.\n\n"
		"A judge timing you set by hand is not changed. If it's already outside the limits, autoadjust only moves it back toward them.");

	ImGui::BeginDisabled(!cfg.autoadjustClamp);
	// Setting one past the other takes the other along.
	static TypedNumber lowest, highest;
	if (SliderWithBox("Lowest", cfg.autoadjustClampMin, -LIMIT, LIMIT, lowest))
		cfg.autoadjustClampMax = std::max(cfg.autoadjustClampMax, cfg.autoadjustClampMin);
	if (SliderWithBox("Highest", cfg.autoadjustClampMax, -LIMIT, LIMIT, highest))
		cfg.autoadjustClampMin = std::min(cfg.autoadjustClampMin, cfg.autoadjustClampMax);
	ImGui::EndDisabled();

	if (cfg.autoadjustClamp && cfg.autojudge == OPTION_AUTOADJUST_OFF)
		ImGui::TextWrapped("Autoadjust is OFF in the game's options, so this limit does nothing right now.");

	ImGui::PopID();
}

// Where the popup window is. ImGui can't remember this itself, because that needs an imgui.ini.
struct WindowPlacement {
	ImVec2 screen;        // screen size the window was last placed for
	int settleFrames = 0; // frames left until ImGui is done sizing the window after that
	ImVec2 pos, size;     // as of the last frame
};
WindowPlacement s_placement;

// Call before Begin. Puts the window in its saved place when it first opens, and again when
// the screen size changes (skins can have different resolutions).
void PlaceWindow(const ImVec2& screen) {
	const ImVec2 minSize(200.0f * s_scale, 80.0f * s_scale);
	ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(minSize.x, screen.x), std::min(minSize.y, screen.y)), screen);

	WindowPlacement& w = s_placement;
	if (screen.x == w.screen.x && screen.y == w.screen.y) return;
	w.screen = screen;
	w.settleFrames = 5;
	const CONFIG_POPUP& cfg = s_game->config.popup;
	if (cfg.width > 0 && cfg.height > 0) {
		ImGui::SetNextWindowPos(ImVec2(std::round(cfg.x * screen.x / 10000.0f), std::round(cfg.y * screen.y / 10000.0f)), ImGuiCond_Always);
		ImGui::SetNextWindowSize(ImVec2(std::round(cfg.width * screen.y / 10000.0f), std::round(cfg.height * screen.y / 10000.0f)), ImGuiCond_Always);
	}
	else {
		ImGui::SetNextWindowPos(ImVec2(16.0f * s_scale, 16.0f * s_scale), ImGuiCond_Always);
		ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_Always); // fit the contents
	}
}

// Call between Begin and End. Writes the place into the config once the user changes it.
void RememberWindow() {
	WindowPlacement& w = s_placement;
	const ImVec2 pos = ImGui::GetWindowPos();
	const ImVec2 size = ImGui::IsWindowCollapsed() ? w.size : ImGui::GetWindowSize(); // collapsed: only the title bar
	const bool changed = pos.x != w.pos.x || pos.y != w.pos.y || size.x != w.size.x || size.y != w.size.y;
	w.pos = pos;
	w.size = size;
	if (w.settleFrames > 0) {
		w.settleFrames--; // not moved by the user, just placed
		return;
	}
	if (!changed || w.screen.x <= 0.0f || w.screen.y <= 0.0f || size.x <= 0.0f || size.y <= 0.0f) return;
	auto part = [](float value, float whole) { return static_cast<int>(std::lround(value / whole * 10000.0f)); };
	CONFIG_POPUP& cfg = s_game->config.popup;
	cfg.x = part(pos.x, w.screen.x);
	cfg.y = part(pos.y, w.screen.y);
	cfg.width = part(size.x, w.screen.y);
	cfg.height = part(size.y, w.screen.y);
}

void DrawWindows() {
	PlaceWindow(ImGui::GetIO().DisplaySize);
	bool open = true;
	const bool expanded = ImGui::Begin("OpenLR2", &open, ImGuiWindowFlags_HorizontalScrollbar);
	RememberWindow();
	if (expanded) {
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
		// Drawn directly instead of as an item, so that it doesn't count as contents: it's always at the
		// right edge, and fitting the window to its contents could then never make it narrower.
		const ImGuiStyle& style = ImGui::GetStyle();
		const float uptimeX = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(uptime).x;
		if (uptimeX >= ImGui::GetItemRectMax().x + style.ItemSpacing.x) {
			ImGui::GetWindowDrawList()->AddText(ImVec2(uptimeX, ImGui::GetItemRectMin().y + style.FramePadding.y),
				ImGui::GetColorU32(ImGuiCol_Text), uptime);
		}

		if (ImGui::CollapsingHeader("Unrandomizer", ImGuiTreeNodeFlags_DefaultOpen)) DrawUnrandomizer();
		if (ImGui::CollapsingHeader("Hit Error")) DrawHitErrorSettings();
		if (ImGui::CollapsingHeader("Autoadjust")) DrawAutoadjustSettings();
		if (ImGui::CollapsingHeader("Display")) {
			DrawFullscreenSettings();
			DrawFrameRateSettings();
			DrawThemeSettings();
		}
		if (ImGui::CollapsingHeader("Extras")) {
			DrawDiscordSettings();
			Extras_Draw(*s_game, s_scale);
		}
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
	ApplyTheme();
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
	DiscordPresence_Shutdown();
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
	// Runs even while the window is closed, so history, tracking and the hit error bar keep up.
	if (s_ready) {
		ProcessRandomResults();
		ProcessHits();
		DiscordPresence_Update(*s_game);
	}

	// With the popup closed, ImGui still draws a frame for the hit error bar during play.
	// It gets no input then (HookWndProc passes nothing on), so the game is never blocked by it.
	if (!s_ready || !(s_visible || HitErrorVisible()) || !EnsureRenderer()) {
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
	DrawHitError(io.DisplaySize);
	if (s_visible) DrawWindows();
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

void ImGuiOverlay_OnHit(int player, int offset, int judge, int goodWindow, int badWindow) {
	if (!s_ready || player != 0) return; // 1P only (DP is player 0 too); battle mode's 2P is left out
	if (judge < 2 || judge > 5) return;
	Extras_OnHit(offset);
	std::lock_guard lock(s_hitsMutex);
	if (s_pendingHits.size() < MAX_PENDING_HITS) s_pendingHits.push_back({ offset, judge, goodWindow, badWindow });
}

void ImGuiOverlay_OnPlayStart() {
	if (!s_ready) return;
	Extras_OnPlayStart(*s_game);
	std::lock_guard lock(s_hitsMutex);
	s_pendingHits.clear();
	s_hitsReset = true;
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
