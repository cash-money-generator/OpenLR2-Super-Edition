// Based on osu!, Copyright (c) ppy Pty Ltd <contact@ppy.sh>. Licensed under the MIT Licence.
// See OSU_LICENCE.txt in this folder for the full licence text.

#include "OsuMania.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace OsuMania {

namespace {

// Precision.DefinitelyBigger with the 1 ms tolerance used by the mania evaluators
bool DefinitelyBigger(double a, double b) {
	return a - 1.0 > b;
}

double ApplyDecay(double value, double deltaTime, double decayBase) {
	return value * std::pow(decayBase, deltaTime / 1000.0);
}

// DifficultyRange: OD 0, 5 and 10 values with straight lines in between
double DifficultyRange(double od, double min, double mid, double max) {
	if (od > 5.0) return mid + (max - mid) * (od - 5.0) / 5.0;
	if (od < 5.0) return mid + (mid - min) * (od - 5.0) / 5.0;
	return mid;
}

enum Result { PERFECT, GREAT, GOOD, OK, MEH, MISS };

} // namespace

// ManiaDifficultyCalculator + Strain + StrainSkill
double StarRating(std::vector<Note>& notes) {
	constexpr double DIFFICULTY_MULTIPLIER = 0.018;
	constexpr double INDIVIDUAL_DECAY_BASE = 0.125;
	constexpr double OVERALL_DECAY_BASE = 0.30;
	constexpr double SECTION_LENGTH = 400.0;
	constexpr double DECAY_WEIGHT = 0.9;

	if (notes.size() < 2) return 0.0;
	std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });

	struct Column {
		const Note* previous = nullptr; // last note before the current one
		double strain = 0.0;
	};
	int columnCount = 0;
	for (const Note& note : notes) columnCount = std::max(columnCount, note.column + 1);
	std::vector<Column> columns(columnCount);

	double highestIndividualStrain = 0.0;
	double overallStrain = 1.0;
	double sectionPeak = 0.0;
	double sectionEnd = std::ceil(notes[1].start / SECTION_LENGTH) * SECTION_LENGTH;
	std::vector<double> peaks;

	// Like in osu!, the very first note only serves as the previous note of the second one.
	for (size_t i = 1; i < notes.size(); i++) {
		const Note& note = notes[i];
		const double previousStart = notes[i - 1].start;

		while (note.start > sectionEnd) {
			peaks.push_back(sectionPeak);
			sectionPeak = ApplyDecay(highestIndividualStrain, sectionEnd - previousStart, INDIVIDUAL_DECAY_BASE)
				+ ApplyDecay(overallStrain, sectionEnd - previousStart, OVERALL_DECAY_BASE);
			sectionEnd += SECTION_LENGTH;
		}

		bool isOverlapping = false;
		double closestEndTime = std::abs(note.end - note.start);
		double holdFactor = 1.0;
		for (const Column& column : columns) {
			if (column.previous == nullptr) continue;
			const Note& previous = *column.previous;
			const bool startedEarlier = DefinitelyBigger(note.start, previous.start);
			isOverlapping |= DefinitelyBigger(previous.end, note.start) && DefinitelyBigger(note.end, previous.end) && startedEarlier;
			if (DefinitelyBigger(previous.end, note.end) && startedEarlier) holdFactor = 1.25;
			closestEndTime = std::min(closestEndTime, std::abs(note.end - previous.end));
		}
		const double holdAddition = isOverlapping ? 1.0 / (1.0 + std::exp(0.27 * (30.0 - closestEndTime))) : 0.0;

		Column& own = columns[note.column];
		const double columnTime = own.previous ? note.start - own.previous->start : note.start;
		const double deltaTime = note.start - previousStart;
		own.strain = ApplyDecay(own.strain, columnTime, INDIVIDUAL_DECAY_BASE) + 2.0 * holdFactor;
		highestIndividualStrain = deltaTime <= 1.0 ? std::max(highestIndividualStrain, own.strain) : own.strain;
		overallStrain = ApplyDecay(overallStrain, deltaTime, OVERALL_DECAY_BASE) + (1.0 + holdAddition) * holdFactor;
		own.previous = &note;

		sectionPeak = std::max(sectionPeak, highestIndividualStrain + overallStrain);
	}
	peaks.push_back(sectionPeak);

	std::sort(peaks.begin(), peaks.end(), std::greater<double>());
	double difficulty = 0.0;
	double weight = 1.0;
	for (const double peak : peaks) {
		difficulty += peak * weight;
		weight *= DECAY_WEIGHT;
	}
	return difficulty * DIFFICULTY_MULTIPLIER;
}

// ManiaHitWindows + ManiaScoreProcessor
Score Convert(const std::vector<Judged>& play, double od) {
	constexpr double WINDOWS[6][3] = { // OD 0, 5, 10
		{ 22.4, 19.4, 13.9 }, { 64, 49, 34 }, { 97, 82, 67 }, { 127, 112, 97 }, { 151, 136, 121 }, { 188, 173, 158 },
	};
	constexpr int BASE_SCORE[6] = { 305, 300, 200, 100, 50, 0 };
	constexpr int COMBO_BASE_SCORE[6] = { 300, 300, 200, 100, 50, 0 };
	constexpr double RELEASE_WINDOW_LENIENCE = 1.5;

	std::array<double, 6> windows{};
	for (int i = 0; i < 6; i++) windows[i] = std::floor(DifficultyRange(od, WINDOWS[i][0], WINDOWS[i][1], WINDOWS[i][2])) + 0.5;
	auto resultFor = [&](double offset) -> int {
		for (int i = PERFECT; i < MISS; i++)
			if (std::abs(offset) <= windows[i]) return i;
		return MISS;
	};
	auto comboScore = [&](int result, int combo) {
		const double factor = combo > 0 ? std::log(combo) / std::log(4.0) : 0.0;
		return COMBO_BASE_SCORE[result] * std::min(std::max(0.5, factor), std::log(400.0) / std::log(4.0));
	};

	Score score;
	score.od = od;
	int combo = 0;
	double baseScore = 0.0, comboPortion = 0.0, maxComboPortion = 0.0;
	for (const Judged& judged : play) {
		int result = MISS;
		if (judged.type == Judged::Type::Hit) {
			result = resultFor(judged.offset);
		}
		else if (judged.type == Judged::Type::Release) {
			result = resultFor(judged.offset / RELEASE_WINDOW_LENIENCE);
			// A long note whose start was missed can't give more than a 50.
			if (resultFor(judged.headOffset) == MISS) result = std::max<int>(result, MEH);
		}

		score.counts[result]++;
		score.total++;
		combo = result == MISS ? 0 : combo + 1;
		score.maxCombo = std::max(score.maxCombo, combo);
		baseScore += BASE_SCORE[result];
		comboPortion += comboScore(result, combo);
		maxComboPortion += comboScore(PERFECT, score.total);
	}
	if (score.total == 0) return score;

	score.accuracy = baseScore / (static_cast<double>(BASE_SCORE[PERFECT]) * score.total);
	score.score = std::llround(150000.0 * comboPortion / maxComboPortion
		+ 850000.0 * std::pow(score.accuracy, 2.0 + 2.0 * score.accuracy));

	if (score.counts[PERFECT] + score.counts[GREAT] == score.total) score.rank = "SS";
	else if (score.accuracy >= 0.95) score.rank = "S";
	else if (score.accuracy >= 0.9) score.rank = "A";
	else if (score.accuracy >= 0.8) score.rank = "B";
	else if (score.accuracy >= 0.7) score.rank = "C";
	return score;
}

} // namespace OsuMania
