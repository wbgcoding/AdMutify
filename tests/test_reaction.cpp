#include "reaction.h"
#include "test.h"

TEST_FILE_GROUP(Logic);

namespace {

Settings Choices(Mode mode, MediaMode media) {
    Settings s;
    s.enabled = true;
    s.mode = mode;
    s.lowerPercent = 20;
    s.media = media;
    s.mediaPercent = 45;
    return s;
}

bool Is(const Reaction& r, Reason reason, Mode mode, int percent) {
    return r.reason == reason && r.mode == mode && r.percent == percent;
}

}  // namespace

TEST(reaction_ad_uses_the_ad_choice) {
    CHECK(Is(ChooseReaction(Choices(Mode::Lower, MediaMode::Off), AdState::Ad, false, false), Reason::Ad, Mode::Lower, 20));
    CHECK(ChooseReaction(Choices(Mode::Mute, MediaMode::Off), AdState::Ad, false, false).mode == Mode::Mute);
    // Own music plays over a muted Spotify.
    CHECK(ChooseReaction(Choices(Mode::Music, MediaMode::Off), AdState::Ad, false, false).mode == Mode::Mute);
}

TEST(reaction_ad_wins_over_a_video) {
    for (bool declined : {false, true})
        CHECK(Is(ChooseReaction(Choices(Mode::Lower, MediaMode::Mute), AdState::Ad, true, declined), Reason::Ad, Mode::Lower, 20));
}

TEST(reaction_video_uses_its_own_choice_and_level) {
    CHECK(Is(ChooseReaction(Choices(Mode::Mute, MediaMode::Lower), AdState::Music, true, false), Reason::Media, Mode::Lower, 45));
    CHECK(Is(ChooseReaction(Choices(Mode::Lower, MediaMode::Mute), AdState::Music, true, false), Reason::Media, Mode::Mute, 45));
}

TEST(reaction_video_without_effect) {
    // Off and pausing never touch the volume.
    CHECK(ChooseReaction(Choices(Mode::Mute, MediaMode::Off), AdState::Music, true, false).reason == Reason::None);
    CHECK(ChooseReaction(Choices(Mode::Mute, MediaMode::Pause), AdState::Music, true, false).reason == Reason::None);
    CHECK(ChooseReaction(Choices(Mode::Mute, MediaMode::Lower), AdState::Music, false, false).reason == Reason::None);
    // The user turned Spotify back up during this video.
    CHECK(ChooseReaction(Choices(Mode::Mute, MediaMode::Lower), AdState::Music, true, true).reason == Reason::None);
}

TEST(reaction_none_while_switched_off) {
    Settings s = Choices(Mode::Mute, MediaMode::Mute);
    s.enabled = false;
    CHECK(ChooseReaction(s, AdState::Ad, true, false).reason == Reason::None);
    CHECK(ChooseReaction(s, AdState::Music, true, false).reason == Reason::None);
}
