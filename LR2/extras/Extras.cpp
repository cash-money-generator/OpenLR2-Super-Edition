#include "../structure.h" // first, like the rest of the game (winsock2 before windows.h)
#include "Extras.h"
#include "BmsNotes.h"
#include "OsuMania.h"
#include "../En_fileutil.h"
#include "../LR2_scene.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace {

using OsuMania::Judged;

// The last play, written by the game thread.
std::mutex s_playMutex;
std::vector<Judged> s_play; // guarded by s_playMutex
std::string s_playTitle;    // guarded by s_playMutex
std::string s_newTitle;     // guarded by s_playMutex: title of a play that has no notes judged yet
bool s_newPlay = false;     // guarded by s_playMutex
constexpr size_t MAX_JUDGED = 200000;

void Record(const Judged& judged) {
	std::lock_guard lock(s_playMutex);
	// The previous play is kept until the new one really gets going,
	// so autoplay or leaving right away doesn't throw it away.
	if (s_newPlay) {
		s_newPlay = false;
		s_play.clear();
		s_playTitle = s_newTitle;
	}
	if (s_play.size() < MAX_JUDGED) s_play.push_back(judged);
}

std::string FullTitle(const char* title, const char* subtitle) {
	std::string full = title ? title : "";
	if (subtitle != nullptr && subtitle[0] != '\0' && std::string(subtitle) != "(null)") {
		full += ' ';
		full += subtitle;
	}
	return full;
}

struct CurrentSong {
	std::string path;
	std::string title;
	std::string error; // why there isn't one
};

CurrentSong FindCurrentSong(game& g) {
	CurrentSong song;
	switch (g.procSelecter) {
	case SCENE_SELECT: {
		const SONGSELECT& select = g.sSelect;
		if (select.bmsList == nullptr || select.cur_song < 0 || select.cur_song >= select.bmsListCount) break;
		const SONGDATA& selected = select.bmsList[select.cur_song];
		if (selected.folderType != 0 && selected.folderType != 5) break; // a folder or a course
		if (selected.filepath.c_str()) song.path = selected.filepath.c_str();
		song.title = FullTitle(selected.title.c_str(), selected.subtitle.c_str());
		break;
	}
	case SCENE_DECIDE:
	case SCENE_PLAY:
	case SCENE_RESULT:
		if (g.gameplay.isCourse) {
			song.error = "This doesn't work during a course.";
			return song;
		}
		if (g.sSelect.metaSelected.filepath.c_str()) song.path = g.sSelect.metaSelected.filepath.c_str();
		song.title = FullTitle(g.sSelect.metaSelected.title.c_str(), g.sSelect.metaSelected.subtitle.c_str());
		break;
	default:
		break;
	}
	if (song.path.empty()) song.error = "Select a song first.";
	return song;
}

struct StarResult {
	bool done = false;
	std::string error;
	std::string title;
	double stars = 0.0;
	BmsNotes chart;
};
StarResult s_stars;

struct ScoreResult {
	bool done = false;
	std::string error;
	std::string title;
	OsuMania::Score score;
};
ScoreResult s_score;
float s_od = 8.0f;

void CalculateStars(game& g) {
	s_stars = StarResult();
	s_stars.done = true;
	const CurrentSong song = FindCurrentSong(g);
	s_stars.title = song.title;
	s_stars.error = song.error;
	if (!s_stars.error.empty()) return;
	s_stars.error = ReadBmsNotes(std::filesystem::path(utf2ws(song.path)), s_stars.chart);
	if (s_stars.error.empty()) s_stars.stars = OsuMania::StarRating(s_stars.chart.notes);
}

void ConvertLastPlay() {
	s_score = ScoreResult();
	s_score.done = true;
	std::vector<Judged> play;
	{
		std::lock_guard lock(s_playMutex);
		play = s_play;
		s_score.title = s_playTitle;
	}
	if (play.empty()) {
		s_score.error = "Play a song or watch a replay first.";
		return;
	}
	s_score.score = OsuMania::Convert(play, s_od);
}

void Help(const char* text) {
	ImGui::SameLine();
	ImGui::TextDisabled("(?)");
	if (ImGui::IsItemHovered()) {
		ImGui::BeginTooltip();
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
		ImGui::TextUnformatted(text);
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}
}

void WrappedText(const std::string& text, float width) {
	ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
	ImGui::TextUnformatted(text.c_str());
	ImGui::PopTextWrapPos();
}

// Dragging the slider goes in steps of 0.5; the box next to it takes any value.
void DrawOd(float scale) {
	char label[16];
	std::snprintf(label, sizeof(label), "%.1f", s_od);
	int halves = static_cast<int>(std::lround(s_od * 2.0f));
	ImGui::SetNextItemWidth(160.0f * scale);
	if (ImGui::SliderInt("##odslider", &halves, 0, 20, label, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) s_od = halves * 0.5f;
	ImGui::SameLine();
	ImGui::SetNextItemWidth(50.0f * scale);
	if (ImGui::InputFloat("OD", &s_od, 0.0f, 0.0f, "%.1f")) s_od = std::clamp(s_od, 0.0f, 10.0f);
}

} // namespace

void Extras_Draw(game& g, float scale) {
	const float width = 320.0f * scale;
	ImGui::PushID("extras");

	ImGui::SeparatorText("Star rating");
	if (ImGui::Button("Calculate star rating")) CalculateStars(g);
	Help("The osu!mania star rating of the selected song, or of the song you're playing.\n\n"
		"The scratch counts as one more key, so a 7 key chart is rated as 8K. "
		"The chart is rated as it was made, without RANDOM or other options.\n\n"
		"Formulas from osu!, Copyright (c) ppy Pty Ltd, MIT licence.");
	if (s_stars.done) {
		if (!s_stars.title.empty()) WrappedText(s_stars.title, width);
		if (!s_stars.error.empty()) {
			WrappedText(s_stars.error, width);
		}
		else {
			const BmsNotes& chart = s_stars.chart;
			ImGui::Text("%.2f stars", s_stars.stars);
			ImGui::Text("%dK (%s), %d notes, %d long", chart.keyCount, chart.keys.c_str(), static_cast<int>(chart.notes.size()), chart.longNotes);
		}
	}

	ImGui::SeparatorText("Score converter");
	DrawOd(scale);
	if (ImGui::Button("Convert last play")) ConvertLastPlay();
	Help("What your last play, or the last replay you watched, would have been worth in osu!mania at this OD.\n\n"
		"Uses osu!(lazer) scoring without mods. Only the notes you got to are counted. Empty POORs are ignored. "
		"Long notes also count their release, and holding one to the end is a perfect release.\n\n"
		"Change the OD and press the button again to compare.");
	if (s_score.done) {
		if (!s_score.title.empty()) WrappedText(s_score.title, width);
		if (!s_score.error.empty()) {
			WrappedText(s_score.error, width);
		}
		else {
			const OsuMania::Score& score = s_score.score;
			ImGui::Text("OD %.1f: %s, %.2f%%", score.od, score.rank, std::floor(score.accuracy * 10000.0) / 100.0);
			ImGui::Text("Score %lld, max combo %d", score.score, score.maxCombo);
			ImGui::Text("320: %d   300: %d   200: %d", score.counts[0], score.counts[1], score.counts[2]);
			ImGui::Text("100: %d   50: %d   Miss: %d", score.counts[3], score.counts[4], score.counts[5]);
		}
	}

	ImGui::PopID();
}

void Extras_OnPlayStart(const char* title, const char* subtitle) {
	std::string full = FullTitle(title, subtitle);
	std::lock_guard lock(s_playMutex);
	s_newPlay = true;
	s_newTitle = std::move(full);
}

void Extras_OnHit(int offset) {
	Record({ Judged::Type::Hit, offset, 0 });
}

void Extras_OnMiss(int player, bool longNote) {
	if (player != 0) return;
	Record({ Judged::Type::Miss, 0, 0 });
	if (longNote) Record({ Judged::Type::Miss, 0, 0 }); // its release is missed too
}

void Extras_OnLongNoteEnd(int player, int headOffset, int offset) {
	if (player != 0) return;
	Record({ Judged::Type::Release, offset, headOffset });
}
