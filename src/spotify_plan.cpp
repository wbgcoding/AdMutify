#include "spotify_plan.h"

#include <windows.h>

#include "crash.h"
#include "settings.h"
#include "util.h"

SpotifyPlan PlanFromTitle(std::wstring_view title) {
    title = Trim(title);
    if (title == L"Spotify Premium") return SpotifyPlan::Premium;
    if (title == L"Spotify Free" || EqualsNoCase(title, L"Advertisement")) return SpotifyPlan::Free;
    return SpotifyPlan::Unknown;
}

TitleKind KindForPlan(TitleKind kind, SpotifyPlan plan) {
    return plan == SpotifyPlan::Premium && kind == TitleKind::Ad ? TitleKind::Music : kind;
}

bool PlainTitleMayBeAd(SpotifyPlan plan) { return plan != SpotifyPlan::Premium; }

bool PremiumAdWatch::Observe(bool adEvidence, std::wstring_view title, uint64_t now) {
    title = Trim(title);
    if (!adEvidence || title == lastCounted_) return count_ >= kPremiumAdEvidence;
    bool hasWord = false;
    for (wchar_t c : title) hasWord = hasWord || IsCharAlphaNumericW(c);
    if (!hasWord) return count_ >= kPremiumAdEvidence;
    // Evidence older than the window has expired: this title starts a new count.
    if (count_ > 0 && now - firstAt_ > kPremiumAdWindowMs) count_ = 0;
    if (count_ == 0) firstAt_ = now;
    lastCounted_.assign(title);
    ++count_;
    return count_ >= kPremiumAdEvidence;
}

void PremiumAdWatch::Reset() {
    count_ = 0;
    lastCounted_.clear();
    firstAt_ = 0;
}
