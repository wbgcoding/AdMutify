#pragma once

#include <string>
#include <string_view>

#include "ad_detector.h"

// The Spotify account plan, read from the window title: a stopped or paused player shows "Spotify Premium" or
// "Spotify Free". A Premium account plays no ads, so ad detection rests while it is known; the video reaction
// still runs. The last known plan is kept in a small file, so a restart during playback keeps it.
enum class SpotifyPlan { Unknown, Free, Premium };

// The plan a window title proves, Unknown when the title says nothing about it. An "Advertisement" title means
// the account plays ads, so it reads as Free.
SpotifyPlan PlanFromTitle(std::wstring_view title);
const char* PlanName(SpotifyPlan plan);

// The title kind as ad detection should see it. With Premium nothing is an ad: an ad-like title (a dash, a
// song-like spot) reads as music and a plain title as idle (it shows only for a moment after pressing play).
TitleKind KindForPlan(TitleKind kind, SpotifyPlan plan);
// False with Premium: a plain title with sound may then never wait to become an ad.
bool PlainTitleMayBeAd(SpotifyPlan plan);

// While Premium is assumed, ads keep being watched for: a plan that ended without Spotify showing "Spotify Free"
// would else leave every ad audible. One piece of evidence is a title the media session reports as an ad track
// (no track number, no album, no skip controls). A title without letters or digits (a lone dash while Spotify
// switches accounts) never counts. After kPremiumAdEvidence different such titles the plan reads as Free; a "Spotify
// Premium" title (Reset) starts the count again.
constexpr int kPremiumAdEvidence = 2;

class PremiumAdWatch {
public:
    // Returns true once the evidence says the account plays ads.
    bool Observe(bool adEvidence, std::wstring_view title);
    void Reset();
    int Count() const { return count_; }

private:
    int count_ = 0;
    std::wstring lastCounted_;
};

// File format: "version=1" and "plan=free|premium". Unknown text or a newer version gives Unknown.
std::string FormatPlanFile(SpotifyPlan plan);
SpotifyPlan ParsePlanFile(std::string_view text);

// Load and save at PlanPath(); a missing or unreadable file gives Unknown, a failed save is logged.
SpotifyPlan LoadSpotifyPlan();
bool SaveSpotifyPlan(SpotifyPlan plan);
std::wstring PlanPath();
