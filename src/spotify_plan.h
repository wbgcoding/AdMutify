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

// File format: "version=1" and "plan=free|premium". Unknown text or a newer version gives Unknown.
std::string FormatPlanFile(SpotifyPlan plan);
SpotifyPlan ParsePlanFile(std::string_view text);

// Load and save at PlanPath(); a missing or unreadable file gives Unknown, a failed save is logged.
SpotifyPlan LoadSpotifyPlan();
bool SaveSpotifyPlan(SpotifyPlan plan);
std::wstring PlanPath();
