#include "review.h"

#include <wincodec.h>
#include <commctrl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app.h"
#include "autostart.h"
#include "crash.h"
#include "settings.h"
#include "settings_ui.h"
#include "settings_window.h"
#include "strings.h"
#include "theme.h"
#include "tray.h"
#include "util.h"

using Microsoft::WRL::ComPtr;

namespace {

const wchar_t* const kSurfaces[] = {L"menu", L"menu-ad", L"menu-off", L"menu-lang", L"settings", L"settings-lower", L"settings-media", L"settings-music", L"settings-reset"};

void Print(const std::string& text) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!out || out == INVALID_HANDLE_VALUE)
            out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    if (!out || out == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

bool SavePng(HBITMAP bmp, const std::wstring& path) {
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IWICBitmap> source;
    if (FAILED(factory->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &source))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
        return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props)) || FAILED(frame->Initialize(props.Get()))) return false;
    UINT w = 0, h = 0;
    source->GetSize(&w, &h);
    frame->SetSize(w, h);
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    frame->SetPixelFormat(&format);
    if (FAILED(frame->WriteSource(source.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;
    return true;
}

// Captures one window by asking it to render itself.
bool CaptureWindow(HWND hwnd, const std::wstring& path) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    HDC windowDc = GetWindowDC(hwnd);
    if (!windowDc) {
        Log("capture: GetWindowDC failed (%lu)", GetLastError());
        return false;
    }
    HDC mem = CreateCompatibleDC(windowDc);
    HBITMAP bmp = mem ? CreateCompatibleBitmap(windowDc, w, h) : nullptr;
    bool ok = false;
    if (!mem || !bmp) {
        Log("capture: no bitmap for %dx%d (%lu)", w, h, GetLastError());
    } else {
        HGDIOBJ old = SelectObject(mem, bmp);
        ok = PrintWindow(hwnd, mem, 0x2 /* PW_RENDERFULLCONTENT */) != FALSE;
        SelectObject(mem, old);
        if (!ok) Log("capture: PrintWindow failed (%lu)", GetLastError());
        else if (!(ok = SavePng(bmp, path))) Log("capture: PNG encode failed");
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    ReleaseDC(hwnd, windowDc);
    return ok;
}

void PumpFor(DWORD ms) {
    ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT);
    }
}

// The first popup menu window of this process; another program's open menu must not be photographed.
HWND FindOwnMenuWindow() {
    HWND found = nullptr;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            wchar_t cls[16] = L"";
            GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
            if (wcscmp(cls, L"#32768") != 0) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != GetCurrentProcessId()) return TRUE;
            *reinterpret_cast<HWND*>(lp) = hwnd;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

struct MenuShot {
    std::wstring path;
    int tries = 0;
    bool saved = false;
};
MenuShot g_menuShot;
UINT g_menuHoldMs = 600;

LRESULT CALLBACK MenuOwnerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MEASUREITEM && TrayMenuMeasure(reinterpret_cast<MEASUREITEMSTRUCT*>(lParam))) return TRUE;
    if (msg == WM_DRAWITEM && TrayMenuDraw(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam))) return TRUE;
    if (msg == WM_TIMER && wParam == 1) {
        HWND menu = FindOwnMenuWindow();
        if (menu) {
            g_menuShot.saved = CaptureWindow(menu, g_menuShot.path);
            KillTimer(hwnd, 1);
            EndMenu();
        } else if (++g_menuShot.tries >= 8) {
            KillTimer(hwnd, 1);
            EndMenu();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool ShootMenu(const std::wstring& id, const std::wstring& path) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &MenuOwnerProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"AdMutify.Review";
        RegisterClassExW(&wc);
        registered = true;
    }
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"AdMutify.Review", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
    if (!owner) return false;
    ShowWindow(owner, SW_SHOWNOACTIVATE);

    bool enabled = id != L"menu-off";
    const wchar_t* status = id == L"menu-ad" ? Str(StrId::StatusMuted)
                            : id == L"menu-off" ? Str(StrId::StatusDisabled)
                                                : Str(StrId::StatusActive);
    const wchar_t* languages[kLanguageCount];
    languages[0] = Str(StrId::LangSystem);
    for (int i = 1; i < kLanguageCount; ++i) languages[i] = LanguageNativeName(kLanguageMenuOrder[i]);
    HMENU menu = id == L"menu-lang" ? BuildChoiceMenu(languages, kLanguageCount, 1, 0, 0)
                                    : BuildTrayMenu(enabled, status);
    g_menuShot = MenuShot{path, 0, false};
    SetTimer(owner, 1, g_menuHoldMs, nullptr);
    SetForegroundWindow(owner);
    TrackTrayMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_NONOTIFY, 300, 300, owner);
    DestroyTrayMenu(menu);
    DestroyWindow(owner);
    return g_menuShot.saved;
}

bool ShootSettings(const std::wstring& path, bool armReset) {
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return false;
    if (armReset) {
        SettingsWindowArmReset();
        // The colour and the text of the button change softly.
        PumpFor(400);
    }
    bool ok = CaptureWindow(hwnd, path);
    DestroyWindow(hwnd);
    PumpFor(100);
    return ok;
}

bool Shoot(const std::wstring& id, Language language, bool dark, const std::wstring& outDir) {
    SetThemeOverride(dark ? 2 : 1);
    Settings s;
    s.language = language;
    s.mode = id == L"settings-lower" ? Mode::Lower : Mode::Mute;
    s.media = id == L"settings-media" ? MediaMode::Lower : MediaMode::Off;
    s.mediaPercent = id == L"settings-media" ? 45 : 20;
    if (id == L"settings-music") {
        s.mode = Mode::Music;
        s.adMusic = AdMusic::Shuffle;
        s.adMusicPath = L"D:\\Music\\Break music";
        s.adMusicVolume = 60;
    }
    AppUseInMemorySettings(s);
    SetLanguage(s.language);

    std::wstring name = id + L"_" + Utf8ToWide(LanguageCode(language)) + L"_" + (dark ? L"dark" : L"light") + L".png";
    std::wstring path = outDir + L"\\" + name;
    if (id.rfind(L"menu", 0) == 0) {
        ApplyMenuAppMode(dark ? 2 : 3);
        return ShootMenu(id, path);
    }
    return ShootSettings(path, id == L"settings-reset");
}

struct LayoutSnap {
    RECT window{};
    std::vector<RECT> children;
};

BOOL CALLBACK CollectChild(HWND child, LPARAM param) {
    auto* snap = reinterpret_cast<std::pair<HWND, LayoutSnap*>*>(param);
    if (GetParent(child) != snap->first) return TRUE;
    RECT r;
    GetWindowRect(child, &r);
    MapWindowPoints(nullptr, snap->first, reinterpret_cast<POINT*>(&r), 2);
    if (!IsWindowVisible(child)) r = RECT{-1, -1, -1, -1};
    snap->second->children.push_back(r);
    return TRUE;
}

LayoutSnap TakeSnap(HWND hwnd) {
    LayoutSnap snap;
    GetWindowRect(hwnd, &snap.window);
    std::pair<HWND, LayoutSnap*> param{hwnd, &snap};
    EnumChildWindows(hwnd, &CollectChild, reinterpret_cast<LPARAM>(&param));
    return snap;
}

std::string RectText(const RECT& r) {
    char buf[96];
    snprintf(buf, sizeof(buf), "(%ld,%ld %ldx%ld)", r.left, r.top, r.right - r.left, r.bottom - r.top);
    return buf;
}

// Simulates dragging the settings window onto a monitor with other scaling (100 % or 150 %) and back. The window must
// take the position Windows suggests (no jump back, which would flip the DPI again) and lay out exactly as before.
int RunDpiTest(const std::wstring& outDir) {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    int failures = 0;
    const LayoutSnap before = TakeSnap(hwnd);
    CaptureWindow(hwnd, outDir + L"\\dpi_start.png");

    const UINT d0 = GetDpiForWindow(hwnd);
    const UINT d1 = d0 == 96 ? 144 : 96;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    const LONG w0 = before.window.right - before.window.left;
    const LONG h0 = before.window.bottom - before.window.top;
    // Half of the window already sits on the next monitor to the right, as at the moment Windows switches the DPI.
    RECT up{mi.rcWork.right - w0 / 2, mi.rcWork.top + 20, 0, 0};
    up.right = up.left + MulDiv(w0, d1, d0);
    up.bottom = up.top + MulDiv(h0, d1, d0);
    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(d1, d1), reinterpret_cast<LPARAM>(&up));
    PumpFor(300);
    const LayoutSnap scaled = TakeSnap(hwnd);
    CaptureWindow(hwnd, outDir + L"\\dpi_other.png");
    if (scaled.window.left != up.left || scaled.window.top != up.top) {
        Print("moved after dpi change: suggested " + RectText(up) + " got " + RectText(scaled.window) + "\n");
        ++failures;
    }

    RECT down{scaled.window.left, scaled.window.top, 0, 0};
    down.right = down.left + MulDiv(scaled.window.right - scaled.window.left, d0, d1);
    down.bottom = down.top + MulDiv(scaled.window.bottom - scaled.window.top, d0, d1);
    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(d0, d0), reinterpret_cast<LPARAM>(&down));
    PumpFor(300);
    const LayoutSnap after = TakeSnap(hwnd);
    CaptureWindow(hwnd, outDir + L"\\dpi_back.png");
    if (after.window.left != down.left || after.window.top != down.top) {
        Print("moved after change back: suggested" + RectText(down) + " got " + RectText(after.window) + "\n");
        ++failures;
    }
    if (after.window.right - after.window.left != w0 || after.window.bottom - after.window.top != h0) {
        Print("size after round trip " + RectText(after.window) + " was " + RectText(before.window) + "\n");
        ++failures;
    }
    for (size_t i = 0; i < before.children.size() && i < after.children.size(); ++i) {
        if (!EqualRect(&before.children[i], &after.children[i])) {
            Print("child " + std::to_string(i) + " " + RectText(before.children[i]) + " -> " + RectText(after.children[i]) + "\n");
            ++failures;
        }
    }
    if (before.children.size() != after.children.size()) ++failures;
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "dpi test failed\n" : "dpi test ok\n");
    return failures ? 1 : 0;
}

// The language box gets the arrow keys, a typed letter and the mouse wheel. None of them may change the choice on
// its own (every change is applied at once); the down arrow opens the menu instead, which a timer closes again.
bool g_menuSeen = false;

void CALLBACK CloseMenuSoon(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    g_menuSeen = FindWindowW(L"#32768", nullptr) != nullptr;
    EndMenu();
}

int RunComboKeysTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    HWND combo = GetDlgItem(hwnd, IDC_LANGUAGE);
    SetFocus(combo);
    const LRESULT start = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    int failures = 0;
    auto expectSame = [&](const char* what) {
        PumpFor(200);
        const LRESULT now = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        if (now != start) {
            Print(std::string(what) + " changed the choice from " + std::to_string(start) + " to " + std::to_string(now) + "\n");
            ++failures;
            SendMessageW(combo, CB_SETCURSEL, start, 0);
        }
    };
    SendMessageW(combo, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
    expectSame("wheel");
    SendMessageW(combo, WM_CHAR, L'p', 0);
    expectSame("letter");
    const std::pair<WPARAM, const char*> keys[] = {
        {VK_DOWN, "down arrow"}, {VK_LEFT, "left arrow"}, {VK_RIGHT, "right arrow"}, {VK_END, "end key"}};
    for (const auto& [key, name] : keys) {
        g_menuSeen = false;
        const UINT_PTR timer = SetTimer(nullptr, 0, 400, &CloseMenuSoon);
        SendMessageW(combo, WM_KEYDOWN, key, 0);
        expectSame(name);
        PumpFor(300);
        KillTimer(nullptr, timer);
        if (!g_menuSeen) {
            Print(std::string(name) + " did not open the menu\n");
            ++failures;
        }
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "combo keys test failed\n" : "combo keys test ok\n");
    return failures ? 1 : 0;
}

bool g_dialogSeen = false;

// A file or folder picker runs its own modal loop; this timer fires inside it, notes it and closes it.
void CALLBACK CloseDialogSoon(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    EnumThreadWindows(
        GetCurrentThreadId(),
        [](HWND h, LPARAM) -> BOOL {
            wchar_t cls[32]{};
            GetClassNameW(h, cls, static_cast<int>(std::size(cls)));
            if (IsWindowVisible(h) && std::wstring_view(cls) == L"#32770") {
                g_dialogSeen = true;
                PostMessageW(h, WM_CLOSE, 0, 0);
            }
            return TRUE;
        },
        0);
}

// Choosing "own music" without a file or folder only switches the mode; no picker opens on its own.
int RunMusicRadioTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    s.mode = Mode::Mute;
    s.adMusic = AdMusic::Shuffle;
    s.adMusicPath.clear();
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    int failures = 0;
    g_dialogSeen = false;
    SetTimer(nullptr, 0, 800, &CloseDialogSoon);
    PostMessageW(GetDlgItem(hwnd, IDC_MODE_MUSIC), BM_CLICK, 0, 0);
    PumpFor(1500);
    if (g_dialogSeen) {
        Print("a picker opened on its own\n");
        ++failures;
    }
    if (CurrentSettings().mode != Mode::Music) {
        Print("the mode did not switch to music\n");
        ++failures;
    }
    if (!IsWindowVisible(GetDlgItem(hwnd, IDC_MUSIC_PATH))) {
        Print("the music rows did not show\n");
        ++failures;
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "music radio test failed\n" : "music radio test ok\n");
    return failures ? 1 : 0;
}

// "Show settings" under Premium focuses the ad choices: it must keep the chosen mode (focusing an unchecked auto
// radio button clicks it) and leave the focus on a visible control.
int RunPremiumShowTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    s.mode = Mode::Lower;
    AppSetPremiumForReview(true);
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    int failures = 0;
    if (IsWindowVisible(GetDlgItem(hwnd, IDC_MODE_LOWER))) {
        Print("the ad choices show before Show settings\n");
        ++failures;
    }
    SetForegroundWindow(hwnd);
    PostMessageW(GetDlgItem(hwnd, IDC_PREMIUM_SHOW), BM_CLICK, 0, 0);
    PumpFor(800);
    if (CurrentSettings().mode != Mode::Lower) {
        Print("Show settings changed the mode\n");
        ++failures;
    }
    if (SendMessageW(GetDlgItem(hwnd, IDC_MODE_LOWER), BM_GETCHECK, 0, 0) != BST_CHECKED) {
        Print("the lower radio is not checked\n");
        ++failures;
    }
    if (GetFocus() != GetDlgItem(hwnd, IDC_MODE_LOWER)) {
        Print("the focus is not on the chosen mode\n");
        ++failures;
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "premium show test failed\n" : "premium show test ok\n");
    return failures ? 1 : 0;
}

// "Without tray icon" depends on "Start with Windows": it is greyed while that is off and keeps its value.
int RunStartupRowTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    s.hideTray = true;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    SetAutostart(false);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    HWND autostart = GetDlgItem(hwnd, IDC_AUTOSTART);
    HWND hideTray = GetDlgItem(hwnd, IDC_HIDETRAY);
    int failures = 0;
    auto expect = [&](bool enabled, const char* when) {
        if ((IsWindowEnabled(hideTray) != FALSE) != enabled) {
            Print(std::string("wrong enabled state ") + when + "\n");
            ++failures;
        }
        if (SendMessageW(hideTray, BM_GETCHECK, 0, 0) != BST_CHECKED || !CurrentSettings().hideTray) {
            Print(std::string("the value changed ") + when + "\n");
            ++failures;
        }
    };
    expect(false, "with autostart off");
    SendMessageW(autostart, BM_CLICK, 0, 0);
    PumpFor(200);
    expect(true, "after switching autostart on");
    // Switched off from outside while the window is in the background.
    SetAutostart(false);
    SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
    expect(false, "after an outside change");
    RECT a{}, b{};
    GetWindowRect(autostart, &a);
    GetWindowRect(hideTray, &b);
    if (b.left <= a.left) {
        Print("the dependent option is not indented\n");
        ++failures;
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "startup row test failed\n" : "startup row test ok\n");
    return failures ? 1 : 0;
}

// Focus comes back to the control that had it, a quick double click on the switch counts twice, and a language change
// while minimized is laid out on restore.
int RunWindowStateTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        if (ok) return;
        Print(std::string("failed: ") + what + "\n");
        ++failures;
    };
    HWND toggle = GetDlgItem(hwnd, IDC_ENABLED);
    SetFocus(toggle);
    SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
    SetFocus(hwnd);
    expect(GetFocus() == toggle, "focus returns to the switch");

    const bool enabled = CurrentSettings().enabled;
    const LPARAM at = MAKELPARAM(10, 10);
    SendMessageW(toggle, WM_LBUTTONDOWN, MK_LBUTTON, at);
    SendMessageW(toggle, WM_LBUTTONUP, 0, at);
    expect(CurrentSettings().enabled != enabled, "first click switches");
    SendMessageW(toggle, WM_LBUTTONDBLCLK, MK_LBUTTON, at);
    SendMessageW(toggle, WM_LBUTTONUP, 0, at);
    expect(CurrentSettings().enabled == enabled, "second quick click switches back");

    ShowWindow(hwnd, SW_MINIMIZE);
    PumpFor(300);
    s.language = Language::Polish;
    s.mode = Mode::Music;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    SettingsWindowReload();
    ShowWindow(hwnd, SW_RESTORE);
    PumpFor(500);
    RECT client{}, close{};
    GetClientRect(hwnd, &client);
    GetWindowRect(GetDlgItem(hwnd, IDC_CLOSE), &close);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&close), 2);
    expect(IsWindowVisible(GetDlgItem(hwnd, IDC_MUSIC_PATH)) != FALSE, "music rows show after restore");
    expect(close.bottom <= client.bottom && close.right <= client.right && close.bottom + close.bottom - close.top > client.bottom,
           "window size fits the content after restore");
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "window state test failed\n" : "window state test ok\n");
    return failures ? 1 : 0;
}

// Saves the window after switching the ad choice around (repaint_<mode>.png) and freshly opened with the same choice
// (fresh_<mode>.png): both must show the same, or the rearranging left something unpainted.
int RunRepaintTest(const std::wstring& outDir) {
    SetThemeOverride(1);
    struct Case {
        int id;
        Mode mode;
        const wchar_t* name;
    };
    const Case cases[] = {{IDC_MODE_MUSIC, Mode::Music, L"music"}, {IDC_MODE_LOWER, Mode::Lower, L"lower"}, {IDC_MODE_MUTE, Mode::Mute, L"mute"}};
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    int failures = 0;
    for (const Case& c : cases) {
        SendMessageW(GetDlgItem(hwnd, c.id), BM_CLICK, 0, 0);
        PumpFor(500);
        if (!CaptureWindow(hwnd, outDir + L"\\repaint_" + c.name + L".png")) ++failures;
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    for (const Case& c : cases) {
        s.mode = c.mode;
        AppUseInMemorySettings(s);
        OpenSettingsWindow();
        PumpFor(600);
        hwnd = SettingsWindowHandle();
        if (!hwnd) return 2;
        if (!CaptureWindow(hwnd, outDir + L"\\fresh_" + c.name + L".png")) ++failures;
        DestroyWindow(hwnd);
        PumpFor(100);
    }
    Print(failures ? "repaint test failed\n" : "repaint test saved, compare the pairs\n");
    return failures ? 1 : 0;
}

// What happened to one control of the settings window since the last reset.
struct RowWatch {
    RECT last{};
    int moves = 0;
    int paints = 0;
};
std::map<HWND, RowWatch> g_rowWatch;

RECT RectInParent(HWND h) {
    RECT rc{};
    GetWindowRect(h, &rc);
    MapWindowPoints(nullptr, GetParent(h), reinterpret_cast<POINT*>(&rc), 2);
    return rc;
}

LRESULT CALLBACK RowWatchProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (msg == WM_WINDOWPOSCHANGED) {
        RowWatch& watch = g_rowWatch[h];
        const RECT now = RectInParent(h);
        if (!EqualRect(&now, &watch.last) && IsWindowVisible(h)) ++watch.moves;
        watch.last = now;
    }
    if (msg == WM_PAINT) ++g_rowWatch[h].paints;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, RowWatchProc, 77);
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Switching the ad choice moves each control at most once, straight to its place. Between "mute" and "lower" the window
// keeps its height, so nothing below the level row moves or repaints.
int RunRowMoveTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    s.media = MediaMode::Pause;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    for (HWND c = GetWindow(hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        g_rowWatch[c].last = RectInParent(c);
        SetWindowSubclass(c, RowWatchProc, 77, 0);
    }
    int failures = 0;
    const int steps[] = {IDC_MODE_LOWER, IDC_MODE_MUTE, IDC_MODE_LOWER, IDC_MODE_MUSIC, IDC_MODE_LOWER, IDC_MODE_MUSIC, IDC_MODE_MUTE};
    int from = IDC_MODE_MUTE;
    for (int id : steps) {
        for (auto& [h, watch] : g_rowWatch) watch.moves = watch.paints = 0;
        SendMessageW(GetDlgItem(hwnd, id), BM_CLICK, 0, 0);
        PumpFor(300);
        const bool sameHeight = from != IDC_MODE_MUSIC && id != IDC_MODE_MUSIC;
        for (auto& [h, watch] : g_rowWatch) {
            const int ctl = GetDlgCtrlID(h);
            const bool below = ctl == IDC_MEDIA_LABEL || ctl == IDC_MEDIA || ctl == IDC_LANGUAGE_LABEL || ctl == IDC_LANGUAGE ||
                               ctl == IDC_AUTOSTART || ctl == IDC_HIDETRAY || ctl == IDC_VERSION || ctl == IDC_RESET || ctl == IDC_CLOSE;
            const bool still = sameHeight && below;
            if (watch.moves <= (still ? 0 : 1) && !(still && watch.paints)) continue;
            Print("failed: " + std::to_string(from) + " to " + std::to_string(id) + ", control " + std::to_string(ctl) + ": " +
                  std::to_string(watch.moves) + " moves, " + std::to_string(watch.paints) + " paints\n");
            ++failures;
        }
        from = id;
    }
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "row move test failed\n" : "row move test ok\n");
    return failures ? 1 : 0;
}

// Records the thumb of the on/off switch while it travels: on to off, back on, and turned around half way. Saves the
// frames for the motion check (toggle.frames.json), pictures from the middle of the way and the end states. With
// Windows animations off it must jump at once.
int RunToggleMotionTest(const std::wstring& outDir) {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    auto setAnimations = [](BOOL on) {
        SystemParametersInfoW(SPI_SETCLIENTAREAANIMATION, 0, reinterpret_cast<void*>(static_cast<INT_PTR>(on)), 0);
    };
    setAnimations(TRUE);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    HWND toggle = GetDlgItem(hwnd, IDC_ENABLED);
    int failures = 0;
    auto expect = [&](bool ok, const std::string& what) {
        if (ok) return;
        Print("failed: " + what + "\n");
        ++failures;
    };
    std::string phases;
    auto click = [&] { SendMessageW(toggle, BM_CLICK, 0, 0); };
    // Clicks the switch and records ms milliseconds; turnAfter > 0 clicks again after that time. The two ends of the thumb are elements of their own: they may only run one way.
    auto record = [&](const char* name, DWORD ms, float& widest, float& last, DWORD turnAfter = 0) {
        std::string frames;
        const ULONGLONG start = GetTickCount64();
        widest = 0;
        int count = 0;
        for (;;) {
            const ULONGLONG t = GetTickCount64() - start;
            float pos = 0, stretch = 0;
            SettingsWindowTogglePosition(&pos, &stretch);
            widest = (std::max)(widest, stretch);
            last = pos;
            const float width = 10.8f * (1 + stretch);
            const float left = pos * (35.8f - width);
            char line[200];
            snprintf(line, sizeof(line), "%s{\"t\":%llu,\"boxes\":{\"left\":[%.2f,0,1,1],\"right\":[%.2f,0,1,1]}}", count ? "," : "", t,
                     left, left + width);
            frames += line;
            if (count++ == 0) click();
            if (turnAfter && t >= turnAfter) {
                turnAfter = 0;
                float before = 0, after = 0, stretchBefore = 0, stretchAfter = 0;
                SettingsWindowTogglePosition(&before, &stretchBefore);
                click();
                SettingsWindowTogglePosition(&after, &stretchAfter);
                expect(before > 0.1f && before < 0.95f, "caught on its way");
                expect(std::abs(after - before) < 0.2f && std::abs(stretchAfter - stretchBefore) < 0.2f, "turns around from where it is");
            }
            if (t >= ms) break;
            PumpFor(10);
        }
        phases += std::string(phases.empty() ? "" : ",") + "{\"name\":\"" + name + "\",\"frames\":[" + frames + "]}";
        return count;
    };
    float widest = 0, last = 0;
    int frames = record("open", 350, widest, last);
    expect(last == 0 && widest > 0.4f && frames >= 10, "on to off");
    if (!CaptureWindow(hwnd, outDir + L"\\toggle_off.png")) ++failures;
    record("close", 350, widest, last);
    expect(last == 1 && widest > 0.4f, "off to on");
    if (!CaptureWindow(hwnd, outDir + L"\\toggle_on.png")) ++failures;
    click();
    PumpFor(110);
    if (!CaptureWindow(hwnd, outDir + L"\\toggle_mid.png")) ++failures;
    PumpFor(350);
    record("interrupt", 460, widest, last, 110);
    expect(last == 0, "ends where the last click points");

    setAnimations(FALSE);
    float after = 0, stretchAfter = 0;
    click();
    SettingsWindowTogglePosition(&after, &stretchAfter);
    expect(after == 1 && stretchAfter == 0, "jumps at once without animations");
    setAnimations(animations);

    const std::string json = "{\"surface\":\"settings\",\"size\":\"default\",\"trigger\":\"on/off\",\"restores\":true,\"elements\":{"
                             "\"left\":{\"name\":\"thumb left end\",\"parent\":\"\"},\"right\":{\"name\":\"thumb right end\",\"parent\":\"\"}},"
                             "\"phases\":[" + phases + "]}";
    HANDLE file = CreateFileW((outDir + L"\\toggle.frames.json").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    if (file == INVALID_HANDLE_VALUE || !WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written, nullptr)) ++failures;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "toggle motion test failed\n" : "toggle motion test ok\n");
    return failures ? 1 : 0;
}

// Puts the window into the free corner above all others, so nothing lies between it and the real mouse.
bool ClearForMouse(HWND hwnd) {
    SetWindowPos(hwnd, HWND_TOPMOST, 40, 40, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    PumpFor(100);
    for (int id : {IDC_ENABLED, IDC_MODE_MUTE, IDC_LANGUAGE, IDC_CLOSE}) {
        RECT rc{};
        GetWindowRect(GetDlgItem(hwnd, id), &rc);
        HWND hit = WindowFromPoint({(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2});
        if (hit && GetAncestor(hit, GA_ROOT) == hwnd) continue;
        Print("settings window is covered, nothing measured\n");
        return false;
    }
    return true;
}

// One motion under test: how to send it there and back, and how far it is (0 to 1).
struct MotionCase {
    std::string name;
    HWND ctl;
    std::function<void()> there;
    std::function<void()> back;
    std::function<float()> now;
};

constexpr ULONGLONG kCaseBackMs = 400;
constexpr ULONGLONG kCaseAgainMs = 800;
constexpr ULONGLONG kCaseTurnMs = 870;
constexpr ULONGLONG kCaseEndMs = 1300;

// Runs on a timer, so it also goes on while a menu is open.
struct MotionRecorder {
    const MotionCase* test = nullptr;
    ULONGLONG start = 0;
    size_t step = 0;
    std::vector<std::pair<ULONGLONG, float>> frames;
} g_recorder;

void CALLBACK OnRecorderTick(HWND, UINT, UINT_PTR, DWORD) {
    if (!g_recorder.test) return;
    const ULONGLONG t = GetTickCount64() - g_recorder.start;
    g_recorder.frames.emplace_back(t, g_recorder.test->now());
    constexpr ULONGLONG kSteps[] = {0, kCaseBackMs, kCaseAgainMs, kCaseTurnMs};
    if (g_recorder.step >= std::size(kSteps) || t < kSteps[g_recorder.step]) return;
    const bool there = g_recorder.step++ % 2 == 0;
    there ? g_recorder.test->there() : g_recorder.test->back();
}

std::vector<COLORREF> ShownPixels(HWND ctl);

// Counts how often the window and its controls draw themselves.
int g_paints = 0;
LRESULT CALLBACK PaintCountProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (msg == WM_PAINT) ++g_paints;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, PaintCountProc, 78);
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Records the soft changes of the controls: mouse over, pressed, checked, menu open, text, rows rolling open. Each goes there, back, there
// again and turns around half way; saves the frames for the motion check (<name>.frames.json) and a picture from the
// middle and the end of all together. With Windows animations off everything must change at once.
int RunMotionTest(const std::wstring& outDir) {
    using settings_ui::Channel;
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    BOOL animations = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
    auto setAnimations = [](BOOL on) {
        SystemParametersInfoW(SPI_SETCLIENTAREAANIMATION, 0, reinterpret_cast<void*>(static_cast<INT_PTR>(on)), 0);
    };
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    if (!hwnd) return 2;
    setAnimations(TRUE);
    int failures = 0;
    auto expect = [&](bool ok, const std::string& what) {
        if (ok) return;
        Print("failed: " + what + "\n");
        ++failures;
    };
    auto away = [hwnd] {
        RECT rc;
        GetWindowRect(hwnd, &rc);
        SetCursorPos(rc.left + 4, rc.top + 4);
    };
    expect(ClearForMouse(hwnd), "window free for the mouse");
    away();
    PumpFor(300);

    std::vector<MotionCase> cases;
    auto add = [&](const char* name, int id, Channel channel, auto there, auto back) {
        HWND ctl = GetDlgItem(hwnd, id);
        cases.push_back({name, ctl, [ctl, there] { there(ctl); }, [ctl, back] { back(ctl); },
                         [ctl, channel] { return settings_ui::MotionNow(ctl, channel); }});
    };
    auto over = [](HWND c) {
        RECT rc;
        GetWindowRect(c, &rc);
        SetCursorPos(rc.left + (rc.bottom - rc.top) / 2, (rc.top + rc.bottom) / 2);
    };
    auto leave = [away](HWND) { away(); };
    auto press = [](HWND c) { SendMessageW(c, BM_SETSTATE, TRUE, 0); };
    auto release = [](HWND c) { SendMessageW(c, BM_SETSTATE, FALSE, 0); };
    auto check = [](HWND c) { SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0); };
    auto uncheck = [](HWND c) { SendMessageW(c, BM_SETCHECK, BST_UNCHECKED, 0); };
    uncheck(GetDlgItem(hwnd, IDC_AUTOSTART));
    PumpFor(300);
    add("hover-button", IDC_CLOSE, Channel::Hover, over, leave);
    add("hover-switch", IDC_ENABLED, Channel::Hover, over, leave);
    add("hover-box", IDC_LANGUAGE, Channel::Hover, over, leave);
    add("hover-check", IDC_AUTOSTART, Channel::Hover, over, leave);
    add("press-button", IDC_CLOSE, Channel::Press, press, release);
    add("press-check", IDC_AUTOSTART, Channel::Press, press, release);
    add("check", IDC_AUTOSTART, Channel::Check, check, uncheck);
    add("radio", IDC_MODE_LOWER, Channel::Check, check, uncheck);
    add("chevron", IDC_LANGUAGE, Channel::Open, [](HWND c) { PostMessageW(c, CB_SHOWDROPDOWN, TRUE, 0); }, [](HWND) { EndMenu(); });
    auto arm = [](HWND) { SettingsWindowArmReset(); };
    auto disarm = [](HWND) { settings_ui::DisarmReset(); };
    add("reset-colour", IDC_RESET, Channel::Check, arm, disarm);
    auto addText = [&](const char* name, int id, const std::wstring& second, auto there, auto back) {
        HWND ctl = GetDlgItem(hwnd, id);
        cases.push_back({name, ctl, there, back, [ctl, second] { return settings_ui::TextMotionNow(ctl, second); }});
    };
    addText("reset-text", IDC_RESET, Str(StrId::ResetConfirm), [] { SettingsWindowArmReset(); }, [] { settings_ui::DisarmReset(); });
    HWND status = GetDlgItem(hwnd, IDC_STATUS);
    const std::wstring first = Str(StrId::StatusActive);
    const std::wstring second = Str(StrId::StatusDisabled);
    SetWindowTextW(status, first.c_str());
    PumpFor(400);
    addText("status-text", IDC_STATUS, second, [=] { SetWindowTextW(status, second.c_str()); }, [=] { SetWindowTextW(status, first.c_str()); });
    HWND toggle = GetDlgItem(hwnd, IDC_ENABLED);
    auto click = [toggle] { SendMessageW(toggle, BM_CLICK, 0, 0); };
    addText("switch-text", IDC_ENABLED, Str(StrId::ToggleOff), click, click);

    // Rows that roll open: measured on the window itself, which grows with them.
    auto clientHeight = [hwnd] {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        return static_cast<float>(rc.bottom);
    };
    auto choose = [hwnd](int id) { SendMessageW(GetDlgItem(hwnd, id), BM_CLICK, 0, 0); };
    auto video = [hwnd](MediaMode mode) {
        HWND box = GetDlgItem(hwnd, IDC_MEDIA);
        SendMessageW(box, CB_SETCURSEL, static_cast<WPARAM>(mode), 0);
        SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDC_MEDIA, CBN_SELCHANGE), reinterpret_cast<LPARAM>(box));
    };
    auto addRows = [&](const char* name, std::function<void()> there, std::function<void()> back) {
        const float shut = clientHeight();
        there();
        PumpFor(500);
        const float open = clientHeight();
        back();
        PumpFor(500);
        expect(open > shut + 10 && clientHeight() == shut, std::string(name) + ": window grows and shrinks back");
        cases.push_back({name, hwnd, there, back, [=] { return (clientHeight() - shut) / (std::max)(1.0f, open - shut); }});
    };
    addRows("rows-music", [=] { choose(IDC_MODE_MUSIC); }, [=] { choose(IDC_MODE_MUTE); });
    addRows("rows-video", [=] { video(MediaMode::Lower); }, [=] { video(MediaMode::Off); });
    cases.push_back({"rows-level", hwnd, [=] { choose(IDC_MODE_LOWER); }, [=] { choose(IDC_MODE_MUTE); }, [] { return settings_ui::LevelRowNow(); }});

    for (const MotionCase& c : cases) {
        expect(c.now() == 0, c.name + ": starts at rest");
        g_recorder = {&c, GetTickCount64(), 0, {}};
        const UINT_PTR timer = SetTimer(nullptr, 0, 10, &OnRecorderTick);
        PumpFor(static_cast<DWORD>(kCaseEndMs));
        KillTimer(nullptr, timer);
        g_recorder.test = nullptr;
        struct Phase {
            const char* name;
            ULONGLONG from, to;
            float end;
        };
        std::string phases;
        for (const Phase& phase : {Phase{"open", 0, kCaseBackMs, 1}, Phase{"close", kCaseBackMs, kCaseAgainMs, 0},
                                   Phase{"interrupt", kCaseAgainMs, kCaseEndMs + 1000, 0}}) {
            std::string frames;
            int count = 0;
            int between = 0;
            float last = -1;
            float step = 0;
            for (const auto& [t, value] : g_recorder.frames) {
                if (t < phase.from || t >= phase.to) continue;
                if (count) step = (std::max)(step, std::abs(value - last));
                last = value;
                if (value > 0.02f && value < 0.98f) ++between;
                char line[120];
                snprintf(line, sizeof(line), "%s{\"t\":%llu,\"boxes\":{\"v\":[%.2f,0,1,1]}}", count++ ? "," : "", t - phase.from, value * 100);
                frames += line;
            }
            const std::string at = c.name + ", " + phase.name + ": ";
            expect(count >= 10, at + "only " + std::to_string(count) + " frames");
            expect(between >= 3, at + "only " + std::to_string(between) + " frames on the way");
            expect(last == phase.end, at + "ends at " + std::to_string(last));
            expect(step < 0.6f, at + "jumps by " + std::to_string(step));
            phases += std::string(phases.empty() ? "" : ",") + "{\"name\":\"" + phase.name + "\",\"frames\":[" + frames + "]}";
        }
        expect(!FramesRunning(), c.name + ": frames still run at rest");
        expect(!settings_ui::RowsMoving(), c.name + ": rows still on their way at rest");
        const std::string json = "{\"surface\":\"settings\",\"size\":\"default\",\"trigger\":\"" + c.name +
                                 "\",\"restores\":true,\"elements\":{\"v\":{\"name\":\"" + c.name + "\",\"parent\":\"\"}},\"phases\":[" +
                                 phases + "]}";
        HANDLE file = CreateFileW((outDir + L"\\" + Utf8ToWide(c.name) + L".frames.json").c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, 0, nullptr);
        DWORD written = 0;
        if (file == INVALID_HANDLE_VALUE || !WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written, nullptr)) ++failures;
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    // The menu would hold the loop; the reset is there twice, as colour and as text.
    auto all = [&](bool there) {
        for (const MotionCase& c : cases)
            if (c.name != "chevron" && c.name != "reset-text" && c.name.rfind("hover", 0) != 0 && c.name.rfind("rows", 0) != 0) there ? c.there() : c.back();
    };
    all(true);
    PumpFor(80);
    if (!CaptureWindow(hwnd, outDir + L"\\motion_mid.png")) ++failures;
    PumpFor(400);
    if (!CaptureWindow(hwnd, outDir + L"\\motion_end.png")) ++failures;
    all(false);
    PumpFor(400);

    // The rows on their way in pictures, and the hand-over: the last picture of the motion and the controls that take
    // over must not differ in a single pixel, nor may the result differ from the change without animations.
    settings_ui::DisarmReset();
    choose(IDC_MODE_MUTE);
    PumpFor(500);
    // A button that fades and rolls its text under the moving picture.
    auto rollWithReset = [=] {
        SettingsWindowArmReset();
        PumpFor(400);
        choose(IDC_MODE_MUTE);
        settings_ui::DisarmReset();
    };
    struct RowsStep {
        const char* name;
        std::function<void()> go;
    };
    const RowsStep steps[] = {{"music", [=] { choose(IDC_MODE_MUSIC); }},  {"video", [=] { video(MediaMode::Lower); }},
                              {"lower", [=] { choose(IDC_MODE_LOWER); }}, {"music2", [=] { choose(IDC_MODE_MUSIC); }},
                              {"mute", [=] { choose(IDC_MODE_MUTE); }},   {"videooff", [=] { video(MediaMode::Off); }},
                              {"music3", [=] { choose(IDC_MODE_MUSIC); }}, {"reset", [=] { rollWithReset(); }}};
    const auto differ = [](const std::vector<COLORREF>& a, const std::vector<COLORREF>& b) {
        if (a.size() != b.size()) return static_cast<size_t>(-1);
        size_t count = 0;
        for (size_t i = 0; i < a.size(); ++i) count += a[i] != b[i] ? 1 : 0;
        return count;
    };
    // Where two pictures of the same size differ.
    const auto where = [hwnd](const std::vector<COLORREF>& a, const std::vector<COLORREF>& b) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (a.size() != b.size() || !rc.right) return std::string("another size");
        RECT box{rc.right, rc.bottom, 0, 0};
        size_t first = a.size();
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i] == b[i]) continue;
            if (first == a.size()) first = i;
            const LONG x = static_cast<LONG>(i % rc.right), y = static_cast<LONG>(i / rc.right);
            box = {(std::min)(box.left, x), (std::min)(box.top, y), (std::max)(box.right, x + 1), (std::max)(box.bottom, y + 1)};
        }
        if (first == a.size()) return std::string("nowhere");
        char text[120];
        snprintf(text, sizeof(text), "(%ld,%ld)-(%ld,%ld), first %06lx against %06lx", box.left, box.top, box.right, box.bottom, a[first], b[first]);
        return std::string(text);
    };
    SetWindowSubclass(hwnd, PaintCountProc, 78, 0);
    for (HWND c = GetWindow(hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) SetWindowSubclass(c, PaintCountProc, 78, 0);
    std::vector<std::vector<COLORREF>> soft;
    for (const RowsStep& step : steps) {
        step.go();
        expect(settings_ui::RowsMoving(), std::string("rows ") + step.name + ": moves");
        bool taken = false;
        const ULONGLONG begin = GetTickCount64();
        std::vector<COLORREF> last;
        settings_ui::OnRowsHandOver([&] {
            last = ShownPixels(hwnd);
            g_paints = 0;
        });
        // One message at a time: the next frame is always due already.
        while (settings_ui::RowsMoving() && GetTickCount64() - begin < 2000) {
            if (!taken && GetTickCount64() - begin >= 100) {
                taken = true;
                if (!CaptureWindow(hwnd, outDir + L"\\rows_" + Utf8ToWide(step.name) + L"_mid.png")) ++failures;
            }
            MSG msg;
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else {
                Sleep(1);
            }
        }
        settings_ui::OnRowsHandOver(nullptr);
        // Each control drawing itself when the picture goes away would show as a flash.
        expect(g_paints == 0, std::string("rows ") + step.name + ": " + std::to_string(g_paints) + " controls draw themselves at the hand-over");
        expect(taken, std::string("rows ") + step.name + ": no picture from the middle");
        const std::vector<COLORREF> now = ShownPixels(hwnd);
        PumpFor(300);
        // What the controls draw themselves is what the picture left on screen.
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        PumpFor(50);
        const std::vector<COLORREF> rest = ShownPixels(hwnd);
        expect(differ(last, now) == 0, std::string("rows ") + step.name + ": hand-over changes " + std::to_string(differ(last, now)) + " pixels");
        expect(differ(now, rest) == 0, std::string("rows ") + step.name + ": changes after the motion " + where(now, rest));
        if (!CaptureWindow(hwnd, outDir + L"\\rows_" + Utf8ToWide(step.name) + L"_end.png")) ++failures;
        soft.push_back(rest);
    }
    // A click on the moving picture ends the motion with the right result.
    choose(IDC_MODE_MUSIC);
    Sleep(60);
    HWND cover = FindWindowExW(hwnd, nullptr, L"AdMutify.Cover", nullptr);
    expect(cover != nullptr, "rows click: no cover while moving");
    if (cover) SendMessageW(cover, WM_LBUTTONDOWN, 0, MAKELPARAM(20, 20));
    expect(!settings_ui::RowsMoving() && !FindWindowExW(hwnd, nullptr, L"AdMutify.Cover", nullptr), "rows click: motion goes on");
    PumpFor(300);
    expect(differ(ShownPixels(hwnd), soft[0]) == 0, "rows click: another result than without the click");
    // Dark, on the way.
    SetThemeOverride(2);
    SendMessageW(hwnd, WM_SYSCOLORCHANGE, 0, 0);
    PumpFor(300);
    choose(IDC_MODE_MUTE);
    for (const ULONGLONG begin = GetTickCount64(); GetTickCount64() - begin < 100;) {
        MSG msg;
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        else Sleep(1);
    }
    if (!CaptureWindow(hwnd, outDir + L"\\rows_dark_mid.png")) ++failures;
    PumpFor(500);
    if (!CaptureWindow(hwnd, outDir + L"\\rows_dark_end.png")) ++failures;
    SetThemeOverride(1);
    SendMessageW(hwnd, WM_SYSCOLORCHANGE, 0, 0);
    PumpFor(300);
    setAnimations(FALSE);
    size_t at = 0;
    for (const RowsStep& step : steps) {
        step.go();
        expect(!settings_ui::RowsMoving(), std::string("rows ") + step.name + ": at once without animations");
        PumpFor(400);
        const std::vector<COLORREF> px = ShownPixels(hwnd);
        expect(differ(px, soft[at]) == 0, std::string("rows ") + step.name + ": " + std::to_string(differ(px, soft[at])) + " pixels differ without animations " + where(px, soft[at]));
        ++at;
        if (!CaptureWindow(hwnd, outDir + L"\\rows_" + Utf8ToWide(step.name) + L"_instant.png")) ++failures;
    }

    setAnimations(FALSE);
    for (const MotionCase& c : cases) {
        if (c.name == "chevron" || c.name.rfind("hover", 0) == 0) continue;
        c.there();
        RedrawWindow(c.ctl, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        expect(c.now() == 1, c.name + ": changes at once without animations");
        c.back();
        RedrawWindow(c.ctl, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        expect(c.now() == 0, c.name + ": changes back at once without animations");
        expect(!FramesRunning(), c.name + ": no frames without animations");
    }
    setAnimations(animations);
    DestroyWindow(hwnd);
    PumpFor(100);
    Print(failures ? "motion test failed\n" : "motion test ok\n");
    return failures ? 1 : 0;
}

// The pixels a control shows right now, painted or not.
std::vector<COLORREF> ShownPixels(HWND ctl) {
    RECT rc{};
    GetClientRect(ctl, &rc);
    std::vector<COLORREF> px(static_cast<size_t>(rc.right) * rc.bottom);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), rc.right, -rc.bottom, 1, 32, BI_RGB};
    HDC dc = GetDC(ctl);
    HDC mem = CreateCompatibleDC(dc);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    GdiFlush();
    if (bits) memcpy(px.data(), bits, px.size() * sizeof(COLORREF));
    for (COLORREF& c : px) c &= 0xFFFFFF;
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(ctl, dc);
    return px;
}

// A choice box or slider goes straight from its old look to the new one: Windows must not draw its own version (blue
// selection) in between. Checked right after each message, before the control has painted itself.
int RunFlashTest() {
    int failures = 0;
    int looks = 0;
    for (int theme : {1, 2}) {
        SetThemeOverride(theme);
        Settings s;
        s.language = Language::English;
        s.media = MediaMode::Lower;
        s.mode = Mode::Music;
        AppUseInMemorySettings(s);
        SetLanguage(s.language);
        OpenSettingsWindow();
        PumpFor(600);
        HWND hwnd = SettingsWindowHandle();
        if (!hwnd) return 2;
        auto check = [&](int id, const char* what, auto&& change) {
            HWND ctl = GetDlgItem(hwnd, id);
            RedrawWindow(ctl, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            const auto before = ShownPixels(ctl);
            change(ctl);
            const auto between = ShownPixels(ctl);
            RedrawWindow(ctl, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            const auto after = ShownPixels(ctl);
            int foreign = 0;
            for (size_t i = 0; i < before.size(); ++i)
                if (between[i] != before[i] && between[i] != after[i]) ++foreign;
            if (before != after) ++looks;
            if (!IsWindowVisible(ctl)) foreign = -1;
            if (!foreign) return;
            Print("failed: theme " + std::to_string(theme) + ", control " + std::to_string(id) + ", " + what + ": " +
                  std::to_string(foreign) + " foreign pixels\n");
            ++failures;
        };
        for (int id : {IDC_MEDIA, IDC_LANGUAGE, IDC_MUSIC, IDC_MEDIA_PERCENT, IDC_MUSIC_VOLUME}) {
            const bool box = id == IDC_MEDIA || id == IDC_LANGUAGE || id == IDC_MUSIC;
            SetFocus(GetDlgItem(hwnd, IDC_CLOSE));
            check(id, "focus", [](HWND c) { SetFocus(c); });
            check(id, "key focus marks", [](HWND c) { SendMessageW(c, WM_UPDATEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0); });
            check(id, "choice with focus", [&](HWND c) { box ? SendMessageW(c, CB_SETCURSEL, 0, 0) : SendMessageW(c, TBM_SETPOS, TRUE, 60); });
            check(id, "next choice", [&](HWND c) { box ? SendMessageW(c, CB_SETCURSEL, 1, 0) : SendMessageW(c, TBM_SETPOS, TRUE, 30); });
            check(id, "focus lost", [&](HWND) { SetFocus(GetDlgItem(hwnd, IDC_CLOSE)); });
            check(id, "choice", [&](HWND c) { box ? SendMessageW(c, CB_SETCURSEL, 0, 0) : SendMessageW(c, TBM_SETPOS, TRUE, 50); });
            check(id, "disabled", [](HWND c) { EnableWindow(c, FALSE); });
            check(id, "enabled", [](HWND c) { EnableWindow(c, TRUE); });
        }
        for (int id : {IDC_AUTOSTART, IDC_MODE_LOWER}) {
            SetFocus(GetDlgItem(hwnd, IDC_CLOSE));
            check(id, "checked", [](HWND c) { SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0); });
            check(id, "unchecked", [](HWND c) { SendMessageW(c, BM_SETCHECK, BST_UNCHECKED, 0); });
            check(id, "pressed", [](HWND c) { SendMessageW(c, BM_SETSTATE, TRUE, 0); });
            check(id, "released", [](HWND c) { SendMessageW(c, BM_SETSTATE, FALSE, 0); });
            check(id, "text", [](HWND c) { SetWindowTextW(c, L"Another text"); });
            check(id, "disabled", [](HWND c) { EnableWindow(c, FALSE); });
            check(id, "enabled", [](HWND c) { EnableWindow(c, TRUE); });
        }
        for (int id : {IDC_ADS_CAPTION, IDC_GROUP_ADS, IDC_MEDIA_LABEL, IDC_MEDIA_PERCENT_VALUE, IDC_MUSIC_PATH})
            check(id, "text", [](HWND c) { SetWindowTextW(c, L"Another text"); });
        DestroyWindow(hwnd);
        PumpFor(100);
    }
    // No look that changes would mean the pixels could not be read.
    if (looks < 20) {
        Print("only " + std::to_string(looks) + " changes seen, nothing measured\n");
        ++failures;
    }
    Print(failures ? "flash test failed\n" : "flash test ok\n");
    return failures ? 1 : 0;
}

std::atomic<int> g_behindMouse{0};

LRESULT CALLBACK BehindProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ++g_behindMouse;
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(h, msg, wParam, lParam);
}

// Real clicks on the ad choices, with a window of another thread right behind: that window must not get any mouse
// message while the settings window rearranges itself.
int RunMouseThroughTest() {
    SetThemeOverride(1);
    Settings s;
    s.language = Language::English;
    AppUseInMemorySettings(s);
    SetLanguage(s.language);
    std::atomic<HWND> behind{nullptr};
    std::thread other([&] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = &BehindProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"AdMutify.ReviewBehind";
        RegisterClassW(&wc);
        behind = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP | WS_VISIBLE, 0, 0, GetSystemMetrics(SM_CXSCREEN),
                                 GetSystemMetrics(SM_CYSCREEN), nullptr, nullptr, wc.hInstance, nullptr);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    });
    PumpFor(300);
    OpenSettingsWindow();
    PumpFor(600);
    HWND hwnd = SettingsWindowHandle();
    int failures = 0;
    if (hwnd) {
        // Right behind the settings window, whichever of the two Windows put in front.
        if (behind) SetWindowPos(behind, hwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (!ClearForMouse(hwnd)) ++failures;
        int switched = 0;
        for (int i = 0; i < 24; ++i) {
            const int id = i % 3 == 0 ? IDC_MODE_LOWER : i % 3 == 1 ? IDC_MODE_MUSIC : IDC_MODE_MUTE;
            const Mode want = i % 3 == 0 ? Mode::Lower : i % 3 == 1 ? Mode::Music : Mode::Mute;
            RECT rc{};
            GetWindowRect(GetDlgItem(hwnd, id), &rc);
            SetCursorPos(rc.left + 12, (rc.top + rc.bottom) / 2);
            PumpFor(60);
            INPUT in[2]{};
            in[0].type = in[1].type = INPUT_MOUSE;
            in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            if (i == 0) g_behindMouse = 0;
            SendInput(2, in, sizeof(INPUT));
            PumpFor(120);
            if (CurrentSettings().mode == want) ++switched;
        }
        const int leaked = g_behindMouse;
        Print("mode clicks " + std::to_string(switched) + " of 24, mouse messages behind " + std::to_string(leaked) + "\n");
        // Without clicks that arrive (locked desktop) nothing was measured.
        if (switched != 24 || leaked != 0) ++failures;
        DestroyWindow(hwnd);
    } else {
        ++failures;
    }
    if (behind) PostMessageW(behind, WM_CLOSE, 0, 0);
    other.join();
    Print(failures ? "mouse through test failed\n" : "mouse through test ok\n");
    return failures ? 1 : 0;
}

// True when the button's text fits inside it with half a line height of air on each side (hidden buttons pass).
bool ButtonTextFits(HWND button) {
    if (!IsWindowVisible(button)) return true;
    wchar_t text[256];
    const int len = GetWindowTextW(button, text, static_cast<int>(std::size(text)));
    HDC dc = GetDC(button);
    HGDIOBJ old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0)));
    SIZE size{};
    GetTextExtentPoint32W(dc, text, len, &size);
    SelectObject(dc, old);
    ReleaseDC(button, dc);
    RECT rc{};
    GetClientRect(button, &rc);
    return size.cx + size.cy <= rc.right;
}

// Lines of text a static control shows: its height in lines of its font.
int ShownLines(HWND label) {
    HDC dc = GetDC(label);
    HGDIOBJ old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(label, WM_GETFONT, 0, 0)));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(label, dc);
    RECT rc{};
    GetClientRect(label, &rc);
    return tm.tmHeight > 0 ? (rc.bottom + tm.tmHeight / 2) / tm.tmHeight : 0;
}

// With every row shown (music folder, video level) and the longest language, the settings window is scaled to 100, 125, 150,
// 175 and 200 % as after a move to such a monitor. It must fit the work area with the Close button on screen, no
// two visible controls may overlap and every button shows its whole text. Each case runs once more with Premium,
// where the ad card shows its hint and the "Show settings" button.
int RunFitTest(const std::wstring& outDir) {
    SetThemeOverride(1);
    int failures = 0;
    for (bool premium : {false, true})
    for (Language language : {Language::German, Language::Polish}) {
        for (UINT dpi : {96u, 120u, 144u, 168u, 192u}) {
            Settings s;
            s.language = language;
            s.mode = Mode::Music;
            s.media = MediaMode::Lower;
            s.adMusic = AdMusic::Shuffle;
            s.adMusicPath = L"D:\\Music\\Break music";
            AppUseInMemorySettings(s);
            AppSetPremiumForReview(premium);
            SetLanguage(s.language);
            OpenSettingsWindow();
            PumpFor(600);
            HWND hwnd = SettingsWindowHandle();
            if (!hwnd) return 2;
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            RECT cur;
            GetWindowRect(hwnd, &cur);
            const UINT d0 = GetDpiForWindow(hwnd);
            RECT up{mi.rcWork.left + 40, mi.rcWork.top + 40, 0, 0};
            up.right = up.left + MulDiv(cur.right - cur.left, dpi, d0);
            up.bottom = up.top + MulDiv(cur.bottom - cur.top, dpi, d0);
            SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&up));
            PumpFor(300);
            const LayoutSnap snap = TakeSnap(hwnd);
            RECT close{};
            GetWindowRect(GetDlgItem(hwnd, IDC_CLOSE), &close);
            const std::string tag = std::string(LanguageCode(language)) + " " + std::to_string(dpi * 100 / 96) + "%" +
                                    (premium ? " premium" : "") + ": ";
            Print(tag + "window " + RectText(snap.window) + " work " + RectText(mi.rcWork) + "\n");
            if (snap.window.top < mi.rcWork.top || snap.window.bottom > mi.rcWork.bottom || close.bottom > mi.rcWork.bottom) {
                Print(tag + "does not fit\n");
                ++failures;
            }
            for (size_t i = 0; i < snap.children.size(); ++i) {
                for (size_t j = i + 1; j < snap.children.size(); ++j) {
                    const RECT& a = snap.children[i];
                    const RECT& b = snap.children[j];
                    if (a.left < 0 || b.left < 0) continue;
                    RECT both;
                    if (IntersectRect(&both, &a, &b)) {
                        Print(tag + "overlap " + std::to_string(i) + " " + RectText(a) + " and " + std::to_string(j) + " " +
                              RectText(b) + "\n");
                        ++failures;
                    }
                }
            }
            if (premium && ShownLines(GetDlgItem(hwnd, IDC_PREMIUM_HINT)) > 2) {
                Print(tag + "premium hint takes more than two lines\n");
                ++failures;
            }
            for (int id : {IDC_PREMIUM_SHOW, IDC_MUSIC_PICK, IDC_RESET, IDC_CLOSE}) {
                if (!ButtonTextFits(GetDlgItem(hwnd, id))) {
                    Print(tag + "text cut in button " + std::to_string(id) + "\n");
                    ++failures;
                }
            }
            CaptureWindow(hwnd, outDir + L"\\fit_" + Utf8ToWide(LanguageCode(language)) + L"_" + std::to_wstring(dpi) +
                                    (premium ? L"_premium" : L"") + L".png");
            DestroyWindow(hwnd);
            PumpFor(100);
        }
    }
    Print(failures ? "fit test failed\n" : "fit test ok\n");
    return failures ? 1 : 0;
}

}  // namespace

bool RunReviewCommand(int argc, wchar_t** argv, int& exitCode) {
    std::wstring shotId;
    std::wstring lang;
    std::wstring theme;
    std::wstring out = L".";
    bool ids = false;
    bool shot = false;
    bool crash = false;
    bool dpiTest = false;
    bool fitTest = false;
    bool comboTest = false;
    bool musicTest = false;
    bool premiumShowTest = false;
    bool startupRowTest = false;
    bool windowStateTest = false;
    bool mouseThroughTest = false;
    bool repaintTest = false;
    bool rowMoveTest = false;
    bool flashTest = false;
    bool toggleMotionTest = false;
    bool motionTest = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view a = argv[i];
        if (a == L"--review" && i + 1 < argc && std::wstring_view(argv[i + 1]) == L"ids") {
            ids = true;
            ++i;
        } else if (a == L"--shot" && i + 1 < argc) {
            shot = true;
            shotId = argv[++i];
        } else if (a == L"--lang" && i + 1 < argc) {
            lang = argv[++i];
        } else if (a == L"--theme" && i + 1 < argc) {
            theme = argv[++i];
        } else if (a == L"--out" && i + 1 < argc) {
            out = argv[++i];
        } else if (a == L"--hold" && i + 1 < argc) {
            // Keeps the menu open longer so a screen grab of the desktop (VM) shows the real window shape.
            g_menuHoldMs = static_cast<UINT>(std::wcstoul(argv[++i], nullptr, 10));
        } else if (a == L"--dpi-test") {
            dpiTest = true;
        } else if (a == L"--premium") {
            AppSetPremiumForReview(true);
        } else if (a == L"--fit-test") {
            fitTest = true;
        } else if (a == L"--combo-keys-test") {
            comboTest = true;
        } else if (a == L"--music-radio-test") {
            musicTest = true;
        } else if (a == L"--premium-show-test") {
            premiumShowTest = true;
        } else if (a == L"--startup-row-test") {
            startupRowTest = true;
        } else if (a == L"--window-state-test") {
            windowStateTest = true;
        } else if (a == L"--mouse-through-test") {
            mouseThroughTest = true;
        } else if (a == L"--repaint-test") {
            repaintTest = true;
        } else if (a == L"--row-move-test") {
            rowMoveTest = true;
        } else if (a == L"--flash-test") {
            flashTest = true;
        } else if (a == L"--toggle-motion-test") {
            toggleMotionTest = true;
        } else if (a == L"--motion-test") {
            motionTest = true;
        } else if (a == L"--crash-test") {
            crash = true;
        } else if (a == L"--crash-test-nothread") {
            crash = true;
            SkipCrashThreadForReview();
        }
    }

    if (crash) {
        InstallCrashHandler();
        ReserveStackGuarantee();
        Log("crash-test");
        *static_cast<volatile int*>(nullptr) = 1;
        exitCode = 3;
        return true;
    }

    if (ids) {
        std::string text;
        for (const wchar_t* s : kSurfaces) text += WideToUtf8(s) + "\n";
        Print(text);
        exitCode = 0;
        return true;
    }

    if (dpiTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        EnsureDirectory(out);
        exitCode = RunDpiTest(out);
        return true;
    }
    if (toggleMotionTest || motionTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        EnsureDirectory(out);
        exitCode = motionTest ? RunMotionTest(out) : RunToggleMotionTest(out);
        return true;
    }
    if (flashTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunFlashTest();
        return true;
    }
    if (rowMoveTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunRowMoveTest();
        return true;
    }
    if (repaintTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        EnsureDirectory(out);
        exitCode = RunRepaintTest(out);
        return true;
    }

    if (comboTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunComboKeysTest();
        return true;
    }

    if (premiumShowTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunPremiumShowTest();
        return true;
    }

    if (startupRowTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunStartupRowTest();
        return true;
    }
    if (windowStateTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunWindowStateTest();
        return true;
    }
    if (mouseThroughTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunMouseThroughTest();
        return true;
    }

    if (musicTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        exitCode = RunMusicRadioTest();
        return true;
    }

    if (fitTest) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
        EnsureDirectory(out);
        exitCode = RunFitTest(out);
        return true;
    }

    if (!shot) return false;

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetAutostartKeyOverride(L"Software\\AdMutifyReview\\Run");
    EnsureDirectory(out);

    std::vector<std::wstring> surfaces;
    if (shotId == L"all") {
        for (const wchar_t* s : kSurfaces) surfaces.push_back(s);
    } else {
        bool known = false;
        for (const wchar_t* s : kSurfaces)
            if (shotId == s) known = true;
        if (!known) {
            Print("unknown surface id\n");
            exitCode = 2;
            return true;
        }
        surfaces.push_back(shotId);
    }

    // "--lang all" runs every language; a code runs that one; no value keeps the two original ones (en, de).
    std::vector<Language> languages;
    if (lang == L"all") {
        for (int i = 1; i < kLanguageCount; ++i) languages.push_back(static_cast<Language>(i));
    } else if (lang.empty()) {
        languages = {Language::English, Language::German};
    } else {
        Language one = LanguageFromCode(WideToUtf8(lang));
        if (one == Language::System) {
            Print("unknown language code\n");
            exitCode = 2;
            return true;
        }
        languages.push_back(one);
    }

    int failures = 0;
    for (Language language : languages) {
        for (bool dark : {false, true}) {
            if ((theme == L"dark" && !dark) || (theme == L"light" && dark)) continue;
            for (const std::wstring& id : surfaces) {
                bool ok = Shoot(id, language, dark, out);
                if (!ok) {
                    ++failures;
                    Print("failed: " + WideToUtf8(id) + "\n");
                }
            }
        }
    }
    exitCode = failures ? 1 : 0;
    return true;
}
