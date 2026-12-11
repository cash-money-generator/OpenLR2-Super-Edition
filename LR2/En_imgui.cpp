#include "structure.h" // first, like the rest of the game (winsock2 before windows.h)
#include "En_imgui.h"
#include "En_input.h"

#include <DxLib.h>

#include <d3d9.h>
#include <d3d11.h>

#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <string>

// Declared in imgui_impl_win32.h only inside '#if 0', so it has to be declared here.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

enum class Renderer { None, DX9, DX11 };

game* s_game = nullptr;
bool s_ready = false;                 // ImGui context + Win32 backend are set up
Renderer s_renderer = Renderer::None; // which Direct3D backend is set up
const void* s_device = nullptr;       // device the Direct3D backend was set up with

bool s_visible = false;
bool s_waitingForKey = false;         // "press a key" mode for rebinding the open/close key
std::atomic<bool> s_blockMouse{false};
std::atomic<bool> s_blockKeyboard{false};

ImGuiStyle s_baseStyle;
float s_scale = 0.0f;

int ToggleKey() {
	const int vk = s_game ? s_game->config.system.imguiToggleKey : 0;
	return (vk > 0 && vk < 0xFF) ? vk : VK_INSERT;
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
		s_blockKeyboard = false;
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
			if (vk != VK_ESCAPE) s_game->config.system.imguiToggleKey = vk; // Esc cancels
			s_waitingForKey = false;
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

void DrawWindows() {
	ImGui::SetNextWindowPos(ImVec2(16.0f * s_scale, 16.0f * s_scale), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize(ImVec2(300.0f * s_scale, 90.0f * s_scale), ImGuiCond_FirstUseEver);
	bool open = true;
	if (ImGui::Begin("OpenLR2", &open)) {
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Open/close key:");
		ImGui::SameLine();
		std::string label = s_waitingForKey ? std::string("Press a key (Esc: cancel)") : KeyName(ToggleKey());
		label += "##togglekey";
		if (ImGui::Button(label.c_str())) s_waitingForKey = !s_waitingForKey;
	}
	ImGui::End();
	if (!open) SetVisible(false);
}

} // namespace

void ImGuiOverlay_Init(game* g) {
	s_game = g;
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
	if (!s_ready || !s_visible || !EnsureRenderer()) {
		s_blockMouse = false;
		s_blockKeyboard = s_waitingForKey;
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
	s_blockKeyboard = s_visible && (io.WantCaptureKeyboard || s_waitingForKey);
}

bool ImGuiOverlay_BlocksMouse() {
	return s_blockMouse;
}

bool ImGuiOverlay_BlocksKeyboard() {
	return s_blockKeyboard;
}
