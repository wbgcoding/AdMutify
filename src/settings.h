#pragma once

#include <string>
#include <string_view>

// How an ad is handled: mute, lower, or mute and play own music.
enum class Mode { Mute, Lower, Music };
enum class MediaMode { Off, Lower, Mute, Pause };
// Source of the own music: one file (looped), a folder shuffled or in name order.
enum class AdMusic { File, Shuffle, Order };
// The Spotify account plan as Spotify's window title last showed it (see spotify_plan.h).
enum class SpotifyPlan { Unknown, Free, Premium };
// ini code of a plan ("unknown", "free", "premium") and the reverse; unknown text gives Unknown.
const char* PlanCode(SpotifyPlan plan);
SpotifyPlan PlanFromCode(std::string_view code);
enum class Language { System, English, German, Spanish, Portuguese, Italian, Dutch, Polish, Turkish, Japanese, Chinese };
constexpr int kLanguageCount = 11;
// Order of the language choice: System, English, then the others alphabetically by their own name.
constexpr Language kLanguageMenuOrder[kLanguageCount] = {
    Language::System, Language::English, Language::German,  Language::Spanish,  Language::Italian, Language::Dutch,
    Language::Polish, Language::Portuguese, Language::Turkish, Language::Japanese, Language::Chinese};
// ini code of a language ("system", "en", "de", ...) and the reverse; unknown text gives System.
const char* LanguageCode(Language language);
Language LanguageFromCode(std::string_view code);

struct Settings {
    bool enabled = true;
    Mode mode = Mode::Mute;
    int lowerPercent = 20;
    bool hideTray = false;
    Language language = Language::System;
    bool darkMenus = true;
    // Reaction to video playback in other apps.
    MediaMode media = MediaMode::Off;
    // Level of the video reaction "Lower"; independent of the ad level.
    int mediaPercent = 20;
    // Source for Mode::Music; path is a file (File) or a folder (Shuffle, Order).
    AdMusic adMusic = AdMusic::Shuffle;
    std::wstring adMusicPath;
    int adMusicVolume = 50;
    // Key `trace=1`: turns on the troubleshooting trace at start like --trace. Not in the window; cleared by a reset.
    bool trace = false;
    // Detected, not chosen: the app sets it from Spotify's title, and neither the window nor a reset changes it. It
    // is no field of SettingsDiff or ApplySettingsFields.
    SpotifyPlan plan = SpotifyPlan::Unknown;
    // Key `spotify_plan_override`: free or premium wins over the detected plan, Unknown ("auto") uses it. For a
    // plan detected wrongly; not in the window, cleared by a reset.
    SpotifyPlan planOverride = SpotifyPlan::Unknown;
};

// The plan AdMutify acts on: the override when one is set, else the detected plan.
SpotifyPlan EffectivePlan(const Settings& s);

struct LoadResult {
    Settings settings;
    bool newerVersion = false;
    bool created = false;
    // The file exists but could not be read; defaults are used and the file is left untouched.
    bool readFailed = false;
    unsigned long readError = 0;
    bool saveFailed = false;
    unsigned long saveError = 0;
    // An older file could not be rewritten in the current form; it was read and is used as it is (logged only).
    unsigned long rewriteError = 0;
};

// Pure parts
int ClampLowerPercent(int value);
// 0-100 in steps of 5.
int ClampVolumePercent(int value);
std::string FormatSettings(const Settings& s);
// Returns false only when the text carries an unknown (newer) version.
bool ParseSettings(std::string_view text, Settings& out);

// Paths
std::wstring ExeDir();
bool IsPortable();
// The portable build keeps its data next to the exe without a marker file.
void SetPortableBuild(bool on);
std::wstring DataDir();
std::wstring LogDir();
std::wstring SettingsPath();
std::wstring StatePath();
void SetDataDirOverride(const std::wstring& path);
void SetLogDirOverride(const std::wstring& path);

// File helpers
bool ReadFileUtf8(const std::wstring& path, std::string& out);
bool WriteFileAtomic(const std::wstring& path, std::string_view data, unsigned long* lastError = nullptr);
bool EnsureDirectory(const std::wstring& path);

// Load and save
LoadResult LoadOrCreateSettings();
// True while the file could not be read at start and nothing is written to it.
bool SettingsReadFailed();
// Reads the file again after such a failure. On success the hold is lifted and the file's values are returned
// (defaults when the file is gone; a newer-version file keeps being protected). On failure returns false and
// sets error.
bool RetrySettingsRead(Settings& fromFile, unsigned long* error);
// True when the settings file was found to be from a newer version (it is then never overwritten).
bool SettingsNewerVersion();
// One bit per Settings field, for tracking which fields the user changed.
using SettingsFields = unsigned;
constexpr SettingsFields kAllSettingsFields = (1u << 13) - 1;
// The fields whose values differ between a and b.
SettingsFields SettingsDiff(const Settings& a, const Settings& b);
// base with the given fields taken from changes.
Settings ApplySettingsFields(const Settings& base, const Settings& changes, SettingsFields fields);
// A file with a newer version, or one that could not be read at start, is never overwritten;
// returns true without writing then.
bool SaveSettings(const Settings& s, unsigned long* lastError = nullptr);
