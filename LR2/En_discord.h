#pragma once

// Discord Rich Presence: shows the song being played on the player's Discord profile.
// Off by default (openlr2-config.xml <system> <discordpresence>).

struct game;

// Call every frame from the main thread. Starts, updates or stops the presence as the config says.
void DiscordPresence_Update(const game& g);
// Takes the presence away and stops its thread.
void DiscordPresence_Shutdown();
// Whether Discord was found and accepted the connection.
bool DiscordPresence_IsConnected();
