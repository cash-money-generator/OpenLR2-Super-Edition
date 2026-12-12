#pragma once

// osu!mania formulas, rewritten in C++ from osu! (https://github.com/ppy/osu), MIT licence.
// Copyright (c) ppy Pty Ltd. The licence text is in OSU_LICENCE.txt next to this file.
// Plain maths: knows nothing about the rest of the game.

#include <array>
#include <vector>

namespace OsuMania {

struct Note {
	double start = 0.0; // ms
	double end = 0.0;   // ms, same as 'start' unless it's a long note
	int column = 0;     // 0 or more
};

// Star rating without mods (difficulty calculator version 20241007). Sorts 'notes' by time.
double StarRating(std::vector<Note>& notes);

// One thing that was judged during a play, in the order it happened.
struct Judged {
	enum class Type { Hit, Miss, Release };
	Type type = Type::Miss;
	int offset = 0;     // ms, negative = early (Hit, Release)
	int headOffset = 0; // Release: how far off the start of the same long note was
};

struct Score {
	double od = 0.0;
	std::array<int, 6> counts{}; // 320, 300, 200, 100, 50, miss
	int total = 0;
	int maxCombo = 0;
	double accuracy = 0.0;       // 0 to 1
	long long score = 0;         // up to 1000000
	const char* rank = "D";
};

// What a play would have been worth in osu!mania (lazer scoring, no mods) at this OD.
Score Convert(const std::vector<Judged>& play, double od);

} // namespace OsuMania
