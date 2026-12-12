#pragma once

// A small BMS reader that only gets the note times out of a chart.
// Separate from the game's own chart loader on purpose, so it can't disturb a play or a preview.

#include "OsuMania.h"

#include <filesystem>
#include <string>
#include <vector>

struct BmsNotes {
	std::vector<OsuMania::Note> notes; // sorted by time
	std::string keys;                  // e.g. "7 keys + scratch"
	int keyCount = 0;                  // columns with the scratch included, e.g. 8
	int longNotes = 0;
};

// Returns an empty string if it worked, otherwise what went wrong.
// Charts with #RANDOM are read as if the first option came up.
std::string ReadBmsNotes(const std::filesystem::path& path, BmsNotes& out);
