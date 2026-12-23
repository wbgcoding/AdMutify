#include <windows.h>

#include <string>

#include "ad_detector.h"
#include "media_session.h"
#include "test.h"

TEST_FILE_GROUP(Logic);

namespace {

MediaTrack Ad(const wchar_t* title, const wchar_t* artist) {
    MediaTrack t;
    t.valid = true;
    t.title = title;
    t.artist = artist;
    return t;
}

MediaTrack Song() {
    MediaTrack t;
    t.valid = true;
    t.title = L"sleep it off";
    t.artist = L"leon chang";
    t.album = L"okay";
    t.trackNumber = 1;
    t.nextEnabled = true;
    t.prevEnabled = true;
    return t;
}

}  // namespace

TEST(media_is_ad_track_samples) {
    CHECK(IsAdTrack(Ad(L"\x2014", L"")));
    CHECK(IsAdTrack(Ad(L"Weihnachts-Hits 2026", L"Topsify Germany")));
    CHECK(IsAdTrack(Ad(L"Hör Musik ohne Werbepausen.", L"Spotify")));
    CHECK(IsAdTrack(Ad(L"JETZT HÖREN", L"Best Christmas Playlists")));
    CHECK(!IsAdTrack(Song()));
    CHECK(!IsAdTrack(MediaTrack{}));
    // Each ad trait on its own is not enough.
    MediaTrack t = Ad(L"x", L"y");
    t.trackNumber = 1;
    CHECK(!IsAdTrack(t));
    t = Ad(L"x", L"y");
    t.album = L"a";
    CHECK(!IsAdTrack(t));
    t = Ad(L"x", L"y");
    t.nextEnabled = true;
    CHECK(!IsAdTrack(t));
    t = Ad(L"x", L"y");
    t.prevEnabled = true;
    CHECK(!IsAdTrack(t));
}

TEST(media_merge_spot_with_previous_enabled_mutes_at_once) {
    // Real spot: the window title is just "Spotify" (no verdict from the title alone, which waits two seconds) and
    // the session still offers previous from the episode before.
    MediaTrack spot = Ad(L"Spotify", L"Spotify");
    spot.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::IdleOrAd, AdState::Music, spot, L"Spotify", 20) == TitleKind::Ad);
    MediaTrack brand = Ad(L"De'Longhi", L"De'Longhi");
    brand.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, brand, L"De'Longhi", 200) == TitleKind::Ad);
    // A song-like title keeps the strict check: a local file without tags, last in the queue, stays music.
    MediaTrack local = Ad(L"demo", L"band");
    local.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Music, local, L"band - demo", 200) == TitleKind::Music);
    // A paused player keeps showing the last episode, which never matches the plain title.
    MediaTrack episode;
    episode.valid = true;
    episode.title = L"Das dunkle Mal";
    episode.album = L"4 - Harry Potter und der Feuerkelch";
    CHECK(MergeMediaTrack(TitleKind::IdleOrAd, AdState::Music, episode, L"Spotify Free", 20) == TitleKind::IdleOrAd);
}

TEST(media_track_matches_title) {
    const MediaTrack song = Song();
    CHECK(TrackMatchesTitle(song, L"leon chang - sleep it off"));
    CHECK(TrackMatchesTitle(song, L"  leon chang - sleep it off  "));
    CHECK(TrackMatchesTitle(song, L"sleep it off"));
    CHECK(!TrackMatchesTitle(song, L"leon chang - other song"));
    CHECK(!TrackMatchesTitle(song, L"Spotify Free"));
    CHECK(!TrackMatchesTitle(MediaTrack{}, L"sleep it off"));

    const MediaTrack dash = Ad(L"\x2014", L"");
    CHECK(TrackMatchesTitle(dash, L"\x2014"));
    CHECK(!TrackMatchesTitle(dash, L" - \x2014"));
    // A track without a title never matches, not even an empty window title.
    CHECK(!TrackMatchesTitle(Ad(L"", L""), L""));
}

TEST(media_merge_spot_with_trailing_space_mutes_at_once) {
    // Real spot: Spotify keeps the trailing space in the session title too. Read untrimmed, it never matched the
    // window title and the spot stayed audible for the whole settle time.
    MediaTrack spot = Ad(L"Good Food f\x00fcr deinen Alltag ", L"REWE.Dein Markt.");
    const std::wstring_view title = L"Good Food f\x00fcr deinen Alltag ";
    CHECK(TrackMatchesTitle(spot, title));
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, spot, title, 120) == TitleKind::Ad);
    spot.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, spot, title, 120) == TitleKind::Ad);
    CHECK(TrackMatchesTitle(Ad(L" demo ", L" band "), L"band - demo"));
    CHECK(!TrackMatchesTitle(Ad(L"  ", L"band"), L"band -"));
}

TEST(media_merge_dash_title_mutes_before_session_catches_up) {
    // Real spot: the window title turns into a bare dash while the session still shows the song before.
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, Song(), L"\x2014", 5) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Idle, Song(), L" \x2014 ", 5) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, Song(), L"-", 5) == TitleKind::Ad);
    // Any other plain title still waits for the session.
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, Song(), L"\x2014 Folge 3", 5) == TitleKind::Music);
}

TEST(media_merge_regression_song_like_ad) {
    MediaTrack t = Ad(L"Alle Oasis Hits!", L"Because Maybeeee");
    const std::wstring_view title = L"Because Maybeeee - Alle Oasis Hits!";
    CHECK(ClassifyTitle(title) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Music, t, title, 5000) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Idle, t, title, 0) == TitleKind::Ad);
}

TEST(media_merge_podcast_episode_is_content) {
    // Real podcast episode: its title has no " - ", so the title alone reads as an ad. The session shows the show as
    // album and live skip controls, which an ad never has.
    MediaTrack episode;
    episode.valid = true;
    episode.title = L"Die größten Geheimnisse der Antike \x2013 Was wissen wir bis heute nicht?";
    episode.album = L"Wissen zum Einschlafen";
    episode.nextEnabled = true;
    episode.prevEnabled = true;
    const std::wstring title = episode.title;
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, episode, title, 100) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Ad, episode, title, 600000) == TitleKind::Music);
    // While switching episodes Spotify turns the skip controls off for a moment; the show still makes it content.
    MediaTrack switching = episode;
    switching.nextEnabled = false;
    switching.prevEnabled = false;
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, switching, title, 100) == TitleKind::Music);
    // Until the session shows this very title the mute waits; a stale entry of the song before vouches for nothing,
    // and once the wait is over the title verdict decides.
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, Song(), title, 100) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Music, Song(), title, kMediaSettleMs) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Ad, Song(), title, 100) == TitleKind::Ad);
    // Real Spotify spot: no album, skip controls off; stays an ad however long it runs.
    const MediaTrack spot = Ad(L"Hör Musik ohne Werbepausen.", L"Spotify");
    CHECK(MergeMediaTrack(TitleKind::Ad, AdState::Ad, spot, L"Hör Musik ohne Werbepausen.", 100) == TitleKind::Ad);
    // A song-like ad keeps its mute even when it runs longer than a minute.
    const MediaTrack songLike = Ad(L"JETZT HÖREN", L"Best Christmas Playlists");
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, songLike, L"Best Christmas Playlists - JETZT HÖREN", 120000) ==
          TitleKind::Ad);
}

TEST(media_merge_song_stays_music) {
    const MediaTrack song = Song();
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Music, song, L"leon chang - sleep it off", 100) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, song, L"leon chang - sleep it off", 100) == TitleKind::Music);
}

// Regression (log 2026-11-07 08:41:27): inside an ad break Spotify showed the next song for about 50 ms, title and
// media session both, with skip controls still off; the mute was lifted and set again right after.
TEST(media_merge_song_flash_inside_ad_break_holds) {
    MediaTrack flash = Song();
    flash.title = L"Route 209";
    flash.artist = L"Helynt";
    flash.album = L"Super Lofi World 2";
    flash.trackNumber = 5;
    flash.nextEnabled = false;
    flash.prevEnabled = false;
    const wchar_t* title = L"Helynt - Route 209";
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, flash, title, 60) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, flash, title, kMediaSettleMs - 1) == TitleKind::Ad);
    // A song that really starts with skip controls off is released after the settle time.
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, flash, title, kMediaSettleMs) == TitleKind::Music);
    // Skip controls back on: the song has started, released at once.
    MediaTrack started = flash;
    started.nextEnabled = true;
    started.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, started, title, 60) == TitleKind::Music);
    // Last song of the queue: previous stays on, released at once.
    MediaTrack last = flash;
    last.prevEnabled = true;
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, last, title, 60) == TitleKind::Music);
    // Outside an ad nothing is held.
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Music, flash, title, 60) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Idle, flash, title, 60) == TitleKind::Music);
}

TEST(media_merge_hold_until_session_catches_up) {
    // An ad is muted; the title switches to a song-like one while the session still shows the old ad.
    const MediaTrack oldAd = Ad(L"JETZT HÖREN", L"Best Christmas Playlists");
    const std::wstring_view next = L"leon chang - sleep it off";
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, oldAd, next, 0) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, oldAd, next, kMediaSettleMs - 1) == TitleKind::Ad);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, oldAd, next, kMediaSettleMs) == TitleKind::Music);
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, oldAd, next, 10000) == TitleKind::Music);
    // The session confirms the real song: released at once.
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Ad, Song(), next, 100) == TitleKind::Music);
    // No hold outside a running ad.
    CHECK(MergeMediaTrack(TitleKind::Music, AdState::Music, oldAd, next, 0) == TitleKind::Music);
}

TEST(media_merge_invalid_track_changes_nothing) {
    const MediaTrack none;
    const TitleKind kinds[] = {TitleKind::NoSpotify, TitleKind::Music, TitleKind::Ad, TitleKind::IdleOrAd};
    const AdState states[] = {AdState::NoSpotify, AdState::Idle, AdState::Music, AdState::Ad};
    for (TitleKind k : kinds)
        for (AdState s : states) CHECK(MergeMediaTrack(k, s, none, L"a - b", 0) == k);
}

TEST(media_merge_brand_survey_counts_as_ad) {
    // Spotify's brand survey, as logged on a real PC: window title "Markenumfrage", session track like an ad.
    MediaTrack survey;
    survey.valid = true;
    survey.title = L"Markenumfrage";
    survey.artist = L"Markenumfrage";
    CHECK(IsAdTrack(survey));
    const TitleKind kind = ClassifyTitle(L"Markenumfrage");
    CHECK(MergeMediaTrack(kind, AdState::Music, survey, L"Markenumfrage", kMediaSettleMs) == TitleKind::Ad);
    CHECK(MergeMediaTrack(kind, AdState::Ad, survey, L"Markenumfrage", kMediaSettleMs) == TitleKind::Ad);
}

TEST_INTEGRATION(media_session_stop_without_start) {
    MediaSession s;
    CHECK(!s.Snapshot().valid);
    s.Stop();
    CHECK(!s.Snapshot().valid);
}

TEST_INTEGRATION(media_session_start_stop_is_clean) {
    // Whatever the system reports (Spotify running or not), the thread must start and stop cleanly.
    HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    CHECK(w != nullptr);
    MediaSession s;
    s.Start(w, WM_APP + 6);
    // Give the thread time to reach Spotify's session; a first snapshot ends the wait early.
    const ULONGLONG until = GetTickCount64() + 200;
    MSG msg;
    while (GetTickCount64() < until && !PeekMessageW(&msg, w, WM_APP + 6, WM_APP + 6, PM_REMOVE))
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_POSTMESSAGE);
    s.Stop();
    CHECK(!s.Snapshot().valid);
    s.Start(w, WM_APP + 6);
    s.Stop();
    if (w) DestroyWindow(w);
}

TEST(media_pause_rules_out_an_ad) {
    MediaTrack t;
    t.paused = true;
    // Without a session nothing is known.
    CHECK(!PauseRulesOutAd(t, AdState::Music));
    t.valid = true;
    CHECK(PauseRulesOutAd(t, AdState::Music));
    CHECK(PauseRulesOutAd(t, AdState::Idle));
    // A running ad is never ended by the status alone.
    CHECK(!PauseRulesOutAd(t, AdState::Ad));
    MediaTrack playing = t;
    playing.paused = false;
    CHECK(!PauseRulesOutAd(playing, AdState::Music));
    // A change of the status alone must reach the app.
    CHECK(!(playing == t));
}
