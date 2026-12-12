#pragma once

// The "Fun" section of the ImGui popup: osu!mania star rating and score conversion.
// Everything lives in this folder. README.md says how to take it out again.

struct game;

#ifdef _WIN32

// Draws the contents of the section. 'scale' is the popup's UI scale.
void Fun_Draw(game& g, float scale);

// What happened to each note, so the last play can be converted later. These only write it
// down, nothing is calculated during play. Safe to call from any thread.
void Fun_OnPlayStart(const char* title, const char* subtitle);
void Fun_OnHit(int offset); // ms, negative = early
void Fun_OnMiss(int player, bool longNote);
// A long note was let go of, or held until its end ('offset' 0).
// 'headOffset' is how far off its start was hit.
void Fun_OnLongNoteEnd(int player, int headOffset, int offset);

#else

inline void Fun_OnMiss(int, bool) {}
inline void Fun_OnLongNoteEnd(int, int, int) {}

#endif // _WIN32
