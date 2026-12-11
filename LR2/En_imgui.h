#pragma once

// In-game popup window drawn with Dear ImGui.
// Windows only, and only with Direct3D 9 / 9Ex / 11. Other builds get no-op stubs.
// It never writes files: no imgui.ini, settings live in openlr2-config.xml.

struct game;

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

#else

inline void ImGuiOverlay_Init(game*) {}
inline void ImGuiOverlay_Shutdown() {}
inline void ImGuiOverlay_Render() {}
inline bool ImGuiOverlay_BlocksMouse() { return false; }
inline bool ImGuiOverlay_BlocksKeyboard() { return false; }

#endif // _WIN32
