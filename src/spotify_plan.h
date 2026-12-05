#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "ad_detector.h"
#include "settings.h"

// The Spotify account plan, read from the window title: a stopped or paused player shows "Spotify Premium" or
// "Spotify Free". A Premium account plays no ads, so ad detection rests while it is known; the video reaction
// still runs. The last known plan is kept in settings.ini (`spotify_plan`), so a restart during playback keeps it.

// The plan a window title proves, Unknown when the title says nothing about it. An "Advertisement" title means
// the account plays ads, so it reads as Free.
SpotifyPlan PlanFromTitle(std::wstring_view title);

// The title kind as ad detection should see it. With Premium nothing is an ad: an ad-like title (a dash, a
// song-like spot) reads as music and a plain title as idle (it shows only for a moment after pressing play).
TitleKind KindForPlan(TitleKind kind, SpotifyPlan plan);
// False with Premium: a plain title with sound may then never wait to become an ad.
bool PlainTitleMayBeAd(SpotifyPlan plan);

// While Premium is assumed, ads keep being watched for: a plan that ended without Spotify showing "Spotify Free"
// would else leave every ad audible. One piece of evidence is a title the media session reports as an ad track
// (no track number, no album, no skip controls). A title without letters or digits (a lone dash while Spotify
// switches accounts) never counts. After kPremiumAdEvidence different such titles within kPremiumAdWindowMs the plan
// reads as Free; a "Spotify Premium" title (Reset) starts the count again. Ads come in breaks of a few minutes, so
// two stray titles hours apart never add up.
constexpr int kPremiumAdEvidence = 2;
constexpr uint64_t kPremiumAdWindowMs = 30ull * 60 * 1000;

class PremiumAdWatch {
public:
    // Returns true once the evidence says the account plays ads.
    bool Observe(bool adEvidence, std::wstring_view title, uint64_t now);
    void Reset();
    int Count() const { return count_; }

private:
    int count_ = 0;
    std::wstring lastCounted_;
    uint64_t firstAt_ = 0;
};
