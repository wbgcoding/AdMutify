#include "spotify_watch.h"
#include "test.h"
#include "util.h"

TEST_FILE_GROUP(Logic);

TEST(spotify_process_name_match) {
    CHECK(IsSpotifyProcessName(L"C:\\x\\SPOTIFY.EXE"));
    CHECK(IsSpotifyProcessName(L"Spotify.exe"));
    CHECK(IsSpotifyProcessName(L"C:/Users/x/AppData/Roaming/Spotify/Spotify.exe"));
    CHECK(!IsSpotifyProcessName(L"Spotify Helper.exe"));
    CHECK(!IsSpotifyProcessName(L"C:\\Spotify\\notspotify.exe"));
    CHECK(!IsSpotifyProcessName(L""));
}

TEST(spotify_target_name_override) {
    SetTargetProcessName(L"Other.exe");
    CHECK(IsSpotifyProcessName(L"C:\\a\\other.exe"));
    CHECK(!IsSpotifyProcessName(L"C:\\a\\Spotify.exe"));
    SetTargetProcessName(L"Spotify.exe");
    CHECK(IsSpotifyProcessName(L"C:\\a\\Spotify.exe"));
}

TEST(spotify_own_process_is_not_target) {
    CHECK(!IsTargetProcess(GetCurrentProcessId()));
    CHECK(!IsTargetProcess(0));
}

// Windows gives the handle of a killed process's window to a new one without a destroy event in between, so a full rescan
// must ask a window again that it once ruled out.
TEST_INTEGRATION(spotify_watch_full_rescan_asks_ruled_out_windows_again) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Chrome_WidgetWin_AdMutifyTest";
    CHECK(RegisterClassW(&wc) != 0);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Artist - Song", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr,
                                wc.hInstance, nullptr);
    CHECK(hwnd != nullptr);

    SetTargetProcessName(L"admutify-no-such-process.exe");
    std::wstring seen;
    SpotifyWatch watch;
    CHECK(watch.Start([&](const std::wstring& title) { seen = title; }));
    CHECK(watch.MainWindow() == nullptr);

    const std::wstring own = ExePath();
    const std::wstring name(FileNamePart(own));
    SetTargetProcessName(name.c_str());
    watch.RescanIfUnknown();
    CHECK(watch.MainWindow() == hwnd);
    CHECK(watch.Title() == L"Artist - Song");
    CHECK(seen == L"Artist - Song");

    // A window that is gone is dropped and the title goes empty.
    DestroyWindow(hwnd);
    watch.RescanIfStale();
    CHECK(watch.MainWindow() == nullptr);
    CHECK(seen.empty());

    watch.Stop();
    SetTargetProcessName(L"Spotify.exe");
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}
