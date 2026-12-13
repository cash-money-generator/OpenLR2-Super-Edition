# Extras section

The "Extras" section of the ImGui popup: the osu!mania star rating of a song, and what your last play
would have been worth in osu!mania. Nothing is calculated until you press a button. Converting
the last play also calculates the star rating of that song.

- `Extras.h`, `Extras.cpp`: the section itself, and the record of the last play (kept in memory only)
- `OsuMania.h`, `OsuMania.cpp`: osu!'s formulas, rewritten in C++ (MIT licence, see `OSU_LICENCE.txt`)
- `BmsNotes.h`, `BmsNotes.cpp`: a small BMS reader, separate from the game's own

## Taking it out

Delete this folder, then every line outside it that mentions `Extras_`, `extras/` or `extras\`:

- `LR2/En_imgui.cpp`: the include, `Extras_Draw` in `DrawWindows` (the popup's own "Theme" and
  "Discord" settings are in the same section, so leave the rest of it), and one call each in
  `ImGuiOverlay_OnHit` and `ImGuiOverlay_OnPlayStart`
- `LR2/Scene04_Play.cpp`: the include, two `Extras_OnMiss` calls and two `Extras_OnLongNoteEnd` calls
- `CMakeLists.txt`, `vcxproj/OpenLR2.vcxproj` and `vcxproj/OpenLR2.vcxproj.filters`: the file lists
