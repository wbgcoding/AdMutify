#include "spotify_plan.h"

#include <windows.h>

#include "crash.h"
#include "settings.h"
#include "util.h"

namespace {

constexpr int kPlanFileVersion = 1;

std::wstring_view TrimTitle(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.remove_suffix(1);
    return s;
}

}  // namespace

SpotifyPlan PlanFromTitle(std::wstring_view title) {
    title = TrimTitle(title);
    if (title == L"Spotify Premium") return SpotifyPlan::Premium;
    if (title == L"Spotify Free" || EqualsNoCase(title, L"Advertisement")) return SpotifyPlan::Free;
    return SpotifyPlan::Unknown;
}

const char* PlanName(SpotifyPlan plan) {
    switch (plan) {
        case SpotifyPlan::Free: return "free";
        case SpotifyPlan::Premium: return "premium";
        case SpotifyPlan::Unknown: break;
    }
    return "unknown";
}

TitleKind KindForPlan(TitleKind kind, SpotifyPlan plan) {
    return plan == SpotifyPlan::Premium && kind == TitleKind::Ad ? TitleKind::Music : kind;
}

bool PlainTitleMayBeAd(SpotifyPlan plan) { return plan != SpotifyPlan::Premium; }

bool PremiumAdWatch::Observe(bool adEvidence, std::wstring_view title) {
    title = TrimTitle(title);
    if (!adEvidence || title == lastCounted_) return count_ >= kPremiumAdEvidence;
    bool hasWord = false;
    for (wchar_t c : title) hasWord = hasWord || IsCharAlphaNumericW(c);
    if (!hasWord) return count_ >= kPremiumAdEvidence;
    lastCounted_.assign(title);
    ++count_;
    return count_ >= kPremiumAdEvidence;
}

void PremiumAdWatch::Reset() {
    count_ = 0;
    lastCounted_.clear();
}

std::string FormatPlanFile(SpotifyPlan plan) {
    return "version=" + std::to_string(kPlanFileVersion) + "\nplan=" + PlanName(plan) + "\n";
}

SpotifyPlan ParsePlanFile(std::string_view text) {
    SpotifyPlan plan = SpotifyPlan::Unknown;
    bool versionOk = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = Trim(text.substr(pos, end - pos));
        pos = end + 1;
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::string_view key = Trim(line.substr(0, eq));
        std::string_view val = Trim(line.substr(eq + 1));
        if (key == "version") versionOk = val == "1";
        else if (key == "plan") plan = val == "premium" ? SpotifyPlan::Premium : val == "free" ? SpotifyPlan::Free : SpotifyPlan::Unknown;
    }
    return versionOk ? plan : SpotifyPlan::Unknown;
}

std::wstring PlanPath() { return DataDir() + L"\\plan.ini"; }

SpotifyPlan LoadSpotifyPlan() {
    std::string text;
    if (!ReadFileUtf8(PlanPath(), text)) return SpotifyPlan::Unknown;
    return ParsePlanFile(text);
}

bool SaveSpotifyPlan(SpotifyPlan plan) {
    unsigned long err = 0;
    if (!EnsureDirectory(DataDir()) || !WriteFileAtomic(PlanPath(), FormatPlanFile(plan), &err)) {
        Log("plan_save_failed err=%lu", err ? err : GetLastError());
        return false;
    }
    return true;
}
