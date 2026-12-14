# openlr2-config.xml

English | [한국어](openlr2-config.ko.md) | [简体中文](openlr2-config.zh-Hans.md) | [日本語](openlr2-config.ja.md)

This file holds OpenLR2-only settings. It sits next to the original LR2 settings file:

`LR2files/Config/openlr2-config.xml`

`LR2files/Config/config.xml` is still used for the usual LR2 options. The options on this page are read only from `openlr2-config.xml`.

## Before you edit

- Close the game first. OpenLR2 writes this file again when it quits, and that can replace your edit.
- If this file is missing, the game still starts and uses the defaults below. A normal exit creates the file. If the file is there but the XML cannot be read, the game stops with "Failed to read OpenLR2 config".
- `0` means off. `1` means on, unless the option lists other numbers.
- If a line is missing, the game uses the default shown below.
- Leave the tag names as they are. Only change the value between the tags.
- The file uses the Japanese text encoding Shift_JIS. Paths with Korean, Chinese, or Japanese letters are safer to set inside the game, then quit so the game saves them.

## system

### resolution

Default size for skins that do not set their own resolution. A skin that has its own `#RESOLUTION` line uses that size on that screen. This value is the fallback.

| Value | Size | Name |
| --- | --- | --- |
| 0 | 640×480 | SD |
| 1 | 1280×720 | HD |
| 2 | 1920×1080 | Full HD |

A number other than 1 or 2 is shown as SD (640×480). The number in the file is not changed to 0, and quitting the game writes that same number back. The SD size is used only when the number is turned into pixels: `1` is 1280×720, `2` is 1920×1080, and every other value is 640×480.

### fullscreenfilter

How the picture is smoothed when it is scaled to fill the screen. You can also change this in the game: open the popup and use "Filter" in the "Display" section.

| Value | Look |
| --- | --- |
| 0 | Smooth (bilinear) |
| 1 | Sharp pixels (nearest) |
| 2 | CRT |

### fullscreenfitstretch

What to do when the picture and the monitor are not the same shape. You can also change this in the game: open the popup and use "Stretch to fill" in the "Display" section.

| Value | Result |
| --- | --- |
| 0 | Keep the picture's shape. Bars may appear on the sides or on the top and bottom. |
| 1 | Stretch the picture until it fills the screen. It may look wider or taller than it should. |

### discordpresence

Shows the song you're playing on your Discord profile, with the folder or search you opened it from and a link to the song's page on [STELLAVERSE IR](https://ir.stellabms.xyz/). The easiest way to change it is inside the game: open the popup and use "Discord Rich Presence" in the "Extras" section.

| Value | Result |
| --- | --- |
| 0 | Off. The game does not contact Discord. |
| 1 | On. This needs the Discord app on the same PC. |

### imguitogglekey

The key that opens and closes the in-game popup window. The default is `45`, the Insert key.

The easiest way to change it is inside the game: open the popup, click the button next to "Open/close key", then press the new key. To cancel, click the button again. The game saves it here when it quits.

The number is a Windows virtual-key code. A value of 0 or less, or 255 or more, is replaced with 45 (Insert). So are the keys that are not allowed: `27` (Escape, which quits the game), `1` (left mouse button) and `2` (right mouse button).

The popup only works with Direct3D 9 or 11 on Windows. It does not open with software rendering.

### screenmode

How the game window opens. The `screenmode` in `config.xml` is not used. OpenLR2 uses the `screenmode` in this file.

| Value | Result |
| --- | --- |
| 0 | Full screen |
| 1 | Window |
| 2 | Borderless full screen (a window with no frame, covering the monitor) |

While reading the file, a number less than 0 or greater than 2 is replaced with 0 in memory. A normal exit then saves `0`. `0` opens exclusive full screen at the monitor's current mode. `1` opens a window. `2` opens a borderless window that covers the monitor. `0` and `2` are both full screen; only the full-screen method differs. This replacement happens when the file is read, before the window mode is applied. The window-mode function itself would treat an out-of-range number as borderless, but a value from this file never arrives there still out of range.

## play

### autoadjustclamp

Limits how far judge timing autoadjust can move the judge timing. This works with the ON, SILENT and RESET autoadjust types.

The easiest way to change this and the two values below is inside the game: open the popup and use the "Autoadjust" section. The game saves them here when it quits.

| Value | Result |
| --- | --- |
| 0 | Off. Autoadjust can move the judge timing to any value. |
| 1 | On. Autoadjust does not move the judge timing below `autoadjustclampmin` or above `autoadjustclampmax`. |

A judge timing you set by hand is not changed. If it is already outside the range, autoadjust only moves it back toward the range.

### autoadjustclampmin / autoadjustclampmax

The lowest and highest judge timing autoadjust may reach while `autoadjustclamp` is 1. The defaults are -100 and 100. If the minimum is larger than the maximum, the two are swapped.

The RESET autoadjust type itself is picked in the game's settings, not in this file. RESET adjusts the judge timing during a play like ON does, then puts it back to the value it had before the play. Restarts and course stages start from that same value.

### gaugeautoshift

Gauge Auto Shift (GAS). You can also turn this on from the song select option pages. The game saves that choice here.

| Value | Result |
| --- | --- |
| 0 | Off. You stay on the gauge you picked. |
| 1 | On. If you would fail that gauge, the game moves you to an easier gauge that you are still clearing. |

G-ATTACK is left as it is.

### newrandomrestart

On the result screen, holding a white key and a blue key together restarts the song. This option chooses the note order for that restart.

| Value | Result |
| --- | --- |
| 0 | The note order stays the same. |
| 1 | Key 2 (the blue note) shuffles the notes again. The other blue keys keep the same order. |

This does not change the restart during play (hold Start and Select, then press Start for a new order or Select for the same order).

If this line is missing, the default is 0 (off).

### lifttype

Turns lift on or off. Lift moves the notes and the judge line up. It does not change the timing.

| Value | Result |
| --- | --- |
| 0 | Off. The `lift` number below does nothing. |
| 1 | On. |

Any number other than 0 is treated as 1. Both players start with the same setting.

### lift

How far the notes and the judge line move up, from 0 to 100. 0 is the normal position. 100 is the highest. This only changes how the chart looks.

Both players start with this number. In Battle, each side can be changed while you play, but this file only remembers player 1's number for the next launch.

## skin

### courseresult

Path to the skin used on the course result screen. Other skins (select, play, result, and so on) stay in `config.xml`. Original LR2 has no slot for this skin, so OpenLR2 keeps it here.

Leave it empty if you have not chosen one.

## network

### display_ir

Name of the internet ranking you want to see in the song list and on the result screen. It must match a folder name inside `LR2files/CustomIRs`.

Leave it empty to keep the normal LR2 ranking display. If the name does not match a folder, that ranking is not shown.

## hiterror

The hit error bar shows how early or late you hit each note during play. The centre line is a perfect hit. Hits to the left were early, hits to the right were late. Misses are not shown.

The easiest way to change these is inside the game: open the popup and use the "Hit Error" section. Turn on "Edit position" there to see the bar and drag it with the mouse. The game saves the settings here when it quits.

A value outside the allowed range is replaced with its default.

| Name | Default | Allowed | Meaning |
| --- | --- | --- | --- |
| enabled | 0 | 0 or 1 | 1 shows the bar during play. |
| showlines | 1 | 0 or 1 | 1 draws a line for each recent hit, coloured by its judgement. The lines fade out. |
| showema | 1 | 0 or 1 | 1 draws a marker at your running average timing. |
| smoothema | 0 | 0 or 1 | 1 makes the average marker glide to its new place instead of jumping. |
| x | 5000 | 0 to 10000 | Centre of the bar, from the left edge, in hundredths of a percent of the screen width. 5000 is the middle. |
| y | 6000 | 0 to 10000 | Centre of the bar, from the top edge, in hundredths of a percent of the screen height. |
| width | 200 | 20 to 640 | Width of the bar. Sizes are in pixels of a 640×480 screen and grow with HD and Full HD. |
| height | 12 | 2 to 100 | Height of the bar. |
| thickness | 2 | 1 to 20 | Width of each line. |
| lines | 30 | 1 to 128 | How many recent hits are shown. |
| fadems | 1000 | 100 to 10000 | How long a hit line takes to fade out, in milliseconds. |
| emastrength | 7 | 1 to 100 | How much each new hit moves the average, in percent. Higher reacts faster, lower is steadier. |
| range | 0 | 0 to 2 | What the ends of the bar stand for. 0: the BAD window of the current judge rank (a hit at the end barely got a BAD). 1: the GOOD window. 2: 128 ms. |
| colorpgreat | 11659775 | colour | Colour of PGREAT lines. |
| colorgreat | 16770181 | colour | Colour of GREAT lines. |
| colorgood | 16756500 | colour | Colour of GOOD lines. |
| colorbad | 16711700 | colour | Colour of BAD lines. |
| colorema | 16711680 | colour | Colour of the average marker. |

Colours are written as one number: red × 65536 + green × 256 + blue. For example, pure red is 16711680.

## popup

Where the in-game popup window is, how big it is, and its colours.

The easiest way to move or resize it is inside the game: drag the window, or drag one of its edges or corners. Double-click its bottom right corner to fit it to its contents. The game saves it here when it quits.

The position and size are relative to the screen, so the window keeps its place when the resolution changes. If one of them is outside the allowed range, or `width` or `height` is 0, the window opens in the top left corner, sized to fit its contents.

| Name | Default | Allowed | Meaning |
| --- | --- | --- | --- |
| x | 0 | -50000 to 10000 | Left edge of the window, in hundredths of a percent of the screen width. |
| y | 0 | -10000 to 10000 | Top edge of the window, in hundredths of a percent of the screen height. |
| width | 0 | 0 to 50000 | Width of the window, in hundredths of a percent of the screen *height*, because the text size follows the height too. |
| height | 0 | 0 to 10000 | Height of the window, in hundredths of a percent of the screen height. |
| coloraccent | 4364026 | colour | Buttons, section headers, sliders, checkboxes and the title bar. Lighter and darker shades are made from it. |
| colorbackground | 986895 | colour | Background of the window, tooltips and the colour picker. |
| colortext | 16777215 | colour | All text. Greyed-out text follows it. |

Change the colours in the "Display" section of the popup, under "Theme". They are written as one number, the same way as for `hiterror`.

If you can't read the popup anymore, close the game and delete the three colour lines from this file. The normal colours are then used again.

## Example

```xml
<?xml version="1.0" encoding="shift_jis"?>
<config>
	<system>
		<resolution>0</resolution>
		<fullscreenfilter>0</fullscreenfilter>
		<fullscreenfitstretch>0</fullscreenfitstretch>
		<imguitogglekey>45</imguitogglekey>
		<discordpresence>0</discordpresence>
		<screenmode>1</screenmode>
	</system>
	<play>
		<autoadjustclamp>0</autoadjustclamp>
		<autoadjustclampmax>100</autoadjustclampmax>
		<autoadjustclampmin>-100</autoadjustclampmin>
		<gaugeautoshift>0</gaugeautoshift>
		<newrandomrestart>0</newrandomrestart>
		<lifttype>0</lifttype>
		<lift>0</lift>
	</play>
	<skin>
		<courseresult></courseresult>
	</skin>
	<network>
		<display_ir></display_ir>
	</network>
	<hiterror>
		<enabled>0</enabled>
		<showlines>1</showlines>
		<showema>1</showema>
		<smoothema>0</smoothema>
		<x>5000</x>
		<y>6000</y>
		<width>200</width>
		<height>12</height>
		<thickness>2</thickness>
		<lines>30</lines>
		<fadems>1000</fadems>
		<emastrength>7</emastrength>
		<range>0</range>
		<colorpgreat>11659775</colorpgreat>
		<colorgreat>16770181</colorgreat>
		<colorgood>16756500</colorgood>
		<colorbad>16711700</colorbad>
		<colorema>16711680</colorema>
	</hiterror>
	<popup>
		<x>0</x>
		<y>0</y>
		<width>0</width>
		<height>0</height>
		<coloraccent>4364026</coloraccent>
		<colorbackground>986895</colorbackground>
		<colortext>16777215</colortext>
	</popup>
</config>
```
