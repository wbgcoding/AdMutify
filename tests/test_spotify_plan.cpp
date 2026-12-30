#include <windows.h>

#include <string>

#include "ad_detector.h"
#include "settings.h"
#include "spotify_plan.h"
#include "test.h"

TEST_FILE_GROUP(Logic);

TEST(plan_from_title_table) {
    CHECK(PlanFromTitle(L"Spotify Premium") == SpotifyPlan::Premium);
    CHECK(PlanFromTitle(L"  Spotify Premium ") == SpotifyPlan::Premium);
    CHECK(PlanFromTitle(L"Spotify Free") == SpotifyPlan::Free);
    CHECK(PlanFromTitle(L"Advertisement") == SpotifyPlan::Free);
    CHECK(PlanFromTitle(L"ADVERTISEMENT") == SpotifyPlan::Free);
    CHECK(PlanFromTitle(L"Spotify") == SpotifyPlan::Unknown);
    CHECK(PlanFromTitle(L"") == SpotifyPlan::Unknown);
    CHECK(PlanFromTitle(L"Daft Punk - One More Time") == SpotifyPlan::Unknown);
    CHECK(PlanFromTitle(L"Spotify Premium - Song") == SpotifyPlan::Unknown);
    CHECK(PlanFromTitle(L"spotify premium") == SpotifyPlan::Unknown);
}

TEST(plan_premium_turns_ad_kinds_off) {
    CHECK(KindForPlan(TitleKind::Ad, SpotifyPlan::Premium) == TitleKind::Music);
    CHECK(KindForPlan(TitleKind::Music, SpotifyPlan::Premium) == TitleKind::Music);
    CHECK(KindForPlan(TitleKind::IdleOrAd, SpotifyPlan::Premium) == TitleKind::IdleOrAd);
    CHECK(KindForPlan(TitleKind::NoSpotify, SpotifyPlan::Premium) == TitleKind::NoSpotify);
    CHECK(!PlainTitleMayBeAd(SpotifyPlan::Premium));
    for (SpotifyPlan p : {SpotifyPlan::Free, SpotifyPlan::Unknown}) {
        CHECK(KindForPlan(TitleKind::Ad, p) == TitleKind::Ad);
        CHECK(KindForPlan(TitleKind::IdleOrAd, p) == TitleKind::IdleOrAd);
        CHECK(PlainTitleMayBeAd(p));
    }
}

// The app feeds the machine through KindForPlan and PlainTitleMayBeAd: with Premium neither an ad title nor a
// long audible plain title ("Spotify Premium" while playing) may enter Ad, with Free both do.
TEST(plan_premium_never_reaches_ad_state) {
    auto run = [](SpotifyPlan plan, TitleKind kind) {
        AdStateMachine m;
        const TitleKind k = KindForPlan(kind, plan);
        const bool audioActive = PlainTitleMayBeAd(plan) && k == TitleKind::IdleOrAd;
        AdState s = AdState::NoSpotify;
        for (uint64_t t = 0; t <= 10000; t += 250) s = m.Update(k, audioActive, t, true);
        return s;
    };
    CHECK(run(SpotifyPlan::Premium, TitleKind::Ad) == AdState::Music);
    CHECK(run(SpotifyPlan::Premium, TitleKind::IdleOrAd) == AdState::Idle);
    CHECK(run(SpotifyPlan::Free, TitleKind::Ad) == AdState::Ad);
    CHECK(run(SpotifyPlan::Free, TitleKind::IdleOrAd) == AdState::Ad);
    CHECK(run(SpotifyPlan::Unknown, TitleKind::Ad) == AdState::Ad);
}

TEST(premium_ad_watch_needs_two_different_ad_titles) {
    PremiumAdWatch w;
    CHECK(!w.Observe(true, L"Zalando", 1000));
    // The same title again, or one without evidence, adds nothing.
    CHECK(!w.Observe(true, L"Zalando", 1000));
    CHECK(!w.Observe(false, L"Lidl", 1500));
    CHECK(w.Count() == 1);
    CHECK(w.Observe(true, L"Lidl", 2000));
    CHECK(w.Count() == 2);
}

TEST(premium_ad_watch_ignores_titles_without_words) {
    PremiumAdWatch w;
    // A lone dash shows with an ad-like media entry while Spotify switches the account (real log 2026-12-05).
    CHECK(!w.Observe(true, L"\x2014", 1000));
    CHECK(!w.Observe(true, L"-", 1000));
    CHECK(!w.Observe(true, L"  ", 1000));
    CHECK(w.Count() == 0);
}

// Two ad titles must come within the window: one stray title long ago and one now prove nothing.
TEST(premium_ad_watch_evidence_expires) {
    PremiumAdWatch w;
    CHECK(!w.Observe(true, L"Zalando", 1000));
    CHECK(!w.Observe(true, L"Lidl", 1000 + kPremiumAdWindowMs + 1));
    CHECK(w.Count() == 1);
    CHECK(w.Observe(true, L"Rewe", 1000 + kPremiumAdWindowMs + 2));
    // The title counted before the window ended starts a new count too.
    PremiumAdWatch again;
    CHECK(!again.Observe(true, L"Zalando", 1000));
    CHECK(!again.Observe(true, L"Zalando", 1000 + kPremiumAdWindowMs + 1));
    CHECK(again.Observe(true, L"Lidl", 1000 + kPremiumAdWindowMs + 2));
    // Right at the edge of the window the second title still counts.
    PremiumAdWatch edge;
    CHECK(!edge.Observe(true, L"Zalando", 5000));
    CHECK(edge.Observe(true, L"Lidl", 5000 + kPremiumAdWindowMs));
}

TEST(premium_ad_watch_reset_starts_over) {
    PremiumAdWatch w;
    CHECK(!w.Observe(true, L"Zalando", 1000));
    w.Reset();
    CHECK(!w.Observe(true, L"Lidl", 2000));
    CHECK(w.Count() == 1);
    // After a reset the earlier title counts again.
    CHECK(w.Observe(true, L"Zalando", 3000));
}

TEST(plan_in_settings_round_trip_and_rejects) {
    Settings s;
    CHECK(s.plan == SpotifyPlan::Unknown);
    CHECK(FormatSettings(s).find("\r\nspotify_plan=unknown\r\n") != std::string::npos);
    Settings back;
    for (SpotifyPlan p : {SpotifyPlan::Unknown, SpotifyPlan::Free, SpotifyPlan::Premium}) {
        s.plan = p;
        CHECK(ParseSettings(FormatSettings(s), back));
        CHECK(back.plan == p);
    }
    CHECK(ParseSettings("version=2\r\nspotify_plan=premium\r\n", back));
    CHECK(back.plan == SpotifyPlan::Premium);
    CHECK(ParseSettings("version=2\r\nspotify_plan=gold\r\n", back));
    CHECK(back.plan == SpotifyPlan::Unknown);
    CHECK(ParseSettings("version=2\r\n", back));
    CHECK(back.plan == SpotifyPlan::Unknown);
}

// The plan is detected, not chosen: comparing or merging settings never touches it.
TEST(plan_is_no_settings_field) {
    Settings a;
    Settings b;
    b.plan = SpotifyPlan::Premium;
    CHECK(SettingsDiff(a, b) == 0);
    CHECK(ApplySettingsFields(a, b, kAllSettingsFields).plan == SpotifyPlan::Unknown);
}

TEST(plan_override_round_trip_and_rejects) {
    Settings s;
    CHECK(s.planOverride == SpotifyPlan::Unknown);
    CHECK(FormatSettings(s).find("\r\nspotify_plan_override=auto\r\n") != std::string::npos);
    Settings back;
    for (SpotifyPlan p : {SpotifyPlan::Unknown, SpotifyPlan::Free, SpotifyPlan::Premium}) {
        s.planOverride = p;
        CHECK(ParseSettings(FormatSettings(s), back));
        CHECK(back.planOverride == p);
    }
    CHECK(ParseSettings("version=2\r\nspotify_plan_override=free\r\n", back));
    CHECK(back.planOverride == SpotifyPlan::Free);
    CHECK(ParseSettings("version=2\r\nspotify_plan_override=unknown\r\n", back));
    CHECK(back.planOverride == SpotifyPlan::Unknown);
    CHECK(ParseSettings("version=2\r\nspotify_plan_override=gold\r\n", back));
    CHECK(back.planOverride == SpotifyPlan::Unknown);
}

// The override wins over the detected plan; auto uses the detected one.
TEST(plan_override_wins_over_detection) {
    Settings s;
    for (SpotifyPlan detected : {SpotifyPlan::Unknown, SpotifyPlan::Free, SpotifyPlan::Premium}) {
        s.plan = detected;
        s.planOverride = SpotifyPlan::Unknown;
        CHECK(EffectivePlan(s) == detected);
        s.planOverride = SpotifyPlan::Free;
        CHECK(EffectivePlan(s) == SpotifyPlan::Free);
        s.planOverride = SpotifyPlan::Premium;
        CHECK(EffectivePlan(s) == SpotifyPlan::Premium);
    }
}

// The override is chosen by the user: a change counts as a settings change and a reset sets it back to auto.
TEST(plan_override_is_a_settings_field) {
    Settings a;
    Settings b;
    b.planOverride = SpotifyPlan::Free;
    CHECK(SettingsDiff(a, b) != 0);
    CHECK(ApplySettingsFields(a, b, kAllSettingsFields).planOverride == SpotifyPlan::Free);
    CHECK(Settings{}.planOverride == SpotifyPlan::Unknown);
}
