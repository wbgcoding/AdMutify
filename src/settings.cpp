#include "settings.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>

#include "util.h"

namespace {

std::wstring g_dataOverride;
std::wstring g_logOverride;
bool g_newerVersionSeen = false;
// The file exists but could not be read this run; saving must not replace it with defaults.
bool g_readFailedSeen = false;

bool ParseInt(std::string_view s, int& out) {
    int v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) return false;
    out = v;
    return true;
}

bool ParseBool(std::string_view s, bool& out) {
    if (s == "1") { out = true; return true; }
    if (s == "0") { out = false; return true; }
    return false;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) result = p;
    CoTaskMemFree(p);
    return result;
}

}  // namespace

int ClampLowerPercent(int value) {
    if (value < 0) value = 0;
    if (value > 90) value = 90;
    return (value + 2) / 5 * 5;
}

int ClampVolumePercent(int value) {
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    return (value + 2) / 5 * 5;
}

namespace {
const char* AdMusicCode(AdMusic m) {
    switch (m) {
        case AdMusic::File: return "file";
        case AdMusic::Order: return "order";
        default: return "shuffle";
    }
}

// Line breaks would end the value early; a path cannot contain them anyway.
bool IniSafe(std::wstring_view s) { return s.find_first_of(L"\r\n") == std::wstring_view::npos; }

// True when every line is empty, a comment or a key this build reads. Only such a file is rewritten in the
// current form at start: a key from a later build, a line of the user's own or another encoding (UTF-16 from
// Notepad reads as one line with NUL bytes) would be lost by the rewrite.
bool OnlyKnownLines(std::string_view text) {
    static constexpr std::string_view kKeys[] = {"version", "enabled", "mode", "lower_percent", "hide_tray", "language",
                                                 "dark_menus", "media", "media_percent", "ad_music", "ad_music_path",
                                                 "ad_music_volume", "trace", "spotify_plan",
                                                 "spotify_plan_override"};
    if (text.find('\0') != std::string_view::npos) return false;
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = Trim(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line.front() == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) return false;
        if (std::find(std::begin(kKeys), std::end(kKeys), Trim(line.substr(0, eq))) == std::end(kKeys)) return false;
    }
    return true;
}
}  // namespace

const char* PlanCode(SpotifyPlan plan) {
    switch (plan) {
        case SpotifyPlan::Free: return "free";
        case SpotifyPlan::Premium: return "premium";
        case SpotifyPlan::Unknown: break;
    }
    return "unknown";
}

SpotifyPlan EffectivePlan(const Settings& s) { return s.planOverride != SpotifyPlan::Unknown ? s.planOverride : s.plan; }

SpotifyPlan PlanFromCode(std::string_view code) {
    if (code == "free") return SpotifyPlan::Free;
    if (code == "premium") return SpotifyPlan::Premium;
    return SpotifyPlan::Unknown;
}

namespace {
constexpr const char* kLanguageCodes[kLanguageCount] = {"system", "en", "de", "es", "pt", "it", "nl", "pl", "tr", "ja", "zh"};
}

const char* LanguageCode(Language language) {
    size_t i = static_cast<size_t>(language);
    return i < static_cast<size_t>(kLanguageCount) ? kLanguageCodes[i] : kLanguageCodes[0];
}

Language LanguageFromCode(std::string_view code) {
    for (int i = 1; i < kLanguageCount; ++i)
        if (code == kLanguageCodes[i]) return static_cast<Language>(i);
    return Language::System;
}

std::string FormatSettings(const Settings& s) {
    // Grouped by topic, each key with a short comment, so the file explains itself to anyone editing it by hand.
    std::string out;
    auto section = [&](const char* title) {
        out += "\r\n\r\n# ==== ";
        out += title;
        out += " ====\r\n";
    };
    auto key = [&](const char* comment, const char* name, const std::string& value, const char* fallback) {
        out += "\r\n# ";
        out += comment;
        out += " [default: ";
        out += fallback;
        out += "]\r\n";
        out += name;
        out += "=";
        out += value;
        out += "\r\n";
    };
    out += "# AdMutify settings\r\n";
    out += "# Exit AdMutify before editing; changes apply at the next start.\r\n";
    out += "# An invalid value falls back to its default, shown as [default: ...].\r\n";
    out += "# Start with Windows is not set here: it is the entry in the Windows startup apps.\r\n";

    section("General");
    key("AdMutify on (1) or off (0).", "enabled", s.enabled ? "1" : "0", "1");
    key("Language: system, en, de, es, pt, it, nl, pl, tr, ja or zh.", "language", LanguageCode(s.language),
        "system");

    section("During ads");
    key("mute, lower, or music (mute Spotify and play your own music).", "mode",
        s.mode == Mode::Lower ? "lower" : (s.mode == Mode::Music ? "music" : "mute"), "mute");
    key("mode=lower: Spotify volume, 0 to 90 percent in steps of 5.", "lower_percent", std::to_string(s.lowerPercent),
        "20");
    key("mode=music: file (one file looped), shuffle or order (all files of a folder).", "ad_music",
        AdMusicCode(s.adMusic), "shuffle");
    // The path may be long (long paths are allowed); a line break would end the value early.
    key("mode=music: path of the music file or folder.", "ad_music_path",
        IniSafe(s.adMusicPath) ? WideToUtf8(s.adMusicPath) : std::string(), "empty");
    key("mode=music: music volume, 0 to 100 percent in steps of 5.", "ad_music_volume",
        std::to_string(s.adMusicVolume), "50");

    section("During videos");
    key("off, lower, mute or pause Spotify.", "media",
        s.media == MediaMode::Lower ? "lower"
        : (s.media == MediaMode::Mute ? "mute" : (s.media == MediaMode::Pause ? "pause" : "off")),
        "off");
    key("media=lower: Spotify volume, 0 to 90 percent in steps of 5.", "media_percent", std::to_string(s.mediaPercent),
        "20");

    section("Tray");
    key("No tray icon when starting with Windows (1) or icon shown (0).", "hide_tray", s.hideTray ? "1" : "0", "0");
    key("Tray menu follows the dark mode of Windows (1) or stays light (0).", "dark_menus", s.darkMenus ? "1" : "0",
        "1");

    section("Spotify plan");
    key("Set the plan by hand if it is detected wrongly: auto (detect it), free (mute ads) or premium (no ads).",
        "spotify_plan_override", s.planOverride == SpotifyPlan::Unknown ? "auto" : PlanCode(s.planOverride), "auto");
    key("Detected plan, kept up to date by AdMutify: unknown, free or premium.", "spotify_plan", PlanCode(s.plan),
        "unknown");

    section("Troubleshooting");
    key("Log window titles and media tracks (1) or not (0).", "trace", s.trace ? "1" : "0", "0");

    section("File format");
    out += "\r\n# version: set by AdMutify. Do not change it.\r\nversion=2\r\n";
    return out;
}

bool ParseSettings(std::string_view text, Settings& out) {
    Settings s;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);

    bool newer = false;
    // A file without a version line counts as current; only a version 1 file is migrated.
    int fileVersion = 2;
    std::string_view legacyMusic;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = Trim(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line.front() == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::string_view key = Trim(line.substr(0, eq));
        std::string_view val = Trim(line.substr(eq + 1));

        int n = 0;
        bool b = false;
        if (key == "version") {
            if (ParseInt(val, n)) {
                if (n > 2) newer = true;
                else if (n < 2) fileVersion = 1;
            }
        } else if (key == "enabled") {
            if (ParseBool(val, b)) s.enabled = b;
        } else if (key == "mode") {
            if (val == "mute") s.mode = Mode::Mute;
            else if (val == "lower") s.mode = Mode::Lower;
            else if (val == "music") s.mode = Mode::Music;
            else s.mode = Mode::Mute;
        } else if (key == "lower_percent") {
            if (ParseInt(val, n)) s.lowerPercent = ClampLowerPercent(n);
        } else if (key == "hide_tray") {
            if (ParseBool(val, b)) s.hideTray = b;
        } else if (key == "language") {
            s.language = LanguageFromCode(val);
        } else if (key == "dark_menus") {
            if (ParseBool(val, b)) s.darkMenus = b;
        } else if (key == "media") {
            if (val == "lower") s.media = MediaMode::Lower;
            else if (val == "mute") s.media = MediaMode::Mute;
            else if (val == "pause") s.media = MediaMode::Pause;
            else s.media = MediaMode::Off;
        } else if (key == "media_percent") {
            if (ParseInt(val, n)) s.mediaPercent = ClampLowerPercent(n);
        } else if (key == "ad_music") {
            legacyMusic = val;
            if (val == "file") s.adMusic = AdMusic::File;
            else if (val == "order") s.adMusic = AdMusic::Order;
            else s.adMusic = AdMusic::Shuffle;
        } else if (key == "ad_music_path") {
            s.adMusicPath = Utf8ToWide(val);
        } else if (key == "ad_music_volume") {
            if (ParseInt(val, n)) s.adMusicVolume = ClampVolumePercent(n);
        } else if (key == "trace") {
            if (ParseBool(val, b)) s.trace = b;
        } else if (key == "spotify_plan") {
            s.plan = PlanFromCode(val);
        } else if (key == "spotify_plan_override") {
            s.planOverride = PlanFromCode(val);
        }
    }
    if (newer) {
        out = Settings{};
        return false;
    }
    // Version 1 had the music as a separate setting; a chosen source now means the music mode.
    if (fileVersion < 2 && (legacyMusic == "file" || legacyMusic == "shuffle" || legacyMusic == "order")) s.mode = Mode::Music;
    out = s;
    return true;
}

std::wstring ExeDir() {
    // The exe cannot move while it runs, and Log() asks for the directory on every line.
    static const std::wstring dir = [] {
        std::wstring path = ExePath();
        size_t slash = path.find_last_of(L'\\');
        return slash == std::wstring::npos ? path : path.substr(0, slash);
    }();
    return dir;
}

namespace {
bool g_portableBuild = false;
}  // namespace

void SetPortableBuild(bool on) { g_portableBuild = on; }

bool IsPortable() {
    if (g_portableBuild) return true;
    // The marker is looked up once, like the exe folder: Log() asks for the paths on every line.
    static const bool marker = GetFileAttributesW((ExeDir() + L"\\portable.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    return marker;
}

std::wstring DataDir() {
    if (!g_dataOverride.empty()) return g_dataOverride;
    // Resolved on first use, after SetPortableBuild at start; the overrides above stay live for tests.
    static const std::wstring dir = [] {
        if (IsPortable()) return ExeDir();
        // A failed folder lookup must not turn into a path at the drive root.
        std::wstring base = KnownFolder(FOLDERID_RoamingAppData);
        return base.empty() ? ExeDir() : base + L"\\AdMutify";
    }();
    return dir;
}

std::wstring LogDir() {
    if (!g_logOverride.empty()) return g_logOverride;
    static const std::wstring dir = [] {
        if (IsPortable()) return ExeDir() + L"\\logs";
        std::wstring base = KnownFolder(FOLDERID_LocalAppData);
        return base.empty() ? ExeDir() + L"\\logs" : base + L"\\AdMutify\\logs";
    }();
    return dir;
}

std::wstring SettingsPath() { return DataDir() + L"\\settings.ini"; }
std::wstring StatePath() { return DataDir() + L"\\state.ini"; }

void SetDataDirOverride(const std::wstring& path) { g_dataOverride = path; }
void SetLogDirOverride(const std::wstring& path) { g_logOverride = path; }

bool ReadFileUtf8(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.clear();
    char buf[4096];
    DWORD got = 0;
    BOOL ok = TRUE;
    while ((ok = ReadFile(h, buf, sizeof(buf), &got, nullptr)) != FALSE && got > 0) out.append(buf, got);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) {
        out.clear();
        SetLastError(err);
        return false;
    }
    return true;
}

bool EnsureDirectory(const std::wstring& path) {
    int r = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    if (r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS) return true;
    // A drive root cannot be created ("access denied"), yet it is there. "E:" alone would mean the current folder.
    const DWORD attrs = path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW((path + L"\\").c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) return true;
    // The shell call returns the error code without setting the thread's last error.
    SetLastError(static_cast<DWORD>(r));
    return false;
}

namespace {

// Temp files of writers that died between create and rename; a live writer finishes within moments.
void RemoveStaleTempFiles() {
    std::wstring dir = DataDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.ini.*.tmp").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER now;
    now.LowPart = nowFt.dwLowDateTime;
    now.HighPart = nowFt.dwHighDateTime;
    const ULONGLONG kOneHour = 36000000000ULL;  // 100 ns units
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER written;
        written.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        written.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (now.QuadPart > written.QuadPart && now.QuadPart - written.QuadPart > kOneHour)
            DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

}  // namespace

bool WriteFileAtomic(const std::wstring& path, std::string_view data, unsigned long* lastError) {
    auto fail = [&](DWORD err) {
        if (lastError) *lastError = err;
        return false;
    };
    size_t slash = path.find_last_of(L'\\');
    if (slash != std::wstring::npos && !EnsureDirectory(path.substr(0, slash))) return fail(GetLastError());

    // Unique per call so two writers (threads or processes) never share a temp file.
    static std::atomic<unsigned> counter{0};
    std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) +
                       L"." + std::to_wstring(counter.fetch_add(1)) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(GetLastError());
    DWORD written = 0;
    bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size() &&
              FlushFileBuffers(h);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (ok) {
        // A scanner or sync client may hold the target for a moment right after it was written.
        for (int attempt = 0;; ++attempt) {
            if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) break;
            err = GetLastError();
            // Growing waits, about half a second in all: a scan or a second writer can outlast a fixed 100 ms.
            if (attempt >= 9 || (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED)) {
                ok = false;
                break;
            }
            Sleep(10 + 10 * attempt);
        }
    }
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return fail(err);
    }
    if (lastError) *lastError = 0;
    return true;
}

bool SaveSettings(const Settings& s, unsigned long* lastError) {
    if (g_newerVersionSeen || g_readFailedSeen) {
        if (lastError) *lastError = 0;
        return true;
    }
    return WriteFileAtomic(SettingsPath(), FormatSettings(s), lastError);
}

LoadResult LoadOrCreateSettings() {
    LoadResult r;
    g_newerVersionSeen = false;
    g_readFailedSeen = false;
    RemoveStaleTempFiles();
    std::string text;
    if (!ReadFileUtf8(SettingsPath(), text)) {
        DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            // Locked or unreadable right now: run on defaults and leave the file alone.
            r.readFailed = true;
            r.readError = err;
            g_readFailedSeen = true;
            return r;
        }
        r.created = true;
        r.saveFailed = !SaveSettings(r.settings, &r.saveError);
        return r;
    }
    if (!ParseSettings(text, r.settings)) {
        r.newerVersion = true;
        g_newerVersionSeen = true;
    } else if (OnlyKnownLines(text) && text != FormatSettings(r.settings)) {
        // A file from an older build (no comments, a missing key) or with a hand-edited value that did not read is
        // written again in the current form, so it always lists and explains every key with the values in use. The
        // values read are in use either way, so a file that cannot be written (read-only) is no error to report.
        unsigned long err = 0;
        if (!SaveSettings(r.settings, &err)) r.rewriteError = err ? err : ERROR_GEN_FAILURE;
    }
    return r;
}

bool SettingsReadFailed() { return g_readFailedSeen; }

bool RetrySettingsRead(Settings& fromFile, unsigned long* error) {
    fromFile = Settings{};
    if (!g_readFailedSeen) return true;
    std::string text;
    if (!ReadFileUtf8(SettingsPath(), text)) {
        DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            if (error) *error = err;
            return false;
        }
    } else if (!ParseSettings(text, fromFile)) {
        g_newerVersionSeen = true;
    }
    g_readFailedSeen = false;
    return true;
}

bool SettingsNewerVersion() { return g_newerVersionSeen; }

namespace {

// Visits every Settings field with its bit; the one list both SettingsDiff and ApplySettingsFields walk.
template <typename F>
void ForEachSettingsField(Settings& a, const Settings& b, F f) {
    unsigned bit = 1;
    auto next = [&](auto& x, const auto& y) {
        f(x, y, bit);
        bit <<= 1;
    };
    next(a.enabled, b.enabled);
    next(a.mode, b.mode);
    next(a.lowerPercent, b.lowerPercent);
    next(a.hideTray, b.hideTray);
    next(a.language, b.language);
    next(a.darkMenus, b.darkMenus);
    next(a.media, b.media);
    next(a.mediaPercent, b.mediaPercent);
    next(a.adMusic, b.adMusic);
    next(a.adMusicPath, b.adMusicPath);
    next(a.adMusicVolume, b.adMusicVolume);
    next(a.trace, b.trace);
    next(a.planOverride, b.planOverride);
}

}  // namespace

SettingsFields SettingsDiff(const Settings& a, const Settings& b) {
    SettingsFields out = 0;
    Settings copy = a;
    ForEachSettingsField(copy, b, [&](auto& x, const auto& y, unsigned bit) {
        if (x != y) out |= bit;
    });
    return out;
}

Settings ApplySettingsFields(const Settings& base, const Settings& changes, SettingsFields fields) {
    Settings out = base;
    ForEachSettingsField(out, changes, [&](auto& x, const auto& y, unsigned bit) {
        if (fields & bit) x = y;
    });
    return out;
}
