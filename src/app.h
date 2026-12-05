#pragma once

#include <windows.h>

#include <string>

#include "settings.h"

struct AppOptions {
    bool autostart = false;
    bool secondInstance = false;
    bool trace = false;
    // Open the settings window at start (setup's "Start AdMutify" after installing).
    bool showSettings = false;
};

// Runs the tray application until it is closed. Returns the process exit code.
int RunApp(HINSTANCE inst, const AppOptions& options);

// Settings access for the settings window.
const Settings& CurrentSettings();
// The status line of the tray tooltip (ad muted, no ad, disabled, ...).
const std::wstring& CurrentStatus();
// True while Spotify's title last proved a Premium account; the window then hides the ad choices.
bool SpotifyPremium();
// Stores new settings: saves them, applies language, enabled state and mode right away. replaceAll (reset) makes
// every field win over a settings file that could not be read until now, not only the fields that changed.
void CommitSettings(const Settings& settings, bool replaceAll = false);

#ifdef ADMUTIFY_REVIEW
// Review tool: keep settings in memory only; nothing is saved and no state logic runs.
void AppUseInMemorySettings(const Settings& settings);
// Review tool: show the window as for a Premium account.
void AppSetPremiumForReview(bool premium);
#endif
