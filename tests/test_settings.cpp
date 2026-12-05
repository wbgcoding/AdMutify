#include <windows.h>

#include <atomic>
#include <iterator>
#include <string>
#include <thread>

#include "settings.h"
#include "test.h"
#include "test_helpers.h"

TEST_FILE_GROUP(Logic);

namespace {

void RemoveSettingsFile() {
    DeleteFileW(SettingsPath().c_str());
}

}  // namespace

TEST(settings_roundtrip) {
    Settings s;
    s.enabled = false;
    s.mode = Mode::Lower;
    s.lowerPercent = 35;
    s.hideTray = true;
    s.language = Language::German;
    s.darkMenus = false;
    Settings back;
    CHECK(ParseSettings(FormatSettings(s), back));
    CHECK(back.enabled == false);
    CHECK(back.mode == Mode::Lower);
    CHECK(back.lowerPercent == 35);
    CHECK(back.hideTray == true);
    CHECK(back.language == Language::German);
    CHECK(back.darkMenus == false);

    s.language = Language::English;
    CHECK(ParseSettings(FormatSettings(s), back));
    CHECK(back.language == Language::English);
}

TEST(settings_file_comments_every_key) {
    const std::string text = FormatSettings(Settings{});
    // Header first; the version line sits under its own comment in the last section, away from the values.
    CHECK(text.rfind("# AdMutify settings\r\n", 0) == 0);
    CHECK(text.find("\r\n# version: set by AdMutify. Do not change it.\r\nversion=2\r\n") != std::string::npos);
    CHECK(text.size() >= 11 && text.compare(text.size() - 11, 11, "version=2\r\n") == 0);
    for (const char* key : {"enabled", "mode", "lower_percent", "ad_music", "ad_music_path", "ad_music_volume", "media",
                            "media_percent", "language", "hide_tray", "dark_menus", "trace", "spotify_plan",
                            "spotify_plan_override"}) {
        const size_t at = text.find(std::string("\r\n") + key + "=");
        CHECK(at != std::string::npos);
        if (at == std::string::npos) continue;
        const size_t lineStart = text.rfind("\r\n", at - 1);
        CHECK(lineStart != std::string::npos && text.compare(lineStart + 2, 2, "# ") == 0);
        // Every comment ends with the standard value of its key.
        if (lineStart != std::string::npos) {
            const std::string comment = text.substr(lineStart + 2, at - lineStart - 2);
            CHECK(comment.find(" [standard: ") != std::string::npos && comment.back() == ']');
        }
    }
    CHECK(text.find("\r\nenabled=1\r\n") != std::string::npos);
    CHECK(text.find("# AdMutify on (1) or off (0). [standard: 1]\r\nenabled=") != std::string::npos);
    CHECK(text.find("[standard: empty]\r\nad_music_path=\r\n") != std::string::npos);
    // The comments are skipped when the file is read back.
    Settings back;
    CHECK(ParseSettings(text, back));
    CHECK(SettingsDiff(back, Settings{}) == 0);
}

TEST(settings_trace_key) {
    Settings s;
    CHECK(!s.trace);
    // Always written, so the file lists every key.
    CHECK(FormatSettings(s).find("\r\ntrace=0\r\n") != std::string::npos);
    Settings back;
    back.trace = true;
    CHECK(ParseSettings(FormatSettings(s), back));
    CHECK(!back.trace);
    s.trace = true;
    CHECK(FormatSettings(s).find("trace=1\r\n") != std::string::npos);
    CHECK(ParseSettings(FormatSettings(s), back));
    CHECK(back.trace);
    CHECK(ParseSettings("version=1\r\ntrace=0\r\n", back));
    CHECK(!back.trace);
    CHECK(ParseSettings("version=1\r\ntrace=yes\r\n", back));
    CHECK(!back.trace);
    // A reset (default settings) clears it.
    CHECK(FormatSettings(Settings{}).find("\r\ntrace=0\r\n") != std::string::npos);
    // The merge after a failed read keeps the file's value unless the user changed it.
    Settings fromFile;
    fromFile.trace = true;
    CHECK(MergeSettingsChange(fromFile, Settings{}, Settings{}).trace);
    Settings shown;
    shown.trace = true;
    CHECK(!MergeSettingsChange(fromFile, shown, Settings{}).trace);
}

TEST(settings_merge_keeps_changes_made_while_locked) {
    // Start on defaults (file locked), change the level while still locked (memory only), then turn the app off
    // once the file reads again. Merged against the start defaults, both changes survive; merged against the
    // in-memory values, the level change would fall back to the file's 50.
    Settings fromFile;
    fromFile.lowerPercent = 50;
    fromFile.darkMenus = false;
    Settings requested;
    requested.lowerPercent = 30;
    requested.enabled = false;
    Settings out = MergeSettingsChange(fromFile, Settings{}, requested);
    CHECK(out.lowerPercent == 30);
    CHECK(!out.enabled);
    CHECK(!out.darkMenus);
    Settings inMemory;
    inMemory.lowerPercent = 30;
    CHECK(MergeSettingsChange(fromFile, inMemory, requested).lowerPercent == 50);
}

TEST(settings_fields_cover_every_field) {
    Settings a;
    Settings b;
    b.enabled = false;
    b.mode = Mode::Music;
    b.lowerPercent = 70;
    b.hideTray = true;
    b.language = Language::German;
    b.darkMenus = false;
    b.media = MediaMode::Pause;
    b.mediaPercent = 40;
    b.adMusic = AdMusic::File;
    b.adMusicPath = L"C:\\Music\\a.mp3";
    b.adMusicVolume = 10;
    b.trace = true;
    b.planOverride = SpotifyPlan::Free;
    CHECK(SettingsDiff(a, b) == 0x1FFFu);
    CHECK(SettingsDiff(a, b) == kAllSettingsFields);
    CHECK(SettingsDiff(a, a) == 0);
    Settings copied = ApplySettingsFields(a, b, kAllSettingsFields);
    CHECK(SettingsDiff(copied, b) == 0);
    CHECK(SettingsDiff(ApplySettingsFields(a, b, 0), a) == 0);
}

TEST(settings_locked_change_back_to_default_wins_over_file) {
    // Start on defaults (file locked with lowerPercent=50 inside), move the level to 30 and back to the default 20
    // while still locked, then the file reads again. Every field touched while locked wins, even at its default.
    Settings fromFile;
    fromFile.lowerPercent = 50;
    fromFile.adMusicVolume = 80;
    Settings start;
    Settings step1 = start;
    step1.lowerPercent = 30;
    SettingsFields touched = SettingsDiff(start, step1);
    Settings step2 = step1;
    step2.lowerPercent = Settings{}.lowerPercent;
    touched |= SettingsDiff(step1, step2);
    Settings out = ApplySettingsFields(fromFile, step2, touched);
    CHECK(out.lowerPercent == 20);
    CHECK(out.adMusicVolume == 80);
    // The old merge against the start defaults lost it: the file's 50 came back.
    CHECK(MergeSettingsChange(fromFile, Settings{}, step2).lowerPercent == 50);
    // Reset replaces every field, so the file's values are gone even where nothing differed from the defaults.
    Settings reset = ApplySettingsFields(fromFile, Settings{}, kAllSettingsFields);
    CHECK(reset.lowerPercent == 20);
    CHECK(reset.adMusicVolume == 50);
}

TEST(settings_language_codes) {
    struct Case {
        Language language;
        const char* code;
    };
    const Case cases[] = {{Language::System, "system"}, {Language::English, "en"},    {Language::German, "de"},
                          {Language::Spanish, "es"},   {Language::Portuguese, "pt"}, {Language::Italian, "it"},
                          {Language::Dutch, "nl"},     {Language::Polish, "pl"},     {Language::Turkish, "tr"},
                          {Language::Japanese, "ja"},  {Language::Chinese, "zh"}};
    CHECK(static_cast<int>(std::size(cases)) == kLanguageCount);
    for (const Case& c : cases) {
        CHECK(std::string(LanguageCode(c.language)) == c.code);
        CHECK(LanguageFromCode(c.code) == c.language);
        Settings s;
        s.language = c.language;
        Settings back;
        back.language = c.language == Language::Dutch ? Language::Polish : Language::Dutch;
        CHECK(ParseSettings(FormatSettings(s), back));
        CHECK(back.language == c.language);
        CHECK(FormatSettings(s).find(std::string("language=") + c.code + "\r\n") != std::string::npos);
        Settings parsed;
        parsed.language = c.language == Language::Dutch ? Language::Polish : Language::Dutch;
        CHECK(ParseSettings(std::string("version=1\r\nlanguage=") + c.code + "\r\n", parsed));
        CHECK(parsed.language == c.language);
    }
    CHECK(LanguageFromCode("klingon") == Language::System);
    CHECK(LanguageFromCode("") == Language::System);
    CHECK(LanguageFromCode("DE") == Language::System);
}

TEST(settings_media_roundtrip) {
    Settings s;
    CHECK(s.media == MediaMode::Off);
    Settings back;
    for (MediaMode m : {MediaMode::Off, MediaMode::Lower, MediaMode::Mute, MediaMode::Pause}) {
        s.media = m;
        back.media = MediaMode::Mute;
        CHECK(ParseSettings(FormatSettings(s), back));
        CHECK(back.media == m);
    }
    CHECK(ParseSettings("version=1\r\nmedia=pause\r\n", back));
    CHECK(back.media == MediaMode::Pause);
    CHECK(ParseSettings("version=1\r\nmedia=loud\r\n", back));
    CHECK(back.media == MediaMode::Off);
    CHECK(ParseSettings("version=1\r\nlanguage=de\r\n", back));
    CHECK(back.media == MediaMode::Off);
}

TEST(settings_media_percent) {
    Settings s;
    CHECK(s.mediaPercent == 20);
    s.mediaPercent = 45;
    s.lowerPercent = 30;
    Settings back;
    CHECK(ParseSettings(FormatSettings(s), back));
    CHECK(back.mediaPercent == 45);
    CHECK(back.lowerPercent == 30);
    CHECK(ParseSettings("version=1\nmedia_percent=97\n", back));
    CHECK(back.mediaPercent == 90);
    CHECK(ParseSettings("version=1\nmedia_percent=23\n", back));
    CHECK(back.mediaPercent == 25);
    CHECK(ParseSettings("version=1\nmedia_percent=-4\n", back));
    CHECK(back.mediaPercent == 0);
    CHECK(ParseSettings("version=1\nlower_percent=60\n", back));
    CHECK(back.mediaPercent == 20);
    CHECK(back.lowerPercent == 60);
}

TEST(settings_file_roundtrip) {
    RemoveSettingsFile();
    Settings s;
    s.mode = Mode::Lower;
    s.lowerPercent = 50;
    unsigned long err = 1;
    CHECK(SaveSettings(s, &err));
    CHECK(err == 0);
    LoadResult r = LoadOrCreateSettings();
    CHECK(!r.created);
    CHECK(!r.newerVersion);
    CHECK(r.settings.mode == Mode::Lower);
    CHECK(r.settings.lowerPercent == 50);
}

TEST(settings_load_rewrites_an_older_file_with_comments) {
    RemoveSettingsFile();
    CHECK(WriteFileAtomic(SettingsPath(), "version=2\r\nenabled=0\r\nmode=lower\r\nlower_percent=33\r\n"));
    LoadResult r = LoadOrCreateSettings();
    CHECK(!r.saveFailed);
    CHECK(!r.settings.enabled);
    CHECK(r.settings.mode == Mode::Lower);
    CHECK(r.settings.lowerPercent == 35);
    std::string text;
    CHECK(ReadFileUtf8(SettingsPath(), text));
    CHECK(text == FormatSettings(r.settings));
    CHECK(text.find("\r\n# ==== During ads ====\r\n") != std::string::npos);
    CHECK(text.find("\r\nlower_percent=35\r\n") != std::string::npos);
    // A file already in the current form is left as it is.
    FILETIME before{};
    FILETIME after{};
    HANDLE h = CreateFileW(SettingsPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    GetFileTime(h, nullptr, nullptr, &before);
    CloseHandle(h);
    Sleep(20);
    LoadOrCreateSettings();
    h = CreateFileW(SettingsPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    GetFileTime(h, nullptr, nullptr, &after);
    CloseHandle(h);
    CHECK(CompareFileTime(&before, &after) == 0);
    RemoveSettingsFile();
}

// Rewriting an older file is a courtesy: a file that cannot be written (read-only) is read as before, and no save
// error is shown at every start.
TEST(settings_load_older_read_only_file_is_no_save_error) {
    RemoveSettingsFile();
    CHECK(WriteFileAtomic(SettingsPath(), "version=2\r\nmode=lower\r\n"));
    CHECK(SetFileAttributesW(SettingsPath().c_str(), FILE_ATTRIBUTE_READONLY));
    LoadResult r = LoadOrCreateSettings();
    SetFileAttributesW(SettingsPath().c_str(), FILE_ATTRIBUTE_NORMAL);
    CHECK(!r.saveFailed);
    CHECK(r.rewriteError != 0);
    CHECK(r.settings.mode == Mode::Lower);
    std::string text;
    CHECK(ReadFileUtf8(SettingsPath(), text));
    CHECK(text == "version=2\r\nmode=lower\r\n");
    RemoveSettingsFile();
}

// The rewrite only touches a file AdMutify fully understands: a key from a later build, a line of the user's own or a
// file in another encoding (UTF-16 from Notepad) is kept as it is.
TEST(settings_load_keeps_a_file_it_does_not_fully_understand) {
    const std::string kept[] = {
        "version=2\r\nmode=lower\r\nfuture_key=1\r\n",
        "version=2\r\nmode=lower\r\nsome note without a key\r\n",
        std::string("\xFF\xFEv\0e\0r\0s\0i\0o\0n\0=\0" "2\0\r\0\n\0", 24),
    };
    for (const std::string& text : kept) {
        RemoveSettingsFile();
        CHECK(WriteFileAtomic(SettingsPath(), text));
        LoadResult r = LoadOrCreateSettings();
        CHECK(!r.saveFailed);
        std::string after;
        CHECK(ReadFileUtf8(SettingsPath(), after));
        CHECK(after == text);
    }
    RemoveSettingsFile();
}

TEST(settings_load_or_create_without_file) {
    RemoveSettingsFile();
    LoadResult r = LoadOrCreateSettings();
    CHECK(r.created);
    CHECK(!r.saveFailed);
    CHECK(r.settings.enabled);
    CHECK(r.settings.mode == Mode::Mute);
    CHECK(r.settings.lowerPercent == 20);
    CHECK(GetFileAttributesW(SettingsPath().c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(settings_defaults) {
    Settings d;
    Settings parsed;
    CHECK(ParseSettings("", parsed));
    CHECK(parsed.enabled == d.enabled);
    CHECK(parsed.mode == d.mode);
    CHECK(parsed.lowerPercent == d.lowerPercent);
    CHECK(parsed.hideTray == d.hideTray);
    CHECK(parsed.language == d.language);
    CHECK(parsed.darkMenus == d.darkMenus);
}

TEST(settings_newer_version_keeps_file) {
    RemoveSettingsFile();
    const std::string original = "version=3\r\nenabled=0\r\nmode=lower\r\nfuture_key=1\r\n";
    CHECK(WriteFileAtomic(SettingsPath(), original));
    LoadResult r = LoadOrCreateSettings();
    CHECK(r.newerVersion);
    CHECK(r.settings.enabled);
    CHECK(r.settings.mode == Mode::Mute);
    Settings other;
    other.enabled = false;
    CHECK(SaveSettings(other));
    std::string after;
    CHECK(ReadFileUtf8(SettingsPath(), after));
    CHECK(after == original);
    RemoveSettingsFile();
    LoadOrCreateSettings();
}

TEST(settings_unreadable_file_is_kept) {
    RemoveSettingsFile();
    const std::string original = "version=1\r\nenabled=0\r\nmode=lower\r\n";
    CHECK(WriteFileAtomic(SettingsPath(), original));
    // An exclusive open makes the read fail with a sharing violation.
    HANDLE lock = CreateFileW(SettingsPath().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    LoadResult r = LoadOrCreateSettings();
    CHECK(r.readFailed);
    CHECK(!r.created);
    CHECK(r.settings.enabled);
    Settings other;
    other.mode = Mode::Lower;
    CHECK(SaveSettings(other));
    CHECK(r.readError == ERROR_SHARING_VIOLATION);
    // Still locked: the retry fails and keeps the hold.
    Settings fromFile;
    unsigned long retryError = 0;
    CHECK(SettingsReadFailed());
    CHECK(!RetrySettingsRead(fromFile, &retryError));
    CHECK(retryError == ERROR_SHARING_VIOLATION);
    CHECK(SettingsReadFailed());
    CloseHandle(lock);
    std::string after;
    CHECK(ReadFileUtf8(SettingsPath(), after));
    CHECK(after == original);
    // Readable again: the hold is lifted and the file's values come back.
    CHECK(RetrySettingsRead(fromFile, &retryError));
    CHECK(!SettingsReadFailed());
    CHECK(!fromFile.enabled);
    CHECK(fromFile.mode == Mode::Lower);
    // Only what the user changed overrides the file: here the language.
    Settings shown;
    Settings changed = shown;
    changed.language = Language::German;
    Settings merged = MergeSettingsChange(fromFile, shown, changed);
    CHECK(merged.language == Language::German);
    CHECK(!merged.enabled);
    CHECK(merged.mode == Mode::Lower);
    RemoveSettingsFile();
    CHECK(WriteFileAtomic(SettingsPath(), original));
    LoadResult again = LoadOrCreateSettings();
    CHECK(!again.readFailed);
    CHECK(!again.settings.enabled);
    RemoveSettingsFile();
    LoadOrCreateSettings();
}

TEST(settings_retry_finds_newer_version) {
    RemoveSettingsFile();
    const std::string original = "version=3\r\nenabled=0\r\nfuture_key=1\r\n";
    CHECK(WriteFileAtomic(SettingsPath(), original));
    HANDLE lock = CreateFileW(SettingsPath().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    LoadResult r = LoadOrCreateSettings();
    CHECK(r.readFailed);
    CHECK(!SettingsNewerVersion());
    CloseHandle(lock);
    Settings fromFile;
    unsigned long err = 0;
    CHECK(RetrySettingsRead(fromFile, &err));
    CHECK(SettingsNewerVersion());
    // The newer file is not overwritten.
    Settings other;
    other.mode = Mode::Lower;
    CHECK(SaveSettings(other));
    std::string after;
    CHECK(ReadFileUtf8(SettingsPath(), after));
    CHECK(after == original);
    RemoveSettingsFile();
    LoadOrCreateSettings();
    CHECK(!SettingsNewerVersion());
}

TEST(settings_percent_clamped) {
    Settings s;
    CHECK(ParseSettings("version=1\nlower_percent=97\n", s));
    CHECK(s.lowerPercent == 90);
    CHECK(ParseSettings("version=1\nlower_percent=23\n", s));
    CHECK(s.lowerPercent == 25);
    CHECK(ParseSettings("version=1\nlower_percent=-4\n", s));
    CHECK(s.lowerPercent == 0);
    CHECK(ParseSettings("version=1\nlower_percent=22\n", s));
    CHECK(s.lowerPercent == 20);
}

TEST(settings_garbage_lines) {
    Settings s;
    CHECK(ParseSettings("\xEF\xBB\xBF# comment\nnonsense\n=\n\x01\x02 junk\nenabled=maybe\nmode=lower\n  hide_tray = 1  \nlanguage=klingon\n", s));
    CHECK(s.mode == Mode::Lower);
    CHECK(s.hideTray);
    CHECK(s.enabled);
    CHECK(s.language == Language::System);
}

TEST_INTEGRATION(settings_concurrent_writes) {
    RemoveSettingsFile();
    std::atomic<int> failures{0};
    auto writer = [&](char fill) {
        for (int i = 0; i < 20; ++i)
            if (!WriteFileAtomic(SettingsPath(), std::string(2000, fill))) ++failures;
    };
    std::thread a(writer, 'a');
    std::thread b(writer, 'b');
    a.join();
    b.join();
    CHECK(failures == 0);
    std::string after;
    CHECK(ReadFileUtf8(SettingsPath(), after));
    CHECK(after.size() == 2000);
    RemoveSettingsFile();
}

TEST(settings_stale_temp_files_removed) {
    std::wstring stale = DataDir() + L"\\settings.ini.1.2.3.tmp";
    std::wstring fresh = DataDir() + L"\\settings.ini.4.5.6.tmp";
    CHECK(WriteFileAtomic(stale, "x"));
    CHECK(WriteFileAtomic(fresh, "x"));
    HANDLE h = CreateFileW(stale.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    FILETIME old;
    GetSystemTimeAsFileTime(&old);
    ULARGE_INTEGER t;
    t.LowPart = old.dwLowDateTime;
    t.HighPart = old.dwHighDateTime;
    t.QuadPart -= 2ULL * 36000000000ULL;
    old.dwLowDateTime = t.LowPart;
    old.dwHighDateTime = t.HighPart;
    SetFileTime(h, nullptr, nullptr, &old);
    CloseHandle(h);
    RemoveSettingsFile();
    LoadOrCreateSettings();
    CHECK(GetFileAttributesW(stale.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(fresh.c_str()) != INVALID_FILE_ATTRIBUTES);
    DeleteFileW(fresh.c_str());
    RemoveSettingsFile();
}

TEST(settings_ensure_directory_sets_error) {
    RemoveSettingsFile();
    CHECK(WriteFileAtomic(SettingsPath(), "x"));
    SetLastError(0);
    CHECK(!EnsureDirectory(SettingsPath() + L"\\sub"));
    CHECK(GetLastError() != 0);
    RemoveSettingsFile();
}
