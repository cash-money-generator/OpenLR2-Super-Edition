#pragma once

// In-game popup window drawn with Dear ImGui.
// Windows only, and only with Direct3D 9 / 9Ex / 11. Other builds get no-op stubs.
// It never writes files: no imgui.ini, settings live in openlr2-config.xml.

struct game;

// Whether a Windows virtual-key code may be the popup's open/close key.
// Not allowed: Escape (the game uses it to quit), left and right mouse button.
inline bool ImGuiOverlay_IsAllowedToggleKey(int vk) {
	return vk > 0 && vk < 0xFF
		&& vk != 0x01  // VK_LBUTTON
		&& vk != 0x02  // VK_RBUTTON
		&& vk != 0x1B; // VK_ESCAPE
}

#ifdef _WIN32

// Call once after DxLib_Init.
void ImGuiOverlay_Init(game* g);
// Call once before DxLib_End.
void ImGuiOverlay_Shutdown();
// Call every frame right before ScreenFlip, after the game has finished drawing.
void ImGuiOverlay_Render();

// True while the popup is using the mouse / keyboard, so the game should ignore them.
// Safe to call from any thread.
bool ImGuiOverlay_BlocksMouse();
bool ImGuiOverlay_BlocksKeyboard();

// Called when a chart has been loaded for play with the RANDOM option (5K/7K SP).
// 'layout' is the resulting lane order, e.g. 2143657. Feeds the unrandomizer's
// Random History and Track Current Random. Safe to call from any thread.
void ImGuiOverlay_OnRandomResult(int keymode, int layout, const char* title, const char* subtitle);

// Called for each judged hit during play, for the hit error bar.
// 'offset' is in ms (negative = early), 'judge' is 5 PGREAT, 4 GREAT, 3 GOOD, 2 BAD.
// 'goodWindow' / 'badWindow' are the current judge windows in ms. Safe to call from any thread.
void ImGuiOverlay_OnHit(int player, int offset, int judge, int goodWindow, int badWindow);
// Called when a play starts (also on quick retry), to clear the hit error bar. Safe to call from any thread.
void ImGuiOverlay_OnPlayStart();

#else

inline void ImGuiOverlay_Init(game*) {}
inline void ImGuiOverlay_Shutdown() {}
inline void ImGuiOverlay_Render() {}
inline bool ImGuiOverlay_BlocksMouse() { return false; }
inline bool ImGuiOverlay_BlocksKeyboard() { return false; }
inline void ImGuiOverlay_OnRandomResult(int, int, const char*, const char*) {}
inline void ImGuiOverlay_OnHit(int, int, int, int, int) {}
inline void ImGuiOverlay_OnPlayStart() {}

#endif // _WIN32
