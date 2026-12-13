#include "structure.h" // first, like the rest of the game (winsock2 before windows.h)
#include "En_discord.h"
#include "En_fileutil.h"
#include "LR2_scene.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

// Talks to the Discord app on the same PC through its named pipe, the way the discord-rpc library does.
// Everything that could wait for Discord happens on its own thread, so the game never does.

namespace {

using namespace std::chrono_literals;

constexpr const char* APPLICATION_ID = "1581654185429176423"; // public, not a secret
constexpr const char* CHART_PAGE = "https://ir.stellabms.xyz/charts/"; // + MD5 of the chart

struct Presence {
	std::string details; // first line
	std::string state;   // second line
	std::string url;     // the song's ranking page
	long long start = 0; // what the elapsed time counts from, in Unix seconds
	bool operator==(const Presence&) const = default;
};

std::mutex s_mutex;
std::condition_variable_any s_changed;
Presence s_wanted; // guarded by s_mutex
std::atomic<bool> s_connected{ false };
std::jthread s_thread;

// --- What to show ---

const char* OrEmpty(const CSTR& str) {
	return str.c_str() ? str.c_str() : "";
}

std::string SongTitle(const BMSMETA& meta) {
	std::string title = OrEmpty(meta.title);
	const std::string subtitle = OrEmpty(meta.subtitle);
	if (!subtitle.empty() && subtitle != "(null)") title += ' ' + subtitle;
	return title;
}

// Name of an open folder, or the text of an open search without its "(12 HITS)".
std::string OpenedName(const SONGSELECT& select, int depth, bool& isSearch) {
	isSearch = false;
	std::string name = OrEmpty(select.stack_searchTitle[depth]);
	if (name.ends_with(" HITS)") || name.ends_with("(1 HIT)")) {
		const size_t count = name.rfind(" (");
		if (count != std::string::npos) {
			name.erase(count);
			isSearch = true;
		}
	}
	return name;
}

// The folder or search the song was opened from. Depth 0 is the main list, which has no name.
std::string OpenedFrom(const SONGSELECT& select) {
	const int depth = select.cur;
	if (depth <= 0 || depth >= static_cast<int>(std::size(select.stack_searchTitle))) return {};
	bool isSearch = false;
	const std::string name = OpenedName(select, depth, isSearch);
	if (isSearch || depth < 2) return name;

	// A short name with a number, such as "sl5" or "LEVEL 12", says little without the folder it's in.
	const bool isLevel = name.size() <= 12 && std::any_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; });
	if (!isLevel) return name;
	bool parentIsSearch = false;
	const std::string parent = OpenedName(select, depth - 1, parentIsSearch);
	if (parentIsSearch || parent.empty() || name.find(parent) != std::string::npos) return name;
	return parent + ' ' + name;
}

std::string ChartUrl(const game& g) {
	const SONGSELECT& select = g.sSelect;
	if (select.bmsList == nullptr || select.cur_song < 0 || select.cur_song >= select.bmsListCount) return {};
	const SONGDATA& song = select.bmsList[select.cur_song];
	std::string md5 = OrEmpty(song.hash);
	if (g.gameplay.isCourse) {
		const int stage = g.gameplay.courseStageNow;
		if (g.gameplay.courseType == 1 || stage < 0 || stage >= static_cast<int>(std::size(song.courseHash))) return {};
		md5 = OrEmpty(song.courseHash[stage]);
	}
	const bool valid = md5.size() == 32 && std::all_of(md5.begin(), md5.end(), [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
	});
	return valid ? CHART_PAGE + md5 : std::string();
}

Presence CurrentPresence(const game& g) {
	Presence presence;
	switch (g.procSelecter) {
	case SCENE_SELECT:
		presence.details = "Selecting a song";
		presence.state = OpenedFrom(g.sSelect);
		break;
	case SCENE_DECIDE:
	case SCENE_PLAY:
	case SCENE_RESULT:
	case SCENE_COURSERESULT:
		presence.details = SongTitle(g.sSelect.metaSelected);
		presence.state = OpenedFrom(g.sSelect);
		presence.url = ChartUrl(g);
		break;
	default:
		break;
	}
	return presence;
}

// --- The message for Discord ---

// Discord wants 2 to 128 characters.
std::wstring FitLine(const std::string& text) {
	std::wstring line = utf2ws(text);
	if (line.size() > 128) {
		line.resize(127);
		if (line.back() >= 0xD800 && line.back() <= 0xDBFF) line.pop_back(); // half of a character
		line += L'…';
	}
	while (line.size() < 2) line += L'​'; // invisible
	return line;
}

std::string JsonString(const std::string& text) {
	std::string out = "\"";
	for (const char c : text) {
		if (c == '"' || c == '\\') out += '\\';
		out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
	}
	return out + '"';
}

std::string ActivityMessage(const Presence& presence, int nonce) {
	std::string activity = "{\"timestamps\":{\"start\":" + std::to_string(presence.start) + "}"
		",\"assets\":{\"large_image\":\"logo\",\"large_text\":\"OpenLR2 Super Edition\"}";
	if (!presence.details.empty()) activity += ",\"details\":" + JsonString(ws2utf(FitLine(presence.details)));
	if (!presence.state.empty()) activity += ",\"state\":" + JsonString(ws2utf(FitLine(presence.state)));
	if (!presence.url.empty()) {
		const std::string url = JsonString(presence.url);
		activity += ",\"details_url\":" + url;
		activity += ",\"buttons\":[{\"label\":\"View on STELLAVERSE IR\",\"url\":" + url + "}]";
	}
	activity += '}';
	return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId())
		+ ",\"activity\":" + activity + "},\"nonce\":\"" + std::to_string(nonce) + "\"}";
}

// --- The pipe ---

class DiscordPipe {
public:
	DiscordPipe() = default;
	DiscordPipe(const DiscordPipe&) = delete;
	DiscordPipe& operator=(const DiscordPipe&) = delete;
	~DiscordPipe() { Close(); }

	bool IsOpen() const { return m_pipe != INVALID_HANDLE_VALUE; }

	void Close() {
		if (IsOpen()) CloseHandle(m_pipe);
		if (m_event != nullptr) CloseHandle(m_event);
		m_pipe = INVALID_HANDLE_VALUE;
		m_event = nullptr;
		s_connected = false;
	}

	// Find Discord and introduce the game. Returns false if it isn't running or doesn't want to.
	bool Connect(const std::stop_token& stop) {
		Close();
		for (int i = 0; i < 10 && !IsOpen(); i++) {
			const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
			m_pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		}
		if (!IsOpen()) return false;
		m_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (m_event == nullptr || !Send(OP_HANDSHAKE, std::string("{\"v\":1,\"client_id\":\"") + APPLICATION_ID + "\"}")) {
			Close();
			return false;
		}
		for (int waited = 0; waited < 5000 && !stop.stop_requested(); waited += 50) {
			bool gotMessage = false;
			if (!Receive(gotMessage)) break;
			if (gotMessage) {
				s_connected = true;
				return true;
			}
			std::this_thread::sleep_for(50ms);
		}
		Close();
		return false;
	}

	bool SendMessageText(const std::string& json) {
		return Send(OP_FRAME, json);
	}

	// Read whatever Discord sent. Its answers aren't needed, but its pings have to be answered.
	// Returns false when the connection is gone.
	bool Receive(bool& gotMessage) {
		for (;;) {
			DWORD available = 0;
			if (!PeekNamedPipe(m_pipe, nullptr, 0, nullptr, &available, nullptr)) return false;
			uint32_t header[2]; // operation, length
			if (available < sizeof(header)) return true;
			if (!Transfer(false, header, sizeof(header)) || header[1] > MAX_LENGTH) return false;
			std::string body(header[1], '\0');
			if (!body.empty() && !Transfer(false, body.data(), header[1])) return false;
			if (header[0] == OP_CLOSE) return false;
			if (header[0] == OP_PING && !Send(OP_PONG, body)) return false;
			if (header[0] == OP_FRAME) gotMessage = true;
		}
	}

private:
	enum : uint32_t { OP_HANDSHAKE = 0, OP_FRAME = 1, OP_CLOSE = 2, OP_PING = 3, OP_PONG = 4 };
	static constexpr uint32_t MAX_LENGTH = 64 * 1024;

	bool Send(uint32_t operation, const std::string& body) {
		const uint32_t header[2] = { operation, static_cast<uint32_t>(body.size()) };
		std::string frame(sizeof(header) + body.size(), '\0'); // has to be written in one go
		std::memcpy(frame.data(), header, sizeof(header));
		std::memcpy(frame.data() + sizeof(header), body.data(), body.size());
		return Transfer(true, frame.data(), static_cast<DWORD>(frame.size()));
	}

	// Read or write exactly 'size' bytes, but give up after a second if Discord hangs.
	bool Transfer(bool write, void* data, DWORD size) {
		char* position = static_cast<char*>(data);
		while (size > 0) {
			OVERLAPPED overlapped{};
			overlapped.hEvent = m_event;
			const BOOL started = write ? WriteFile(m_pipe, position, size, nullptr, &overlapped)
				: ReadFile(m_pipe, position, size, nullptr, &overlapped);
			if (!started) {
				if (GetLastError() != ERROR_IO_PENDING) return false;
				if (WaitForSingleObject(m_event, 1000) != WAIT_OBJECT_0) CancelIoEx(m_pipe, &overlapped);
			}
			DWORD done = 0;
			// Waits for the cancelling too: Windows uses 'overlapped' and 'data' until then.
			if (!GetOverlappedResult(m_pipe, &overlapped, &done, TRUE) || done == 0) return false;
			position += done;
			size -= done;
		}
		return true;
	}

	HANDLE m_pipe = INVALID_HANDLE_VALUE;
	HANDLE m_event = nullptr;
};

void PresenceThread(std::stop_token stop) {
	DiscordPipe pipe; // closing it makes Discord take the presence away
	std::optional<Presence> sent;
	int nonce = 0;
	// Sleeps until the time is over or the presence has to stop. With 'orChanged' also until there's something new to send.
	auto wait = [&](std::chrono::milliseconds time, bool orChanged) {
		std::unique_lock lock(s_mutex);
		s_changed.wait_for(lock, stop, time, [&] { return orChanged && s_wanted != sent; });
	};

	while (!stop.stop_requested()) {
		if (!pipe.IsOpen()) {
			sent.reset();
			if (!pipe.Connect(stop)) {
				wait(10s, false); // Discord isn't running, try again later
				continue;
			}
		}
		Presence wanted;
		{
			std::lock_guard lock(s_mutex);
			wanted = s_wanted;
		}
		bool gotMessage = false;
		if (wanted != sent) {
			if (!pipe.SendMessageText(ActivityMessage(wanted, ++nonce))) {
				pipe.Close();
				wait(1s, false);
				continue;
			}
			sent = wanted;
			wait(4s, false); // Discord allows 5 updates in 20 seconds
		}
		else {
			wait(2s, true);
		}
		if (!pipe.Receive(gotMessage)) {
			pipe.Close();
			wait(1s, false);
		}
	}
}

} // namespace

void DiscordPresence_Update(const game& g) {
	if (!g.config.system.discordPresence) {
		DiscordPresence_Shutdown();
		return;
	}
	// Four times a second is plenty.
	static std::chrono::steady_clock::time_point next;
	const auto now = std::chrono::steady_clock::now();
	if (s_thread.joinable() && now < next) return;
	next = now + 250ms;

	Presence presence = CurrentPresence(g);
	{
		std::lock_guard lock(s_mutex);
		// The elapsed time starts again with every other song, but not for a retry or the result screen.
		const bool sameStart = s_thread.joinable() && presence.details == s_wanted.details;
		presence.start = sameStart ? s_wanted.start : static_cast<long long>(std::time(nullptr));
		if (s_thread.joinable() && presence == s_wanted) return;
		s_wanted = std::move(presence);
	}
	if (s_thread.joinable()) s_changed.notify_all();
	else s_thread = std::jthread(PresenceThread);
}

void DiscordPresence_Shutdown() {
	if (!s_thread.joinable()) return;
	s_thread.request_stop();
	s_thread.join();
}

bool DiscordPresence_IsConnected() {
	return s_connected;
}
