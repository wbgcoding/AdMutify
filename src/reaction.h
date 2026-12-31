#pragma once

#include "ad_detector.h"
#include "settings.h"

enum class Reason { None, Ad, Media };

// What Spotify's volume should be held at right now. With Reason::None it is left alone.
struct Reaction {
    Reason reason = Reason::None;
    Mode mode = Mode::Mute;
    int percent = 0;
};

// Pure decision. An ad wins over a video; a video only counts for the choices that change the volume (pausing goes
// through DecidePause). videoDeclined: the user turned Spotify back up during this video.
Reaction ChooseReaction(const Settings& settings, AdState state, bool videoPlaying, bool videoDeclined);
