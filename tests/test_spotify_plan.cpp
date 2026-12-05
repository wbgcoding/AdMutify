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

TEST(plan_file_round_trip_and_rejects) {
    CHECK(FormatPlanFile(SpotifyPlan::Premium) == "version=1\nplan=premium\n");
    CHECK(ParsePlanFile(FormatPlanFile(SpotifyPlan::Premium)) == SpotifyPlan::Premium);
    CHECK(ParsePlanFile(FormatPlanFile(SpotifyPlan::Free)) == SpotifyPlan::Free);
    CHECK(ParsePlanFile("version=1\r\nplan=premium\r\n") == SpotifyPlan::Premium);
    CHECK(ParsePlanFile("plan=premium\n") == SpotifyPlan::Unknown);
    CHECK(ParsePlanFile("version=2\nplan=premium\n") == SpotifyPlan::Unknown);
    CHECK(ParsePlanFile("version=1\nplan=gold\n") == SpotifyPlan::Unknown);
    CHECK(ParsePlanFile("") == SpotifyPlan::Unknown);
}

TEST(plan_file_save_and_load) {
    DeleteFileW(PlanPath().c_str());
    CHECK(LoadSpotifyPlan() == SpotifyPlan::Unknown);
    CHECK(SaveSpotifyPlan(SpotifyPlan::Premium));
    CHECK(LoadSpotifyPlan() == SpotifyPlan::Premium);
    CHECK(SaveSpotifyPlan(SpotifyPlan::Free));
    CHECK(LoadSpotifyPlan() == SpotifyPlan::Free);
    DeleteFileW(PlanPath().c_str());
}
