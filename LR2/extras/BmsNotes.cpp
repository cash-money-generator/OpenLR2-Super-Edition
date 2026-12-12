#include "BmsNotes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string_view>

namespace {

constexpr int IDS = 62 * 62;

bool IsDigit(char c) {
	return c >= '0' && c <= '9';
}

char ToUpper(char c) {
	return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

int Digit(char c, int base) {
	int value = -1;
	if (IsDigit(c)) value = c - '0';
	else if (c >= 'A' && c <= 'Z') value = c - 'A' + 10;
	else if (c >= 'a' && c <= 'z') value = c - 'a' + (base == 62 ? 36 : 10);
	return value < base ? value : -1;
}

// Two characters as a number, 0 if they aren't valid ("00" means nothing there anyway)
int Id(std::string_view text, size_t pos, int base) {
	if (pos + 2 > text.size()) return 0;
	const int high = Digit(text[pos], base);
	const int low = Digit(text[pos + 1], base);
	return high < 0 || low < 0 ? 0 : high * base + low;
}

// In the order they take effect when they're at the same position
enum class Op { MeasureLength, Bpm, Stop, Note, LongNote };

struct Event {
	double position = 0.0; // measure number + fraction
	Op op = Op::Note;
	double value = 0.0;
	int column = 0;
};

constexpr int COLUMNS = 18; // 1P keys 1-9, then 2P keys 1-9 (by channel number)

} // namespace

std::string ReadBmsNotes(const std::filesystem::path& path, BmsNotes& out) {
	out = BmsNotes();
	std::ifstream file(path, std::ios::binary);
	if (!file) return "Couldn't open the chart file.";

	const std::filesystem::path extension = path.extension();
	const bool isPms = extension == ".pms" || extension == ".PMS";

	std::vector<Event> events;
	std::vector<double> bpmSlots(IDS, 0.0), stopSlots(IDS, 0.0);
	double startBpm = 130.0;
	int idBase = 36;
	int longNoteEnd = 0; // #LNOBJ
	int lastMeasure = 0;
	bool skipping = false; // inside a #RANDOM part that didn't come up

	std::string line;
	while (std::getline(file, line)) {
		const size_t first = line.find_first_not_of(" \t");
		if (first == std::string::npos || line[first] != '#') continue;
		line.erase(0, first);
		line.erase(line.find_last_not_of(" \t\r\n") + 1);
		std::replace(line.begin(), line.end(), '\t', ' ');

		std::string upper = line;
		std::transform(upper.begin(), upper.end(), upper.begin(), ToUpper);
		auto number = [&](size_t pos) { return pos < line.size() ? std::atof(line.c_str() + pos) : 0.0; };

		if (upper.starts_with("#RANDOM")) skipping = true;
		else if (upper.starts_with("#ENDIF")) skipping = false;
		else if (upper.starts_with("#IF")) skipping = static_cast<int>(number(3)) != 1;
		if (skipping) continue;

		// "#01216:data" = measure 012, channel 16
		if (line.size() >= 7 && IsDigit(line[1]) && IsDigit(line[2]) && IsDigit(line[3]) && IsDigit(line[5]) && line[6] == ':') {
			const int measure = (line[1] - '0') * 100 + (line[2] - '0') * 10 + (line[3] - '0');
			const char side = line[4];
			const int channel = line[5] - '0';

			if (side == '0' && channel == 2) {
				if (const double length = number(7); length > 0.0) events.push_back({ static_cast<double>(measure), Op::MeasureLength, length, 0 });
				lastMeasure = std::max(lastMeasure, measure);
				continue;
			}
			const bool isNote = side == '1' || side == '2';
			const bool isLongNote = side == '5' || side == '6';
			const bool isTiming = side == '0' && (channel == 3 || channel == 8 || channel == 9);
			if (!isTiming && !((isNote || isLongNote) && channel != 0)) continue;
			if (!isTiming && channel == 7 && !isPms) continue; // free zone, not a key
			lastMeasure = std::max(lastMeasure, measure);

			const int count = static_cast<int>((line.size() - 7) / 2);
			for (int i = 0; i < count; i++) {
				const size_t pos = 7 + static_cast<size_t>(i) * 2;
				const int id = Id(line, pos, side == '0' && channel == 3 ? 16 : idBase);
				if (id == 0) continue;
				Event event;
				event.position = measure + i / static_cast<double>(count);
				event.value = id;
				if (isTiming) {
					event.op = channel == 9 ? Op::Stop : Op::Bpm;
					// #BPMxx / #STOPxx may be defined further down: looked up after reading (negative = slot)
					if (channel != 3) event.value = -id;
				}
				else {
					event.op = isNote ? Op::Note : Op::LongNote;
					event.column = channel - 1 + (side == '2' || side == '6' ? 9 : 0);
				}
				events.push_back(event);
			}
		}
		else if (upper.starts_with("#BPM ")) {
			if (const double bpm = number(5); bpm > 0.0) startBpm = bpm;
		}
		else if (upper.starts_with("#BPM")) bpmSlots[Id(line, 4, idBase)] = std::abs(number(6));
		else if (upper.starts_with("#STOP")) stopSlots[Id(line, 5, idBase)] = std::max(0.0, number(7));
		else if (upper.starts_with("#LNOBJ ")) longNoteEnd = Id(line, 7, idBase);
		else if (upper.starts_with("#BASE 62")) idBase = 62;
	}

	// The measure length goes back to normal in every measure that doesn't set it.
	// Added first, so a real #xxx02 in the same measure comes after it and wins.
	std::vector<Event> sorted;
	sorted.reserve(events.size() + lastMeasure + 1);
	for (int measure = 0; measure <= lastMeasure; measure++) sorted.push_back({ static_cast<double>(measure), Op::MeasureLength, 1.0, 0 });
	sorted.insert(sorted.end(), events.begin(), events.end());
	std::stable_sort(sorted.begin(), sorted.end(), [](const Event& a, const Event& b) {
		return a.position != b.position ? a.position < b.position : a.op < b.op;
	});

	double time = 0.0, position = 0.0, stop = 0.0;
	double bpm = startBpm, measureLength = 1.0;
	std::array<int, COLUMNS> open; // long note waiting for its end (or last note, for #LNOBJ) per column
	open.fill(-1);
	std::array<bool, COLUMNS> used{};
	std::vector<OsuMania::Note>& notes = out.notes;

	for (const Event& event : sorted) {
		if (event.position != position) {
			time += stop + 240000.0 / bpm * measureLength * (event.position - position);
			stop = 0.0;
			position = event.position;
			if (!std::isfinite(time) || time > 24.0 * 3600.0 * 1000.0) return "This chart's timing is too extreme.";
		}

		switch (event.op) {
		case Op::MeasureLength:
			measureLength = event.value;
			break;
		case Op::Bpm: {
			const double newBpm = event.value < 0.0 ? bpmSlots[static_cast<int>(-event.value)] : event.value;
			if (newBpm > 0.0) bpm = newBpm;
			break;
		}
		case Op::Stop:
			stop = stopSlots[static_cast<int>(-event.value)] / 192.0 * 240000.0 / bpm;
			break;
		case Op::Note:
		case Op::LongNote: {
			const double ms = std::round(time); // osu! charts use whole milliseconds
			int& index = open[event.column];
			const bool isEnd = event.op == Op::LongNote ? index != -1
				: longNoteEnd != 0 && static_cast<int>(event.value) == longNoteEnd && index != -1;
			if (isEnd) {
				notes[index].end = ms;
				index = -1;
				break;
			}
			notes.push_back({ ms, ms, event.column });
			used[event.column] = true;
			if (event.op == Op::LongNote || longNoteEnd != 0) index = static_cast<int>(notes.size()) - 1;
			break;
		}
		}
	}
	if (notes.empty()) return "This chart has no notes.";

	// Some charts put a note in the same place twice. Keep one, the longer if they differ.
	std::sort(notes.begin(), notes.end(), [](const OsuMania::Note& a, const OsuMania::Note& b) {
		if (a.start != b.start) return a.start < b.start;
		if (a.column != b.column) return a.column < b.column;
		return a.end > b.end;
	});
	notes.erase(std::unique(notes.begin(), notes.end(), [](const OsuMania::Note& a, const OsuMania::Note& b) {
		return a.start == b.start && a.column == b.column;
	}), notes.end());
	out.longNotes = static_cast<int>(std::count_if(notes.begin(), notes.end(), [](const OsuMania::Note& n) { return n.end > n.start; }));

	const bool hasSecondSide = std::any_of(used.begin() + 9, used.end(), [](bool u) { return u; });
	const bool hasSevenKeys = used[7] || used[8] || used[16] || used[17];
	if (isPms) { out.keyCount = 9; out.keys = "9 keys"; }
	else if (hasSecondSide) { out.keyCount = hasSevenKeys ? 16 : 12; out.keys = hasSevenKeys ? "14 keys + 2 scratches" : "10 keys + 2 scratches"; }
	else { out.keyCount = hasSevenKeys ? 8 : 6; out.keys = hasSevenKeys ? "7 keys + scratch" : "5 keys + scratch"; }
	return "";
}
