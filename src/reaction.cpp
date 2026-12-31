#include "reaction.h"

#include "ad_music.h"

Reaction ChooseReaction(const Settings& settings, AdState state, bool videoPlaying, bool videoDeclined) {
    const Reaction none{Reason::None, AudioModeFor(settings.mode), settings.lowerPercent};
    if (!settings.enabled) return none;
    if (state == AdState::Ad) return {Reason::Ad, none.mode, none.percent};
    const bool changesVolume = settings.media == MediaMode::Lower || settings.media == MediaMode::Mute;
    if (!changesVolume || !videoPlaying || videoDeclined) return none;
    return {Reason::Media, settings.media == MediaMode::Mute ? Mode::Mute : Mode::Lower, settings.mediaPercent};
}
