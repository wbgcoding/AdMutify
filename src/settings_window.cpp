#include "settings_window.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <vssym32.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include "ad_music.h"
#include "app.h"
#include "autostart.h"
#include "stats.h"
#include "strings.h"
#include "theme.h"
#include "tray.h"
#include "util.h"
#include "version.h"

namespace {

constexpr wchar_t kClassName[] = L"AdMutify.Settings";
// IDI_APP in app.rc.
constexpr int kAppIconId = 1;
constexpr UINT_PTR kResetTimer = 1;
constexpr UINT kResetArmMs = 4000;
// Folders the music picker looks through for a music file before it accepts the choice unchecked.
constexpr size_t kPickerScanFolders = 2000;
constexpr DWORD kCaptionColor = 35;
constexpr COLORREF kDefaultCaptionColor = 0xFFFFFFFF;
constexpr UINT kMsgOpenCombo = WM_APP + 20;

struct Win {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT headFont = nullptr;
    HFONT bigFont = nullptr;
    HWND tip = nullptr;
    HBRUSH bg = nullptr;
    HBRUSH card = nullptr;
    UINT dpi = 96;
    ULONG_PTR gdiplus = 0;
    int hotId = 0;
    // The reset button waits for a second click.
    bool resetArmed = false;
    // The music picker while it is open, so an exit can cancel it before COM is shut down.
    IFileOpenDialog* picker = nullptr;
    bool pickerCancelled = false;
    HWND closeAfterPicker = nullptr;
    // Control id of the box whose menu is open, 0 when none.
    int menuOpenId = 0;
    // A click on the box that closed its menu must not open it again.
    ULONGLONG ignoreClickUntil = 0;
    int ignoreClickId = 0;
    RECT cards[4]{};
    // The cards as they were last put on screen.
    RECT shownCards[4]{};
    // The layout shows the Premium hint instead of the ad choices.
    bool premiumShown = false;
    // A layout was asked for while minimized; done on restore.
    bool layoutStale = false;
    // The control that had the focus when the window was left.
    HWND lastFocus = nullptr;
    // "Show settings" was clicked: the ad choices show despite Premium until the window closes.
    bool premiumExpanded = false;
    // Rolling counter: the number shown, the one it rolls away from and when the roll started (0 = still).
    std::wstring countText;
    std::wstring countFrom;
    ULONGLONG countRollStart = 0;
    // On/off switch: where its thumb travels to, where and how stretched it was when it set off, and when (0 = still).
    bool toggleOn = false;
    float toggleFrom = 0;
    float toggleStretchFrom = 0;
    ULONGLONG toggleStart = 0;
    bool loading = false;
    bool classRegistered = false;
    // Title bar and Alt+Tab icons, loaded for the window's DPI.
    HICON iconSmall = nullptr;
    HICON iconBig = nullptr;
};

Win w;

HWND Ctl(int id) { return GetDlgItem(w.hwnd, id); }

int Scale(int px) { return MulDiv(px, static_cast<int>(w.dpi), 96); }

// The closed choice boxes (video reaction, language, ad music): control id and the strings of its entries.
constexpr size_t kComboMaxItems = kLanguageCount;
struct ComboDef {
    int id;
    size_t count;
    StrId items[kComboMaxItems];
};
// The language box lists "System" (translated) and then each language by its own name; its entry order is the order of
// the Language enum, so the selection index and the enum value are the same number (the two helpers below are the only
// place that relies on it).
constexpr ComboDef kCombos[] = {
    {IDC_MEDIA, 4, {StrId::MediaOff, StrId::MediaLower, StrId::MediaMute, StrId::MediaPause}},
    {IDC_LANGUAGE, kLanguageCount, {StrId::LangSystem}},
    {IDC_MUSIC, 3, {StrId::MusicFile, StrId::MusicShuffle, StrId::MusicOrder}},
};

int LanguageIndex(Language language) {
    for (int i = 0; i < kLanguageCount; ++i)
        if (kLanguageMenuOrder[i] == language) return i;
    return 0;
}

Language LanguageAt(int index) {
    return index >= 0 && index < kLanguageCount ? kLanguageMenuOrder[index] : Language::System;
}

const wchar_t* ComboItemText(const ComboDef& def, size_t i) {
    if (def.id == IDC_LANGUAGE) return i == 0 ? Str(StrId::LangSystem) : LanguageNativeName(LanguageAt(static_cast<int>(i)));
    return Str(def.items[i]);
}

// The sliders (ad level, video level, music volume): trackbar, value label, the setting each one edits and its top.
struct SliderDef {
    int track;
    int value;
    int Settings::*field;
    int max;
};
constexpr SliderDef kSliders[] = {
    {IDC_PERCENT, IDC_PERCENT_VALUE, &Settings::lowerPercent, 90},
    {IDC_MEDIA_PERCENT, IDC_MEDIA_PERCENT_VALUE, &Settings::mediaPercent, 90},
    {IDC_MUSIC_VOLUME, IDC_MUSIC_VOLUME_VALUE, &Settings::adMusicVolume, 100},
};

// The slider a trackbar, value label or (video and music slider) left label belongs to; null for other controls.
const SliderDef* SliderFor(int id) {
    for (const SliderDef& s : kSliders)
        if (s.track == id || s.value == id) return &s;
    if (id == IDC_MEDIA_PERCENT_LABEL) return &kSliders[1];
    return id == IDC_MUSIC_VOLUME_LABEL ? &kSliders[2] : nullptr;
}

const ComboDef* ComboFor(int id) {
    for (const ComboDef& c : kCombos)
        if (c.id == id) return &c;
    return nullptr;
}

// Fills the box from its definition, keeping the selection (texts change with the language).
void FillCombo(const ComboDef& def) {
    HWND combo = Ctl(def.id);
    int sel = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < def.count; ++i) SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(ComboItemText(def, i)));
    SendMessageW(combo, CB_SETCURSEL, sel, 0);
}

// Tooltip hints: control id and text. Each is added once and its text refreshed on a language change.
struct TipDef {
    int id;
    StrId text;
};
constexpr TipDef kTips[] = {
    {IDC_HIDETRAY, StrId::OptHideTrayHint},
    {IDC_MEDIA_LABEL, StrId::MediaHint},
    {IDC_MODE_MUSIC, StrId::MusicHint},
};

LRESULT CALLBACK FlatButtonProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK SliderProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK ComboProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK CounterProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);

HWND Make(const wchar_t* cls, int id, DWORD style) {
    return CreateWindowExW(0, cls, L"", WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, w.hwnd,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

// Set while Layout only measures the window for another DPI (WM_GETDPISCALEDSIZE): nothing is moved or shown.
bool g_measuring = false;
// Frame of a choice box around its field (box height minus field height) at the DPI being measured.
int g_measureComboFrame = 0;

// What Layout wants for its controls. Nothing is touched until the final positions are known, so each control makes at
// most one step and an unchanged one none at all.
struct PlannedControl {
    int id = 0;
    RECT rc{};
    bool placed = false;
    bool show = true;
    bool setShow = false;
};
std::vector<PlannedControl> g_plan;

PlannedControl& Plan(int id) {
    for (PlannedControl& p : g_plan)
        if (p.id == id) return p;
    g_plan.push_back({id});
    return g_plan.back();
}

void Place(int id, int x, int y, int cx, int cy) {
    PlannedControl& p = Plan(id);
    p.rc = {x, y, x + cx, y + cy};
    p.placed = true;
}

RECT ControlRect(HWND ctl) {
    RECT rc{};
    GetWindowRect(ctl, &rc);
    MapWindowPoints(nullptr, w.hwnd, reinterpret_cast<POINT*>(&rc), 2);
    return rc;
}

// Layout repaints only what it moves; new texts and fonts need the whole window.
void InvalidateAll() { RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN); }

void SetText(int id, const wchar_t* text) { SetWindowTextW(Ctl(id), text); }

Gdiplus::Color ToColor(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

void RoundedPath(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float radius) {
    const float d = radius * 2;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

// Anti-aliased rounded rectangle; the outline sits on the pixel grid so it stays one pixel wide.
void FillRounded(HDC dc, const RECT& rc, float radius, COLORREF fill, COLORREF border, float borderWidth = 1.0f) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float inset = borderWidth / 2;
    Gdiplus::RectF r(rc.left + inset, rc.top + inset, rc.right - rc.left - borderWidth, rc.bottom - rc.top - borderWidth);
    Gdiplus::GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::SolidBrush brush(ToColor(fill));
    g.FillPath(&brush, &path);
    Gdiplus::Pen pen(ToColor(border), borderWidth);
    g.DrawPath(&pen, &path);
}

void StrokeRounded(HDC dc, const RECT& rc, float radius, COLORREF color, float width) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float inset = width / 2;
    Gdiplus::RectF r(rc.left + inset, rc.top + inset, rc.right - rc.left - width, rc.bottom - rc.top - width);
    Gdiplus::GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::Pen pen(ToColor(color), width);
    g.DrawPath(&pen, &path);
}

void SetComboHeights();
int ComboChrome();

// Loads the app icon in the sizes for the window's DPI. The icon file has its own drawing for every title bar
// size (16, 20, 24 px ...); the class icon alone would be the 32 px one shrunk, which blurs the glyph.
void ApplyWindowIcons() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    HICON smallIcon = nullptr;
    HICON bigIcon = nullptr;
    LoadIconWithScaleDown(inst, MAKEINTRESOURCEW(kAppIconId), GetSystemMetricsForDpi(SM_CXSMICON, w.dpi),
                          GetSystemMetricsForDpi(SM_CYSMICON, w.dpi), &smallIcon);
    LoadIconWithScaleDown(inst, MAKEINTRESOURCEW(kAppIconId), GetSystemMetricsForDpi(SM_CXICON, w.dpi),
                          GetSystemMetricsForDpi(SM_CYICON, w.dpi), &bigIcon);
    if (smallIcon) SendMessageW(w.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    if (bigIcon) SendMessageW(w.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    if (smallIcon) {
        if (w.iconSmall) DestroyIcon(w.iconSmall);
        w.iconSmall = smallIcon;
    }
    if (bigIcon) {
        if (w.iconBig) DestroyIcon(w.iconBig);
        w.iconBig = bigIcon;
    }
}

void MakeFonts() {
    if (w.font) DeleteObject(w.font);
    if (w.headFont) DeleteObject(w.headFont);
    if (w.bigFont) DeleteObject(w.bigFont);
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, w.dpi);
    w.font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW head = ncm.lfMessageFont;
    head.lfWeight = FW_SEMIBOLD;
    w.headFont = CreateFontIndirectW(&head);
    // The counter number: twice the message font, semibold.
    LOGFONTW big = head;
    big.lfHeight *= 2;
    big.lfWidth = 0;
    w.bigFont = CreateFontIndirectW(&big);
    for (int id = IDC_AUTOSTART; id <= IDC_MODE_MUSIC; ++id)
        if (HWND c = Ctl(id))
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(id == IDC_GROUP_ADS ? w.headFont : id == IDC_ADS_COUNT ? w.bigFont : w.font), TRUE);
    SendMessageW(Ctl(IDC_ADS_CAPTION), WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
    SendMessageW(Ctl(IDC_STATUS), WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
    SendMessageW(Ctl(IDC_PREMIUM_HINT), WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
    SendMessageW(Ctl(IDC_PREMIUM_SHOW), WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
    SendMessageW(Ctl(IDC_ENABLED), WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
    if (w.tip) {
        SendMessageW(w.tip, WM_SETFONT, reinterpret_cast<WPARAM>(w.font), TRUE);
        SendMessageW(w.tip, TTM_SETMAXTIPWIDTH, 0, Scale(320));
    }
    // A new font resets the field height of the boxes.
    SetComboHeights();
}

// The video and language boxes stand alone in their cards and get a taller field; the music source keeps the
// standard height of its row. The box drops the height again when it is moved, re-themed or gets a font, so the
// wanted height is kept as a property and ComboProc puts it back.
constexpr wchar_t kComboHeightProp[] = L"AdMutifyComboHeight";
// Off in the most compact layout, where every pixel of height counts.
bool g_tallCombos = true;

void SetComboHeights() {
    for (int id : {IDC_MEDIA, IDC_LANGUAGE}) {
        HWND c = Ctl(id);
        if (!c) continue;
        TEXTMETRICW tm{};
        HDC dc = GetDC(c);
        HGDIOBJ old = SelectObject(dc, w.font);
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(c, dc);
        // Without the taller field the box gets its standard height back (font height plus two).
        const int height = tm.tmHeight + (g_tallCombos ? Scale(10) : 2);
        SetPropW(c, kComboHeightProp, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(height)));
        SendMessageW(c, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), height);
    }
}

// Frame of a choice box around its field.
int ComboFrame() {
    RECT box{};
    GetWindowRect(Ctl(IDC_LANGUAGE), &box);
    const int field = static_cast<int>(SendMessageW(Ctl(IDC_LANGUAGE), CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
    return std::max(0, static_cast<int>(box.bottom - box.top) - field);
}

void CreateControls() {
    // Header: the on/off button, right of it the status, the counter and its caption.
    SetWindowSubclass(Make(L"BUTTON", IDC_ENABLED, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);
    Make(L"STATIC", IDC_STATUS, SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX);
    SetWindowSubclass(Make(L"STATIC", IDC_ADS_COUNT, SS_CENTER | SS_NOPREFIX), CounterProc, 1, 0);
    Make(L"STATIC", IDC_ADS_CAPTION, SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(L"STATIC", IDC_GROUP_ADS, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    // Shown instead of the ad choices while Spotify runs a Premium account.
    Make(L"STATIC", IDC_PREMIUM_HINT, SS_LEFT | SS_NOPREFIX);
    SetWindowSubclass(Make(L"BUTTON", IDC_PREMIUM_SHOW, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);
    Make(L"BUTTON", IDC_MODE_MUTE, BS_AUTORADIOBUTTON | BS_MULTILINE | WS_GROUP | WS_TABSTOP);
    Make(L"BUTTON", IDC_MODE_LOWER, BS_AUTORADIOBUTTON);
    Make(L"BUTTON", IDC_MODE_MUSIC, BS_AUTORADIOBUTTON | BS_MULTILINE);
    Make(TRACKBAR_CLASSW, IDC_PERCENT, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    Make(L"STATIC", IDC_PERCENT_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(L"STATIC", IDC_MUSIC_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_MUSIC, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP), ComboProc, 1, 0);
    // SS_NOTIFY for the tooltip with the full path; long paths are shortened in the middle.
    Make(L"STATIC", IDC_MUSIC_PATH, SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX | SS_PATHELLIPSIS);
    SetWindowSubclass(Make(L"BUTTON", IDC_MUSIC_PICK, BS_OWNERDRAW | WS_GROUP | WS_TABSTOP), FlatButtonProc, 1, 0);
    Make(L"STATIC", IDC_MUSIC_VOLUME_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(TRACKBAR_CLASSW, IDC_MUSIC_VOLUME, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    Make(L"STATIC", IDC_MUSIC_VOLUME_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    // SS_NOTIFY lets the label receive the mouse for its tooltip.
    Make(L"STATIC", IDC_MEDIA_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_MEDIA, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP), ComboProc, 1, 0);
    Make(L"STATIC", IDC_MEDIA_PERCENT_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(TRACKBAR_CLASSW, IDC_MEDIA_PERCENT, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    Make(L"STATIC", IDC_MEDIA_PERCENT_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(L"STATIC", IDC_LANGUAGE_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_LANGUAGE, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP),
                      ComboProc, 1, 0);
    Make(L"BUTTON", IDC_AUTOSTART, BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP);
    Make(L"BUTTON", IDC_HIDETRAY, BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP);
    // Selectable for copying, but no tab stop: it has no label, so keyboard focus there would read as an unnamed field.
    Make(L"EDIT", IDC_VERSION, ES_READONLY | ES_CENTER | ES_AUTOHSCROLL);
    SetWindowSubclass(Make(L"BUTTON", IDC_RESET, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);
    SetWindowSubclass(Make(L"BUTTON", IDC_CLOSE, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);

    for (const SliderDef& slider : kSliders) {
        HWND trk = Ctl(slider.track);
        SendMessageW(trk, TBM_SETRANGE, TRUE, MAKELONG(0, slider.max));
        SendMessageW(trk, TBM_SETLINESIZE, 0, 5);
        SendMessageW(trk, TBM_SETPAGESIZE, 0, 5);
        SetWindowSubclass(trk, SliderProc, 2, 0);
    }

    w.tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, w.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (w.tip) {
        for (const TipDef& tip : kTips) {
            TTTOOLINFOW ti{};
            ti.cbSize = sizeof(ti);
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = w.hwnd;
            ti.uId = reinterpret_cast<UINT_PTR>(Ctl(tip.id));
            ti.lpszText = const_cast<wchar_t*>(Str(tip.text));
            SendMessageW(w.tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        }
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = w.hwnd;
        ti.uId = reinterpret_cast<UINT_PTR>(Ctl(IDC_MUSIC_PATH));
        ti.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(w.tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }
}

void UpdatePercentLabels() {
    for (const SliderDef& slider : kSliders) {
        int pct = static_cast<int>(SendMessageW(Ctl(slider.track), TBM_GETPOS, 0, 0));
        SetText(slider.value, FormatText(Str(StrId::PercentValue), pct).c_str());
    }
}

// A slider works only while its choice is active; its labels turn grey with it.
void UpdateSliderEnabled(const Settings& s) {
    EnableWindow(Ctl(IDC_PERCENT), s.mode == Mode::Lower);
    EnableWindow(Ctl(IDC_MEDIA_PERCENT), s.media == MediaMode::Lower);
    for (int id : {IDC_PERCENT_VALUE, IDC_MEDIA_PERCENT_LABEL, IDC_MEDIA_PERCENT_VALUE}) InvalidateRect(Ctl(id), nullptr, TRUE);
}

// Starting without a tray icon only matters while AdMutify starts with Windows; the choice keeps its value.
void LoadAutostart() {
    const bool on = IsAutostartEnabled();
    SendMessageW(Ctl(IDC_AUTOSTART), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    if (!on && GetFocus() == Ctl(IDC_HIDETRAY)) SetFocus(Ctl(IDC_AUTOSTART));
    EnableWindow(Ctl(IDC_HIDETRAY), on);
}

bool MusicIsFolder(AdMusic m) { return m == AdMusic::Shuffle || m == AdMusic::Order; }

// The chosen file or folder, or a grey note that none is chosen; the tooltip carries the full path.
void UpdateMusicPath() {
    const Settings& s = CurrentSettings();
    const bool none = s.adMusicPath.empty();
    SetText(IDC_MUSIC_PATH, none ? Str(MusicIsFolder(s.adMusic) ? StrId::MusicNoFolder : StrId::MusicNoFile) : s.adMusicPath.c_str());
    if (w.tip) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = w.hwnd;
        ti.uId = reinterpret_cast<UINT_PTR>(Ctl(IDC_MUSIC_PATH));
        ti.lpszText = const_cast<wchar_t*>(none ? L"" : s.adMusicPath.c_str());
        SendMessageW(w.tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }
    InvalidateRect(Ctl(IDC_MUSIC_PATH), nullptr, TRUE);
}

constexpr UINT_PTR kRollTimer = 1;
constexpr UINT kRollFrameMs = 15;
// Each changed digit rolls for kRollMs; when several change, the next one to the left starts kRollStaggerMs later.
constexpr ULONGLONG kRollMs = 420;
constexpr ULONGLONG kRollStaggerMs = 70;

// Windows' "Animation effects" switch; off means every change shows at once.
bool AnimationsOn() {
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

// The number with the thousands separator of the window's language. roll: a new count rolls in like an odometer
// (the old digit moves up and out, the new one comes up from below); otherwise it shows at once.
void UpdateCounterText(bool roll = false) {
    HWND ctl = Ctl(IDC_ADS_COUNT);
    const std::wstring text = FormatCount(StatsAdsMuted());
    if (text == w.countText && w.countRollStart == 0) return;
    if (roll && !w.countText.empty() && text != w.countText && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd) && AnimationsOn()) {
        w.countFrom = w.countText;
        w.countRollStart = GetTickCount64();
        SetTimer(ctl, kRollTimer, kRollFrameMs, nullptr);
    } else {
        w.countFrom.clear();
        w.countRollStart = 0;
        KillTimer(ctl, kRollTimer);
    }
    w.countText = text;
    // The window text stays the plain number for UI Automation and screen readers.
    SetText(IDC_ADS_COUNT, text.c_str());
    InvalidateRect(ctl, nullptr, FALSE);
}

// Draws the counter centred like the static would, rolling the digits that differ from countFrom. Both numbers are
// aligned at their right end, so unchanged digits stay in place; the digits of Segoe UI share one width.
void PaintCounter(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    const int cx = rc.right;
    const int cy = rc.bottom;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, std::max(cx, 1), std::max(cy, 1));
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillRect(dc, &rc, w.bg);
    HGDIOBJ oldFont = SelectObject(dc, w.bigFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, IsHighContrast() ? ThemeText() : ThemeAccentOnBackground());
    auto widths = [&](const std::wstring& s) {
        std::vector<int> x(s.size() + 1, 0);
        for (size_t i = 0; i < s.size(); ++i) {
            SIZE size{};
            GetTextExtentPoint32W(dc, &s[i], 1, &size);
            x[i + 1] = x[i] + size.cx;
        }
        return x;
    };
    const std::wstring& to = w.countText;
    const std::vector<int> toX = widths(to);
    const int right = (cx + toX.back()) / 2;
    if (w.countRollStart == 0) {
        TextOutW(dc, right - toX.back(), 0, to.c_str(), static_cast<int>(to.size()));
    } else {
        const std::wstring& from = w.countFrom;
        const std::vector<int> fromX = widths(from);
        const ULONGLONG elapsed = GetTickCount64() - w.countRollStart;
        const size_t positions = std::max(to.size(), from.size());
        int order = 0;
        bool running = false;
        for (size_t k = 0; k < positions; ++k) {
            // k counts from the right end.
            const bool hasTo = k < to.size();
            const bool hasFrom = k < from.size();
            const size_t ti = to.size() - 1 - k;
            const size_t fi = from.size() - 1 - k;
            const int toLeft = hasTo ? right - toX.back() + toX[ti] : 0;
            const int fromLeft = hasFrom ? right - fromX.back() + fromX[fi] : 0;
            if (hasTo && hasFrom && to[ti] == from[fi]) {
                TextOutW(dc, toLeft, 0, &to[ti], 1);
                continue;
            }
            const ULONGLONG delay = kRollStaggerMs * order++;
            double p = elapsed <= delay ? 0.0 : static_cast<double>(elapsed - delay) / kRollMs;
            if (p < 1.0) running = true;
            p = std::min(p, 1.0);
            const double eased = 1.0 - (1.0 - p) * (1.0 - p) * (1.0 - p);
            const int shift = static_cast<int>(eased * cy + 0.5);
            if (hasFrom) TextOutW(dc, fromLeft, -shift, &from[fi], 1);
            if (hasTo) TextOutW(dc, toLeft, cy - shift, &to[ti], 1);
        }
        if (!running) {
            w.countRollStart = 0;
            w.countFrom.clear();
            KillTimer(h, kRollTimer);
        }
    }
    SelectObject(dc, oldFont);
    BitBlt(target, 0, 0, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

LRESULT CALLBACK CounterProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintCounter(h, dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wParam == kRollTimer) {
                // Minimized, the window gets no paint that would end the roll.
                if (IsIconic(w.hwnd)) {
                    w.countRollStart = 0;
                    w.countFrom.clear();
                    KillTimer(h, kRollTimer);
                }
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(h, CounterProc, 1); break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Sets a text and repaints only when it changed: the status is pushed on every state check.
void SetTextIfChanged(int id, const wchar_t* text) {
    wchar_t current[256];
    GetWindowTextW(Ctl(id), current, static_cast<int>(std::size(current)));
    if (wcscmp(current, text) == 0) return;
    SetText(id, text);
    InvalidateRect(Ctl(id), nullptr, TRUE);
}

// The thumb of the on/off switch stretches while it travels and settles round at the other end.
constexpr UINT_PTR kToggleTimer = 2;
constexpr UINT kToggleFrameMs = 15;
constexpr ULONGLONG kToggleMs = 220;
// Longest stretch, as a share of the thumb's diameter.
constexpr float kToggleStretch = 0.6f;

struct ToggleState {
    // 0 = off, 1 = on.
    float pos = 0;
    float stretch = 0;
};

ToggleState ToggleNow() {
    const float target = w.toggleOn ? 1.0f : 0.0f;
    if (!w.toggleStart) return {target, 0};
    const float t = std::min(1.0f, static_cast<float>(GetTickCount64() - w.toggleStart) / kToggleMs);
    const float eased = t * t * (3 - 2 * t);
    const float way = std::abs(target - w.toggleFrom);
    return {w.toggleFrom + (target - w.toggleFrom) * eased,
            w.toggleStretchFrom * (1 - eased) + kToggleStretch * way * std::sin(3.14159265f * t)};
}

// Follows the on/off state. A change during the motion turns around from where the thumb is.
void UpdateToggle() {
    const bool on = CurrentSettings().enabled;
    if (on == w.toggleOn) return;
    HWND ctl = Ctl(IDC_ENABLED);
    const ToggleState now = ToggleNow();
    w.toggleOn = on;
    if (IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd) && AnimationsOn() && !IsHighContrast()) {
        w.toggleFrom = now.pos;
        w.toggleStretchFrom = now.stretch;
        w.toggleStart = GetTickCount64();
        SetTimer(ctl, kToggleTimer, kToggleFrameMs, nullptr);
    } else {
        w.toggleStart = 0;
        KillTimer(ctl, kToggleTimer);
    }
    InvalidateRect(ctl, nullptr, FALSE);
}

void UpdateStatusText() {
    const bool enabled = CurrentSettings().enabled;
    UpdateToggle();
    SetTextIfChanged(IDC_ENABLED, Str(enabled ? StrId::ToggleOn : StrId::ToggleOff));
    // Before the first state check (review shots) there is no status yet.
    SetTextIfChanged(IDC_STATUS, CurrentStatus().empty() ? Str(SpotifyPremium() ? StrId::StatusPremium : StrId::StatusActive)
                                                        : CurrentStatus().c_str());
}

void ApplyTexts() {
    InvalidateAll();
    SetWindowTextW(w.hwnd, L"AdMutify");
    UpdateCounterText();
    UpdateStatusText();
    SetText(IDC_ADS_CAPTION, Str(StrId::AdsMutedCaption));
    SetText(IDC_AUTOSTART, Str(StrId::OptAutostart));
    SetText(IDC_HIDETRAY, Str(StrId::OptHideTray));
    if (w.tip) {
        for (const TipDef& tip : kTips) {
            TTTOOLINFOW ti{};
            ti.cbSize = sizeof(ti);
            ti.hwnd = w.hwnd;
            ti.uId = reinterpret_cast<UINT_PTR>(Ctl(tip.id));
            ti.lpszText = const_cast<wchar_t*>(Str(tip.text));
            SendMessageW(w.tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
        }
    }
    SetText(IDC_GROUP_ADS, Str(StrId::GroupAds));
    SetText(IDC_PREMIUM_HINT, Str(StrId::PremiumHint));
    SetText(IDC_PREMIUM_SHOW, Str(StrId::PremiumShowSettings));
    SetText(IDC_MODE_MUTE, Str(StrId::ModeMute));
    SetText(IDC_MODE_LOWER, Str(StrId::ModeLower));
    SetText(IDC_PERCENT, Str(StrId::ModeLower));
    SetText(IDC_MODE_MUSIC, Str(StrId::ModeMusic));
    SetText(IDC_MUSIC_LABEL, Str(StrId::MusicSource));
    SetText(IDC_MUSIC_PICK, Str(StrId::MusicPick));
    SetText(IDC_MUSIC_VOLUME, Str(StrId::MusicVolumeLabel));
    SetText(IDC_MUSIC_VOLUME_LABEL, Str(StrId::MusicVolumeLabel));
    UpdateMusicPath();
    SetText(IDC_MEDIA_LABEL, Str(StrId::MediaLabel));
    SetText(IDC_MEDIA_PERCENT, Str(StrId::MediaPercentLabel));
    SetText(IDC_MEDIA_PERCENT_LABEL, Str(StrId::MediaPercentLabel));
    SetText(IDC_LANGUAGE_LABEL, Str(StrId::LanguageLabel));
    for (const ComboDef& def : kCombos) FillCombo(def);
    SetText(IDC_RESET, Str(w.resetArmed ? StrId::ResetConfirm : StrId::ResetButton));
    SetText(IDC_CLOSE, Str(StrId::Close));
    wchar_t version[128];
    swprintf_s(version, L"AdMutify %hs  " ADMUTIFY_COPYRIGHT_W, ADMUTIFY_VERSION_STR);
    SetText(IDC_VERSION, version);
    UpdatePercentLabels();
}

int TextWidth(HDC dc, HFONT font, int id) {
    wchar_t text[256];
    GetWindowTextW(Ctl(id), text, static_cast<int>(std::size(text)));
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
    SelectObject(dc, old);
    return size.cx;
}

// Number of lines a label takes when it may wrap inside `width` pixels.
int WrappedLines(HDC dc, HFONT font, int id, int width) {
    wchar_t text[256];
    GetWindowTextW(Ctl(id), text, static_cast<int>(std::size(text)));
    HGDIOBJ old = SelectObject(dc, font);
    RECT rc{0, 0, std::max(width, 1), 0};
    DrawTextW(dc, text, -1, &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_LEFT);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    return std::max(1, static_cast<int>((rc.bottom - rc.top + tm.tmHeight - 1) / std::max<LONG>(tm.tmHeight, 1)));
}

// The narrowest width that shows a control's text in at most two lines, broken at a space.
int TwoLineWidth(HDC dc, HFONT font, int id) {
    wchar_t text[256];
    const int len = GetWindowTextW(Ctl(id), text, static_cast<int>(std::size(text)));
    HGDIOBJ old = SelectObject(dc, font);
    auto width = [&](int from, int count) {
        SIZE size{};
        GetTextExtentPoint32W(dc, text + from, count, &size);
        return static_cast<int>(size.cx);
    };
    int best = width(0, len);
    for (int i = 0; i < len; ++i)
        if (text[i] == L' ') best = std::min(best, std::max(width(0, i), width(i + 1, len - i - 1)));
    SelectObject(dc, old);
    return best;
}

// Width of the widest entry of a choice box.
int WidestItem(HDC dc, HFONT font, const ComboDef& def) {
    HGDIOBJ old = SelectObject(dc, font);
    int widest = 0;
    for (size_t i = 0; i < def.count; ++i) {
        const wchar_t* text = ComboItemText(def, i);
        SIZE size{};
        GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
        widest = std::max(widest, static_cast<int>(size.cx));
    }
    SelectObject(dc, old);
    return widest;
}

// The music rows (source, path, volume) only exist while the music radio is selected.
bool MusicRowsShown() { return SendMessageW(Ctl(IDC_MODE_MUSIC), BM_GETCHECK, 0, 0) == BST_CHECKED; }

// The video level row only exists while the choice is "Lower Spotify".
bool MediaLevelShown() {
    return SendMessageW(Ctl(IDC_MEDIA), CB_GETCURSEL, 0, 0) == static_cast<LRESULT>(MediaMode::Lower);
}

enum class Placement { Center, KeepFit, Keep };

// Center: middle of the monitor under the cursor. KeepFit: same top-left, pulled back into the monitor the window is
// on. Keep: same top-left untouched, used after a DPI change where Windows already chose the spot; pulling the window
// back there would move it to the old monitor and flip the scaling again.
// density 0 is the normal layout; 1 to 3 tighten rows and gaps step by step while the window is taller than the
// monitor's work area (high scaling, large text, small screens).
constexpr int kMaxDensity = 3;
// From this density on the choice boxes, headings and the version line drop their extra height.
constexpr int kCompactDensity = 2;
// Shows or hides a row control.
void ShowRow(int id, bool show) {
    PlannedControl& p = Plan(id);
    p.show = show;
    p.setShow = true;
}

// Carries out the planned positions and marks only what changed for repainting.
void ApplyPlan() {
    const std::vector<PlannedControl> plan = std::move(g_plan);
    for (const PlannedControl& p : plan) {
        HWND ctl = Ctl(p.id);
        if (!ctl) continue;
        const RECT old = ControlRect(ctl);
        const bool wasShown = (GetWindowLongPtrW(ctl, GWL_STYLE) & WS_VISIBLE) != 0;
        const bool show = p.setShow ? p.show : wasShown;
        const bool move = p.placed && !EqualRect(&old, &p.rc);
        if (!move && show == wasShown) continue;
        UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS;
        if (!move) flags |= SWP_NOMOVE | SWP_NOSIZE;
        if (show != wasShown) flags |= show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
        SetWindowPos(ctl, nullptr, p.rc.left, p.rc.top, p.rc.right - p.rc.left, p.rc.bottom - p.rc.top, flags);
        if (wasShown) RedrawWindow(w.hwnd, &old, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        if (show) {
            const RECT now = ControlRect(ctl);
            RedrawWindow(w.hwnd, &now, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
    }
}

// Returns the window size it laid out (while measuring: the size it would take, nothing changes).
SIZE Layout(Placement placement, int density = 0) {
    // Closed meanwhile: without a window the redraw below would hit the whole screen.
    if (!w.hwnd) return {};
    // Minimized, the window rectangle is only its parking spot.
    if (!g_measuring && IsIconic(w.hwnd)) {
        w.layoutStale = true;
        return {};
    }
    const bool center = placement == Placement::Center;
    g_plan.clear();
    HDC dc = GetDC(w.hwnd);
    HGDIOBJ oldFont = SelectObject(dc, w.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, oldFont);
    // The reset button keeps one width for both of its texts.
    int resetTextW = 0;
    {
        HGDIOBJ oldFont2 = SelectObject(dc, w.font);
        for (StrId id : {StrId::ResetButton, StrId::ResetConfirm}) {
            const wchar_t* text = Str(id);
            SIZE size{};
            GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
            resetTextW = std::max(resetTextW, static_cast<int>(size.cx));
        }
        SelectObject(dc, oldFont2);
    }
    const int lowerTextW = TextWidth(dc, w.font, IDC_MODE_LOWER);
    const int closeTextW = TextWidth(dc, w.font, IDC_CLOSE);
    const int labelTextW = TextWidth(dc, w.font, IDC_LANGUAGE_LABEL);
    const int mediaLabelW = TextWidth(dc, w.font, IDC_MEDIA_LABEL);
    const int mediaLevelLabelW = TextWidth(dc, w.font, IDC_MEDIA_PERCENT_LABEL);
    const int musicLabelW = TextWidth(dc, w.font, IDC_MUSIC_LABEL);
    const int musicVolumeLabelW = TextWidth(dc, w.font, IDC_MUSIC_VOLUME_LABEL);
    const int pickTextW = TextWidth(dc, w.font, IDC_MUSIC_PICK);

    const int u = tm.tmHeight;
    const int ave = tm.tmAveCharWidth;
    // Per density: row height in eighths of u, outer margin, card padding and the gaps between cards in quarters or
    // sixths of u.
    static constexpr int kRowE[] = {16, 14, 12, 11};
    static constexpr int kMarginQ[] = {5, 4, 3, 2};
    static constexpr int kVpadSixths[] = {4, 3, 2, 1};
    static constexpr int kCardGapQ[] = {3, 2, 1, 1};
    static constexpr int kSectionGapQ[] = {4, 3, 2, 1};
    const int rowH = u * kRowE[density] / 8;
    const int margin = u * kMarginQ[density] / 4;
    const int pad = u;
    const int vpad = u * kVpadSixths[density] / 6;
    const int cardGap = u * kCardGapQ[density] / 4;
    const int sectionGap = u * kSectionGapQ[density] / 4;
    const int indent = GetSystemMetricsForDpi(SM_CXMENUCHECK, w.dpi) + u / 2;
    const int valW = 6 * ave;
    const int sliderMin = 10 * ave;
    const int pickW = std::max(12 * ave, pickTextW + 2 * u);
    const int premiumShowW = std::max(12 * ave, TextWidth(dc, w.font, IDC_PREMIUM_SHOW) + 2 * u);

    // The window is as wide as the longest label that cannot wrap needs (checkbox labels with their glyph indent, the
    // "lower" radio label with the slider's minimum and value, each label with its choice box), but never narrower
    // than 48 and never wider than 84 average characters. Checkbox labels beyond the cap wrap onto further lines.
    const int mediaItemsW = WidestItem(dc, w.font, kCombos[0]);
    const int languageItemsW = WidestItem(dc, w.font, kCombos[1]);
    const int musicItemsW = WidestItem(dc, w.font, kCombos[2]);
    // Beyond its longest entry a box needs its padding and chevron, plus a line height of air so no entry is cut,
    // whatever the font rounds to.
    const int comboExtra = ComboChrome() + u;
    // The on/off switch: a rounded track with its state word below, centred beside the three header lines.
    int toggleTextW = 0;
    {
        HGDIOBJ oldFont3 = SelectObject(dc, w.font);
        for (StrId id : {StrId::ToggleOn, StrId::ToggleOff}) {
            const wchar_t* text = Str(id);
            SIZE size{};
            GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
            toggleTextW = std::max(toggleTextW, static_cast<int>(size.cx));
        }
        SelectObject(dc, oldFont3);
    }
    // The status line changes while the window is open, so the widest of its texts counts.
    int statusTextW = 0;
    {
        HGDIOBJ oldFont4 = SelectObject(dc, w.font);
        for (int i = static_cast<int>(StrId::StatusActive); i <= static_cast<int>(StrId::StatusDisabled); ++i) {
            const std::wstring text = FormatPercent(static_cast<StrId>(i), 90);
            SIZE size{};
            GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
            statusTextW = std::max(statusTextW, static_cast<int>(size.cx));
        }
        SelectObject(dc, oldFont4);
    }
    TEXTMETRICW bigTm{};
    {
        HGDIOBJ oldBig = SelectObject(dc, w.bigFont);
        GetTextMetricsW(dc, &bigTm);
        SelectObject(dc, oldBig);
    }
    const int headerH = u + bigTm.tmAscent + u / 6 + u;
    const int trackH = u * 5 / 4;
    const int toggleW = std::max(trackH * 2 + trackH / 4, toggleTextW) + Scale(8);
    const int toggleH = trackH + Scale(8) + u * 5 / 4;
    const int headerTextX = toggleW + u;
    int need = std::max({2 * pad + headerTextX + std::max({TextWidth(dc, w.bigFont, IDC_ADS_COUNT), TextWidth(dc, w.font, IDC_ADS_CAPTION),
                                                 statusTextW}) + u,
                         indent + std::max({TextWidth(dc, w.font, IDC_AUTOSTART), indent + TextWidth(dc, w.font, IDC_HIDETRAY),
                                            TextWidth(dc, w.font, IDC_MODE_MUTE), TextWidth(dc, w.font, IDC_MODE_MUSIC)}) + u,
                         indent + lowerTextW + u + sliderMin + valW,
                         mediaLevelLabelW + u + sliderMin + valW,
                         indent + musicVolumeLabelW + u + sliderMin + valW,
                         indent + musicLabelW + u + musicItemsW + comboExtra,
                         mediaLabelW + u + mediaItemsW + comboExtra,
                         labelTextW + u + languageItemsW + comboExtra,
                         // Premium: the hint, in two lines at most, beside its button.
                         SpotifyPremium() ? TwoLineWidth(dc, w.font, IDC_PREMIUM_HINT) + ave + u / 2 + premiumShowW : 0,
                         // Footer: reset and close button side by side (the frame adds the card padding back).
                         std::max(12 * ave, resetTextW + 2 * u) + std::max(12 * ave, closeTextW + 2 * u) + u - 2 * pad});
    const int frame = 2 * pad + 2 * margin;
    const int clientW = std::clamp(need + frame, 48 * ave, 84 * ave);
    const int cardW = clientW - 2 * margin;
    const int x0 = margin + pad;
    const int innerW = cardW - 2 * pad;
    // Row height of a label that may wrap: one line keeps the standard row.
    auto wrapRowH = [&](int id, int off = 0) {
        const int lines = WrappedLines(dc, w.font, id, innerW - off - indent - u);
        return std::max(rowH, lines * u + u * 2 / 3);
    };
    const int autostartH = wrapRowH(IDC_AUTOSTART);
    const int hideTrayH = wrapRowH(IDC_HIDETRAY, indent);
    const int muteH = wrapRowH(IDC_MODE_MUTE);
    const int musicH = wrapRowH(IDC_MODE_MUSIC);
    // Premium: a hint of at most two lines, and a button that shows the ad choices anyway until the window closes.
    const bool premium = SpotifyPremium();
    const bool choices = !premium || w.premiumExpanded;
    // The premium button fits its text; the window widens for it like for every other button (see need).
    const int showW = premiumShowW;
    const int hintW = choices ? innerW : innerW - showW - u / 2;
    const int hintLines = premium ? WrappedLines(dc, w.font, IDC_PREMIUM_HINT, hintW) : 0;
    const int hintH = premium ? std::max(rowH, hintLines * u + u * 2 / 3) : 0;
    ReleaseDC(w.hwnd, dc);
    int y = u / 3;

    // Header, no card: the on/off switch indented like the card content (its track lines up with the radio buttons);
    // the three lines (status, counter number, caption) are centred in the space right of it.
    {
        const int top = y;
        const int toggleX = x0 - (toggleW - (trackH * 2 + trackH / 4)) / 2;
        Place(IDC_ENABLED, toggleX, top + (headerH - toggleH) / 2, toggleW, toggleH);
        const int tx = toggleX + headerTextX;
        const int tw = margin + cardW - pad - tx;
        Place(IDC_STATUS, tx, y, tw, u);
        y += u;
        // Digits do not use the descent: the control ends at the baseline, so number and caption sit close together.
        // It starts below the status line; its internal leading is the gap to it.
        Place(IDC_ADS_COUNT, tx, y, tw, bigTm.tmAscent);
        y += bigTm.tmAscent + u / 6;
        Place(IDC_ADS_CAPTION, tx, y, tw, u);
        y = top + headerH + u / 2;
    }

    // Section heading and card 1: what happens during an ad.
    const int headH = density >= kCompactDensity ? u * 5 / 4 : u * 3 / 2;
    Place(IDC_GROUP_ADS, margin + u / 4, y, cardW - u / 4, headH);
    y += headH + u / 3;
    w.cards[0] = {margin, y, margin + cardW, 0};
    y += vpad;
    // Slider rows line up with the ad slider; `off` indents the label of the music rows under their radio.
    const int lowerW = std::min(innerW - sliderMin - valW,
                                std::max({lowerTextW + indent + u, mediaLevelLabelW + u, musicVolumeLabelW + indent + u}));
    auto sliderRow = [&](int labelId, int trackId, int valueId, bool show, int off) {
        Place(labelId, x0 + off, y, lowerW - off, rowH);
        Place(trackId, x0 + lowerW, y, innerW - lowerW - valW, rowH);
        Place(valueId, x0 + innerW - valW, y, valW, rowH);
        for (int id : {labelId, trackId, valueId}) ShowRow(id, show);
        if (show) y += rowH;
    };
    // Height of a choice box: the field SetComboHeights sets for this density plus its frame; the music box keeps the
    // height it has.
    auto comboHeight = [&](int comboId) {
        const bool own = comboId == IDC_MEDIA || comboId == IDC_LANGUAGE;
        if (!own && !g_measuring) {
            RECT comboRc{};
            GetWindowRect(Ctl(comboId), &comboRc);
            return static_cast<int>(comboRc.bottom - comboRc.top);
        }
        return u + (own && density < kCompactDensity ? Scale(10) : 2) + (g_measuring ? g_measureComboFrame : ComboFrame());
    };
    // Label on the left, choice box on the right of the row at y; the box is centred on the row.
    auto placeCombo = [&](int off, int labelId, int comboId, int labelW, int itemsW, int rowHeight) {
        const int avail = innerW - off;
        const int comboW = std::max({avail * 2 / 5, std::min(avail - labelW - u, 22 * ave), std::min(itemsW + comboExtra, avail - labelW - u)});
        Place(labelId, x0 + off, y, avail - comboW - u / 2, rowHeight);
        const int comboH = comboHeight(comboId);
        Place(comboId, x0 + innerW - comboW, y + (rowHeight - comboH) / 2, comboW, comboH);
    };
    // A Premium account plays no ads: the hint replaces the ad choices (they keep their values) unless the user
    // asked to see them.
    ShowRow(IDC_PREMIUM_HINT, premium);
    ShowRow(IDC_PREMIUM_SHOW, !choices);
    for (int id : {IDC_MODE_MUTE, IDC_MODE_LOWER, IDC_MODE_MUSIC}) ShowRow(id, choices);
    if (premium) {
        Place(IDC_PREMIUM_HINT, x0, y + (hintH - hintLines * u) / 2, hintW, hintLines * u);
        Place(IDC_PREMIUM_SHOW, x0 + innerW - showW, y + (hintH - rowH) / 2, showW, rowH);
        y += hintH;
    }
    if (choices) {
        Place(IDC_MODE_MUTE, x0, y, innerW, muteH);
        y += muteH;
    }
    {
        // The level slider exists only while "lower" is chosen.
        const bool show = choices && SendMessageW(Ctl(IDC_MODE_LOWER), BM_GETCHECK, 0, 0) == BST_CHECKED;
        Place(IDC_MODE_LOWER, x0, y, show ? lowerW : innerW, rowH);
        Place(IDC_PERCENT, x0 + lowerW, y, innerW - lowerW - valW, rowH);
        Place(IDC_PERCENT_VALUE, x0 + innerW - valW, y, valW, rowH);
        for (int id : {IDC_PERCENT, IDC_PERCENT_VALUE}) ShowRow(id, show);
        if (choices) y += rowH;
    }
    if (choices) {
        Place(IDC_MODE_MUSIC, x0, y, innerW, musicH);
        y += musicH;
    }
    {
        // Source, path and volume exist only while the music radio is selected.
        const bool show = choices && MusicRowsShown();
        placeCombo(indent, IDC_MUSIC_LABEL, IDC_MUSIC, musicLabelW, musicItemsW, rowH);
        for (int id : {IDC_MUSIC_LABEL, IDC_MUSIC}) ShowRow(id, show);
        if (show) y += rowH;
        const int buttonW = std::min(pickW, (innerW - indent) / 2);
        Place(IDC_MUSIC_PATH, x0 + indent, y, innerW - indent - buttonW - u / 2, rowH);
        Place(IDC_MUSIC_PICK, x0 + innerW - buttonW, y, buttonW, rowH);
        for (int id : {IDC_MUSIC_PATH, IDC_MUSIC_PICK}) ShowRow(id, show);
        if (show) y += rowH;
        sliderRow(IDC_MUSIC_VOLUME_LABEL, IDC_MUSIC_VOLUME, IDC_MUSIC_VOLUME_VALUE, show, indent);
    }
    y += vpad;
    w.cards[0].bottom = y;
    y += cardGap;

    // Cards 2 and 3: video reaction and language, each one label and one choice box; the video card adds a level
    // slider below.
    auto comboRow = [&](RECT& card, int labelId, int comboId, int labelW, int itemsW, bool level) {
        card = {margin, y, margin + cardW, 0};
        y += vpad;
        // The taller box keeps a small even gap to the card edge, also in the compact layout.
        const int boxRowH = std::max(rowH, comboHeight(comboId) + u / 3);
        placeCombo(0, labelId, comboId, labelW, itemsW, boxRowH);
        y += boxRowH;
        if (level) sliderRow(IDC_MEDIA_PERCENT_LABEL, IDC_MEDIA_PERCENT, IDC_MEDIA_PERCENT_VALUE, MediaLevelShown(), 0);
        y += vpad;
        card.bottom = y;
    };
    comboRow(w.cards[1], IDC_MEDIA_LABEL, IDC_MEDIA, mediaLabelW, mediaItemsW, true);
    y += cardGap;
    comboRow(w.cards[2], IDC_LANGUAGE_LABEL, IDC_LANGUAGE, labelTextW, languageItemsW, false);
    y += cardGap;

    // Card 4: start options.
    w.cards[3] = {margin, y, margin + cardW, 0};
    y += vpad;
    Place(IDC_AUTOSTART, x0, y, innerW, autostartH);
    y += autostartH;
    // Depends on the option above, so it is indented below it.
    Place(IDC_HIDETRAY, x0 + indent, y, innerW - indent, hideTrayH);
    y += hideTrayH + vpad;
    w.cards[3].bottom = y;
    y += sectionGap;

    // Footer: version, reset link, close button.
    const int editH = density >= kCompactDensity ? u * 5 / 4 : u * 3 / 2;
    Place(IDC_VERSION, margin, y, cardW, editH);
    y += editH + u / 2;
    const int closeW = std::max(12 * ave, closeTextW + 2 * u);
    const int closeH = rowH;
    Place(IDC_RESET, margin, y, std::max(12 * ave, resetTextW + 2 * u), closeH);
    Place(IDC_CLOSE, margin + cardW - closeW, y, closeW, closeH);
    y += closeH + margin;

    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(w.hwnd, GWL_STYLE));
    DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE));
    RECT rc{0, 0, clientW, y};
    AdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, w.dpi);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    RECT cur;
    GetWindowRect(w.hwnd, &cur);
    POINT anchor{cur.left, cur.top};
    // While measuring for a move onto another monitor, the cursor is on that monitor.
    if (center || g_measuring) GetCursorPos(&anchor);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(center || g_measuring ? MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST)
                                          : MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST),
                    &mi);
    const int workH = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);
    if (density < kMaxDensity && winH > workH) {
        return Layout(placement, density + 1);
    }
    if (g_measuring) return SIZE{winW, winH};
    w.premiumShown = premium;
    int x, yy;
    if (center) {
        x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - winW) / 2;
        yy = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - winH) / 2;
    } else {
        x = anchor.x;
        yy = anchor.y;
    }
    if (placement != Placement::Keep) {
        if (x + winW > mi.rcWork.right) x = mi.rcWork.right - winW;
        if (yy + winH > mi.rcWork.bottom) yy = mi.rcWork.bottom - winH;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (yy < mi.rcWork.top) yy = mi.rcWork.top;
    } else if (yy + winH > mi.rcWork.bottom) {
        // After a DPI change the window may grow past the bottom: move it up, but only while it stays on the same
        // monitor (a move onto another one would flip the scaling again).
        const int up = std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - winH);
        RECT moved{x, up, x + winW, up + winH};
        if (MonitorFromRect(&moved, MONITOR_DEFAULTTONEAREST) == MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST)) yy = up;
    }
    // No WM_SETREDRAW on the window here: without redraw Windows takes it for hidden, and the mouse reaches the window
    // behind it for a moment.
    if (g_tallCombos != (density < kCompactDensity)) {
        g_tallCombos = density < kCompactDensity;
        SetComboHeights();
    }
    ApplyPlan();
    SetWindowPos(w.hwnd, nullptr, x, yy, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    // The cards are drawn by the window itself, below the controls.
    for (size_t i = 0; i < std::size(w.cards); ++i) {
        if (EqualRect(&w.shownCards[i], &w.cards[i])) continue;
        RECT changed{};
        UnionRect(&changed, &w.shownCards[i], &w.cards[i]);
        w.shownCards[i] = w.cards[i];
        RedrawWindow(w.hwnd, &changed, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    RedrawWindow(w.hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    return SIZE{winW, winH};
}

// The window size at another DPI, laid out exactly as Layout will do it after the change. Windows uses it to
// place the window on the new monitor, so the switch needs a single resize and never flips back.
SIZE MeasureForDpi(UINT dpi) {
    const UINT oldDpi = w.dpi;
    const HFONT oldFont = w.font, oldHead = w.headFont, oldBig = w.bigFont;
    RECT oldCards[std::size(w.cards)];
    std::copy(std::begin(w.cards), std::end(w.cards), oldCards);
    // Frame of the boxes now, scaled to the new DPI.
    g_measureComboFrame = MulDiv(ComboFrame(), static_cast<int>(dpi), static_cast<int>(oldDpi));
    w.dpi = dpi;
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi);
    LOGFONTW head = ncm.lfMessageFont;
    head.lfWeight = FW_SEMIBOLD;
    LOGFONTW big = head;
    big.lfHeight *= 2;
    big.lfWidth = 0;
    w.font = CreateFontIndirectW(&ncm.lfMessageFont);
    w.headFont = CreateFontIndirectW(&head);
    w.bigFont = CreateFontIndirectW(&big);
    g_measuring = true;
    const SIZE size = Layout(Placement::Keep);
    g_measuring = false;
    DeleteObject(w.font);
    DeleteObject(w.headFont);
    DeleteObject(w.bigFont);
    w.font = oldFont;
    w.headFont = oldHead;
    w.bigFont = oldBig;
    w.dpi = oldDpi;
    std::copy(std::begin(oldCards), std::end(oldCards), w.cards);
    return size;
}

void LoadFromSettings() {
    w.loading = true;
    const Settings& s = CurrentSettings();
    LoadAutostart();
    SendMessageW(Ctl(IDC_HIDETRAY), BM_SETCHECK, s.hideTray ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(Ctl(IDC_MODE_MUTE), BM_SETCHECK, s.mode == Mode::Mute ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(Ctl(IDC_MODE_LOWER), BM_SETCHECK, s.mode == Mode::Lower ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(Ctl(IDC_MODE_MUSIC), BM_SETCHECK, s.mode == Mode::Music ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(Ctl(IDC_PERCENT), TBM_SETPOS, TRUE, s.lowerPercent);
    SendMessageW(Ctl(IDC_MEDIA_PERCENT), TBM_SETPOS, TRUE, s.mediaPercent);
    SendMessageW(Ctl(IDC_LANGUAGE), CB_SETCURSEL, LanguageIndex(s.language), 0);
    SendMessageW(Ctl(IDC_MEDIA), CB_SETCURSEL, static_cast<WPARAM>(s.media), 0);
    SendMessageW(Ctl(IDC_MUSIC), CB_SETCURSEL, static_cast<WPARAM>(s.adMusic), 0);
    SendMessageW(Ctl(IDC_MUSIC_VOLUME), TBM_SETPOS, TRUE, s.adMusicVolume);
    UpdateMusicPath();
    UpdateSliderEnabled(s);
    UpdatePercentLabels();
    w.loading = false;
}

void RefreshTheme() {
    RefreshThemeCache();
    ApplyTitleBarTheme(w.hwnd);
    COLORREF caption = IsHighContrast() ? kDefaultCaptionColor : ThemeBackground();
    DwmSetWindowAttribute(w.hwnd, kCaptionColor, &caption, sizeof(caption));
    if (w.bg) DeleteObject(w.bg);
    if (w.card) DeleteObject(w.card);
    w.bg = CreateSolidBrush(ThemeBackground());
    w.card = CreateSolidBrush(ThemeCard());
    for (const ComboDef& def : kCombos) ApplyControlTheme(Ctl(def.id), L"DarkMode_CFD");
    SetComboHeights();
    if (w.tip) ApplyControlTheme(w.tip, L"DarkMode_Explorer");
    for (const SliderDef& slider : kSliders) ApplyControlTheme(Ctl(slider.track), L"DarkMode_Explorer");
    RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void DisarmReset() {
    if (!w.resetArmed) return;
    w.resetArmed = false;
    if (!w.hwnd) return;
    KillTimer(w.hwnd, kResetTimer);
    SetText(IDC_RESET, Str(StrId::ResetButton));
    InvalidateRect(Ctl(IDC_RESET), nullptr, FALSE);
}

// The first click arms the button, a second one within a few seconds resets.
void OnReset() {
    if (!w.resetArmed) {
        w.resetArmed = true;
        SetText(IDC_RESET, Str(StrId::ResetConfirm));
        InvalidateRect(Ctl(IDC_RESET), nullptr, FALSE);
        SetTimer(w.hwnd, kResetTimer, kResetArmMs, nullptr);
        return;
    }
    DisarmReset();
    if (!SetAutostart(false)) MessageBoxW(w.hwnd, Str(StrId::ErrAutostart), L"AdMutify", MB_OK | MB_ICONWARNING);
    // Exit from the tray menu while the message was open.
    if (!w.hwnd) return;
    CommitSettings(Settings{}, true);
    if (!w.hwnd) return;
    ApplyTexts();
    LoadFromSettings();
    Layout(Placement::KeepFit);
}

// True when the path is what the choice needs: an existing file for File, an existing folder otherwise.
bool MusicPathFits(AdMusic mode, const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    return ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) == MusicIsFolder(mode);
}

// The Windows file or folder picker, opened at the current choice (or the Music folder). A folder without playable
// files is refused with a note. Returns the chosen path, empty when cancelled.
std::wstring PickMusicPath(AdMusic mode, const std::wstring& current) {
    const bool folder = MusicIsFolder(mode);
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return {};
    w.picker = dlg;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST);
    dlg->SetOptions(opts);
    dlg->SetTitle(Str(folder ? StrId::MusicPickFolderTitle : StrId::MusicPickFileTitle));
    if (!folder) {
        const std::wstring spec = MusicFilterSpec();
        const COMDLG_FILTERSPEC types[] = {{Str(StrId::MusicFilterName), spec.c_str()}};
        dlg->SetFileTypes(static_cast<UINT>(std::size(types)), types);
    }
    // Start where the current choice is: its folder for a file, the folder itself for a folder.
    std::wstring start = current;
    const DWORD startAttr = start.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(start.c_str());
    if (!start.empty() && (startAttr == INVALID_FILE_ATTRIBUTES || !(startAttr & FILE_ATTRIBUTE_DIRECTORY))) {
        const size_t slash = start.find_last_of(L"\\/");
        start = slash == std::wstring::npos ? std::wstring() : start.substr(0, slash);
    }
    IShellItem* item = nullptr;
    if (!start.empty() && GetFileAttributesW(start.c_str()) != INVALID_FILE_ATTRIBUTES &&
        SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dlg->SetFolder(item);
        item->Release();
    } else if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Music, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&item)))) {
        dlg->SetFolder(item);
        item->Release();
    }
    std::wstring result;
    for (;;) {
        if (w.pickerCancelled || FAILED(dlg->Show(w.hwnd)) || w.pickerCancelled) break;
        IShellItem* chosen = nullptr;
        PWSTR path = nullptr;
        if (SUCCEEDED(dlg->GetResult(&chosen)) && SUCCEEDED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
            result = path;
        CoTaskMemFree(path);
        if (chosen) chosen->Release();
        // A huge folder tree without music is not walked to its end on the UI thread: past the folder limit the
        // choice is accepted and the playback scan in the background decides.
        bool tooLarge = false;
        if (!folder || result.empty() || !ScanMusicFolder(result, 1, kPickerScanFolders, &tooLarge).empty() || tooLarge)
            break;
        const std::wstring text =
            FormatText(Str(StrId::ErrMusicEmpty), MusicTypeList(ResolveLanguage(CurrentSettings().language)).c_str());
        MessageBoxW(w.hwnd, text.c_str(), L"AdMutify", MB_OK | MB_ICONWARNING);
        result.clear();
    }
    w.picker = nullptr;
    dlg->Release();
    if (w.pickerCancelled) {
        result.clear();
        w.pickerCancelled = false;
        // The exit that cancelled the picker goes on now that COM is no longer in use here.
        if (w.closeAfterPicker) PostMessageW(std::exchange(w.closeAfterPicker, nullptr), WM_CLOSE, 0, 0);
    }
    return result;
}

// The mode radio that is checked. Focusing an unchecked auto radio button makes it send BN_CLICKED, which
// would choose that mode.
HWND CheckedModeRadio() {
    const Mode m = CurrentSettings().mode;
    return Ctl(m == Mode::Lower ? IDC_MODE_LOWER : m == Mode::Music ? IDC_MODE_MUSIC : IDC_MODE_MUTE);
}

// Swaps the ad choices and the Premium hint after a plan change. The swap may hide the control that had the
// keyboard focus (an ad choice, or the Show settings button); keys must not reach a hidden control.
void ApplyPlanLayout() {
    Layout(Placement::KeepFit);
    HWND focus = GetFocus();
    if (focus && IsChild(w.hwnd, focus) && !IsWindowVisible(focus))
        SetFocus(IsWindowVisible(Ctl(IDC_PREMIUM_SHOW)) ? Ctl(IDC_PREMIUM_SHOW) : CheckedModeRadio());
}

// Where the focus goes when the window gets it back; null before any control had it.
HWND FocusTarget() {
    HWND h = w.lastFocus;
    if (!h) return nullptr;
    const int id = GetDlgCtrlID(h);
    if (id == IDC_HIDETRAY && !IsWindowEnabled(h)) return Ctl(IDC_AUTOSTART);
    if (id == IDC_MODE_MUTE || id == IDC_MODE_LOWER || id == IDC_MODE_MUSIC) h = CheckedModeRadio();
    return IsWindowVisible(h) && IsWindowEnabled(h) ? h : Ctl(IDC_ENABLED);
}

void OnCommand(int id, int code) {
    if (w.loading) return;
    Settings s = CurrentSettings();
    switch (id) {
        case IDC_AUTOSTART:
            if (code == BN_CLICKED) {
                bool want = SendMessageW(Ctl(id), BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (!SetAutostart(want)) MessageBoxW(w.hwnd, Str(StrId::ErrAutostart), L"AdMutify", MB_OK | MB_ICONWARNING);
                if (w.hwnd) LoadAutostart();
            }
            break;
        case IDC_ENABLED:
            if (code == BN_CLICKED) {
                s.enabled = !s.enabled;
                CommitSettings(s);
                if (!w.hwnd) return;
                UpdateStatusText();
            }
            break;
        case IDC_HIDETRAY:
            if (code == BN_CLICKED) {
                s.hideTray = SendMessageW(Ctl(id), BM_GETCHECK, 0, 0) == BST_CHECKED;
                CommitSettings(s);
            }
            break;
        case IDC_MODE_MUTE:
        case IDC_MODE_LOWER:
            if (code == BN_CLICKED) {
                s.mode = id == IDC_MODE_LOWER ? Mode::Lower : Mode::Mute;
                UpdateSliderEnabled(s);
                CommitSettings(s);
                if (!w.hwnd) return;
                Layout(Placement::KeepFit);
            }
            break;
        case IDC_MODE_MUSIC:
            if (code == BN_CLICKED) {
                // Only switches the mode; the source rows below pick the file or folder. Without one an ad stays
                // muted in silence.
                s.mode = Mode::Music;
                UpdateSliderEnabled(s);
                CommitSettings(s);
                if (!w.hwnd) return;
                UpdateMusicPath();
                Layout(Placement::KeepFit);
            }
            break;
        case IDC_LANGUAGE:
            if (code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0));
                s.language = LanguageAt(sel);
                CommitSettings(s);
                if (!w.hwnd) return;
                ApplyTexts();
                Layout(Placement::KeepFit);
            }
            break;
        case IDC_MEDIA:
            if (code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0));
                s.media = sel > 0 && sel < static_cast<int>(ComboFor(id)->count) ? static_cast<MediaMode>(sel) : MediaMode::Off;
                UpdateSliderEnabled(s);
                CommitSettings(s);
                if (!w.hwnd) return;
                Layout(Placement::KeepFit);
            }
            break;
        case IDC_MUSIC:
            if (code == CBN_SELCHANGE) {
                const int sel = static_cast<int>(SendMessageW(Ctl(id), CB_GETCURSEL, 0, 0));
                const AdMusic want = sel >= 0 && sel < static_cast<int>(ComboFor(id)->count) ? static_cast<AdMusic>(sel) : AdMusic::Shuffle;
                std::wstring path = s.adMusicPath;
                // A source without a fitting file or folder asks for one first; cancelling keeps the old source.
                if (!MusicPathFits(want, path)) path = PickMusicPath(want, path);
                if (path.empty()) {
                    SendMessageW(Ctl(id), CB_SETCURSEL, static_cast<WPARAM>(CurrentSettings().adMusic), 0);
                    break;
                }
                // The picker waits for the user; the tray menu may have changed other settings meanwhile.
                Settings now = CurrentSettings();
                now.adMusic = want;
                now.adMusicPath = path;
                CommitSettings(now);
                if (!w.hwnd) return;
                UpdateMusicPath();
            }
            break;
        case IDC_PREMIUM_SHOW:
            if (code == BN_CLICKED) {
                w.premiumExpanded = true;
                Layout(Placement::KeepFit);
                SetFocus(CheckedModeRadio());
            }
            break;
        case IDC_MUSIC_PICK:
            if (code == BN_CLICKED) {
                std::wstring path = PickMusicPath(s.adMusic, s.adMusicPath);
                if (path.empty()) break;
                Settings now = CurrentSettings();
                now.adMusicPath = path;
                CommitSettings(now);
                if (!w.hwnd) return;
                UpdateMusicPath();
            }
            break;
        case IDC_RESET:
            if (code == BN_CLICKED) OnReset();
            break;
        case IDC_CLOSE:
        case IDCANCEL:
        case IDOK: DestroyWindow(w.hwnd); break;
        default: break;
    }
}

void OnScroll(HWND from, int code) {
    if (w.loading) return;
    const SliderDef* slider = nullptr;
    for (const SliderDef& candidate : kSliders)
        if (from == Ctl(candidate.track)) slider = &candidate;
    if (!slider) return;
    int pos = static_cast<int>(SendMessageW(from, TBM_GETPOS, 0, 0));
    int snapped = slider->field == &Settings::adMusicVolume ? ClampVolumePercent(pos) : ClampLowerPercent(pos);
    if (snapped != pos) SendMessageW(from, TBM_SETPOS, TRUE, snapped);
    UpdatePercentLabels();
    // While the thumb is dragged only the label follows; saving and changing the volume wait for the release.
    if (code == TB_THUMBTRACK) return;
    Settings s = CurrentSettings();
    if (s.*slider->field != snapped) {
        s.*slider->field = snapped;
        CommitSettings(s);
    }
}

// Owner-drawn buttons get hover tracking, and Enter activates the focused one instead of the default button.
LRESULT CALLBACK FlatButtonProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_TIMER:
            if (wParam != kToggleTimer) break;
            if (IsIconic(w.hwnd) || GetTickCount64() - w.toggleStart >= kToggleMs) {
                w.toggleStart = 0;
                KillTimer(h, kToggleTimer);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            if (w.hotId != GetDlgCtrlID(h)) {
                w.hotId = GetDlgCtrlID(h);
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            if (w.hotId == GetDlgCtrlID(h)) w.hotId = 0;
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_LBUTTONDBLCLK:
            // Two quick clicks are two clicks, except on reset, where they would confirm it unseen.
            if (GetDlgCtrlID(h) != IDC_RESET) msg = WM_LBUTTONDOWN;
            break;
        case WM_KILLFOCUS:
            if (GetDlgCtrlID(h) == IDC_RESET) DisarmReset();
            break;
        case WM_GETDLGCODE:
            if (lParam) {
                const MSG* m = reinterpret_cast<const MSG*>(lParam);
                if (m->message == WM_KEYDOWN && m->wParam == VK_RETURN) return DefSubclassProc(h, msg, wParam, lParam) | DLGC_WANTMESSAGE;
            }
            break;
        case WM_KEYDOWN:
            if (wParam == VK_RETURN) {
                // Bit 30 = key was already down: a held Enter must not click again (it would confirm the reset arm).
                if ((lParam & 0x40000000) == 0)
                    SendMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), reinterpret_cast<LPARAM>(h));
                return 0;
            }
            break;
        default: break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

// The choices of a box open as a menu in the tray menu style: it appears at once, has rounded corners
// on Windows 11 and matches the rest of the app, unlike the sliding system list.
void ShowComboMenu(HWND combo) {
    const int id = GetDlgCtrlID(combo);
    const ComboDef* def = ComboFor(id);
    if (w.menuOpenId || !def) return;
    RECT rc;
    GetWindowRect(combo, &rc);
    const wchar_t* items[kComboMaxItems];
    for (size_t i = 0; i < def->count; ++i) items[i] = ComboItemText(*def, i);
    const int sel = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    const int count = static_cast<int>(def->count);
    HMENU menu = BuildChoiceMenu(items, count, sel, rc.right - rc.left, w.dpi);
    w.menuOpenId = id;
    InvalidateRect(combo, nullptr, FALSE);
    UINT cmd = TrackTrayMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, rc.left,
                             rc.bottom + Scale(4), w.hwnd);
    DestroyTrayMenu(menu);
    w.menuOpenId = 0;
    if (!w.hwnd) return;
    POINT cursor;
    // Closed with Esc there is no click to swallow.
    const bool byKey = GetKeyState(VK_ESCAPE) < 0;
    if (cmd == 0 && !byKey && GetCursorPos(&cursor) && PtInRect(&rc, cursor)) {
        MSG pending;
        while (PeekMessageW(&pending, combo, WM_LBUTTONDOWN, WM_LBUTTONDBLCLK, PM_REMOVE)) {
        }
        w.ignoreClickUntil = GetTickCount64() + 400;
        w.ignoreClickId = id;
    }
    InvalidateRect(combo, nullptr, FALSE);
    const int chosen = static_cast<int>(cmd) - 1;
    if (chosen < 0 || chosen >= count || chosen == sel) return;
    SendMessageW(combo, CB_SETCURSEL, chosen, 0);
    // The new choice shows at once, not only after the settings are saved.
    UpdateWindow(combo);
    SendMessageW(w.hwnd, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}

// A closed choice box is drawn as a rounded field.
// Inner layout of a closed choice box: text padding on both sides and the chevron with its gap to the text.
int ComboPadX() { return Scale(11); }
int ComboChevronW() { return Scale(10); }
int ComboChevronGap() { return Scale(6); }
// Width a box needs beyond its text.
int ComboChrome() { return 2 * ComboPadX() + ComboChevronW() + ComboChevronGap(); }

void PaintCombo(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillRect(dc, &rc, w.card);
    const bool enabled = IsWindowEnabled(h) != FALSE;
    const bool dropped = w.menuOpenId == GetDlgCtrlID(h);
    const bool hot = w.hotId == GetDlgCtrlID(h);
    COLORREF fill = dropped ? ThemeControlPressed() : (hot ? ThemeControlHot() : ThemeControl());
    const float radius = static_cast<float>(Scale(5));
    FillRounded(dc, rc, radius, fill, ThemeControlBorder());
    const bool focus = GetFocus() == h && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    if (focus) StrokeRounded(dc, rc, radius, ThemeText(), static_cast<float>(Scale(2)));

    const int padX = ComboPadX();
    const int chevW = ComboChevronW();
    wchar_t text[256] = L"";
    int sel = static_cast<int>(SendMessageW(h, CB_GETCURSEL, 0, 0));
    if (sel >= 0 && SendMessageW(h, CB_GETLBTEXTLEN, sel, 0) < static_cast<LRESULT>(std::size(text)))
        SendMessageW(h, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(text));
    HGDIOBJ oldFont = SelectObject(dc, w.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, enabled ? ThemeText() : ThemeDisabledText());
    RECT tr{rc.left + padX, rc.top, rc.right - padX - chevW - ComboChevronGap(), rc.bottom};
    DrawTextW(dc, text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);

    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen pen(ToColor(enabled ? ThemeDisabledText() : ThemeControlBorder()), static_cast<float>(Scale(1)) * 1.3f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        const float cx = static_cast<float>(rc.right - padX - chevW / 2);
        const float cy = static_cast<float>(rc.top + rc.bottom) / 2.0f;
        const float half = chevW / 2.0f;
        const float drop = half / 2.0f;
        Gdiplus::PointF pts[3] = {{cx - half, cy - drop}, {cx, cy + drop}, {cx + half, cy - drop}};
        g.DrawLines(&pen, pts, 3);
    }

    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Lets the system box handle a message without drawing: on a new choice or focus it paints its own look (a blue
// selection) straight to the screen, which would flash before PaintCombo covers it.
LRESULT ComboQuietly(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    const bool shown = (GetWindowLongPtrW(h, GWL_STYLE) & WS_VISIBLE) != 0;
    if (shown) DefWindowProcW(h, WM_SETREDRAW, FALSE, 0);
    const LRESULT r = DefSubclassProc(h, msg, wParam, lParam);
    if (shown) DefWindowProcW(h, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(h, nullptr, FALSE);
    return r;
}

LRESULT CALLBACK ComboProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            SetFocus(h);
            // Only the box that just closed its menu swallows the click; another box opens normally.
            if (GetTickCount64() < w.ignoreClickUntil && GetDlgCtrlID(h) == w.ignoreClickId) {
                w.ignoreClickUntil = 0;
                return 0;
            }
            ShowComboMenu(h);
            return 0;
        case WM_KEYDOWN:
            // The arrow and paging keys would step the selection one by one, and every step is a choice (a file
            // picker, a language switch): they open the menu instead, like F4.
            switch (wParam) {
                case VK_F4:
                case VK_UP:
                case VK_DOWN:
                case VK_HOME:
                case VK_END:
                case VK_PRIOR:
                case VK_NEXT: ShowComboMenu(h); return 0;
                default: break;
            }
            break;
        case WM_CHAR:
        case WM_MOUSEWHEEL:
            // Typing a letter or turning the wheel would also step the selection.
            return 0;
        case WM_SYSKEYDOWN:
            if (wParam == VK_DOWN || wParam == VK_UP) {
                ShowComboMenu(h);
                return 0;
            }
            break;
        case CB_SHOWDROPDOWN:
            // Accessibility clients expand the box this way; open the menu once this call has returned.
            if (wParam) PostMessageW(h, kMsgOpenCombo, 0, 0);
            return TRUE;
        case kMsgOpenCombo: ShowComboMenu(h); return 0;
        case WM_WINDOWPOSCHANGED:
        case WM_SETFONT:
        case WM_THEMECHANGED: {
            const LRESULT r = DefSubclassProc(h, msg, wParam, lParam);
            const int want = static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(h, kComboHeightProp)));
            if (want > 0 && SendMessageW(h, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0) != want)
                SendMessageW(h, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), want);
            return r;
        }
        case WM_NCDESTROY: RemovePropW(h, kComboHeightProp); break;
        default: break;
    }
    if (IsHighContrast()) return DefSubclassProc(h, msg, wParam, lParam);
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = wParam ? reinterpret_cast<HDC>(wParam) : BeginPaint(h, &ps);
            PaintCombo(h, dc);
            if (!wParam) EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEMOVE:
            if (w.hotId != GetDlgCtrlID(h)) {
                w.hotId = GetDlgCtrlID(h);
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            if (w.hotId == GetDlgCtrlID(h)) w.hotId = 0;
            InvalidateRect(h, nullptr, FALSE);
            break;
        case CB_SETCURSEL:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case WM_UPDATEUISTATE: return ComboQuietly(h, msg, wParam, lParam);
        default: break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Check box and radio button in the Windows 11 look: accent fill with a mark in the accent text colour while checked,
// outlined box while unchecked.
void DrawCheckMark(HDC dc, const RECT& box, bool radio, bool checked, bool disabled, bool hot, bool pressed) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float s = static_cast<float>((std::min)(box.right - box.left, box.bottom - box.top));
    const float bw = static_cast<float>((std::max)(1, Scale(1)));
    const Gdiplus::RectF r(box.left + bw / 2, box.top + bw / 2, s - bw, s - bw);
    Gdiplus::GraphicsPath shape;
    if (radio) shape.AddEllipse(r);
    else RoundedPath(shape, r, s * 0.2f);
    if (checked) {
        const COLORREF fill = disabled ? ThemeDisabledText()
                                       : (pressed ? ThemeAccentPressed() : (hot ? ThemeAccentHot() : ThemeAccent()));
        const COLORREF mark = disabled ? ThemeCard() : ThemeAccentText();
        Gdiplus::SolidBrush brush(ToColor(fill));
        g.FillPath(&brush, &shape);
        if (radio) {
            const float d = s * (pressed ? 0.36f : (hot ? 0.52f : 0.44f));
            Gdiplus::SolidBrush dot(ToColor(mark));
            g.FillEllipse(&dot, box.left + (s - d) / 2, box.top + (s - d) / 2, d, d);
        } else {
            Gdiplus::Pen pen(ToColor(mark), s * 0.11f);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            const Gdiplus::PointF pts[3] = {{box.left + s * 0.27f, box.top + s * 0.52f},
                                            {box.left + s * 0.43f, box.top + s * 0.68f},
                                            {box.left + s * 0.74f, box.top + s * 0.35f}};
            g.DrawLines(&pen, pts, 3);
        }
    } else {
        const COLORREF fill = pressed ? ThemeControlPressed() : (hot ? ThemeControlHot() : ThemeControl());
        Gdiplus::SolidBrush brush(ToColor(fill));
        g.FillPath(&brush, &shape);
        Gdiplus::Pen pen(ToColor(ThemeDisabledText()), bw);
        g.DrawPath(&pen, &shape);
    }
}

// Slider in the Windows 11 look: thin track, the part left of the thumb in the accent colour, round thumb with an
// accent dot. The trackbar keeps its own input handling; only the painting is replaced (not in high contrast).
struct SliderGeometry {
    float d;              // drawn thumb diameter
    float left, right;    // ends of the drawn track
    float x, y;           // drawn thumb centre
    POINT real;           // centre of the trackbar's own (narrower, top-aligned) thumb
};

SliderGeometry SliderGeometryOf(HWND h) {
    RECT rc;
    GetClientRect(h, &rc);
    SliderGeometry g{};
    g.d = static_cast<float>((std::min)(Scale(20), static_cast<int>(rc.bottom) - Scale(6)));
    RECT channel{};
    SendMessageW(h, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
    RECT thumb{};
    SendMessageW(h, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
    g.left = (std::max)(static_cast<float>(channel.left), g.d / 2 + Scale(1));
    g.right = (std::min)(static_cast<float>(channel.right), rc.right - g.d / 2 - Scale(1));
    g.real = {(thumb.left + thumb.right) / 2, (thumb.top + thumb.bottom) / 2};
    // The drawn thumb sits where the real one is, only clamped so the circle stays inside the control.
    g.x = (std::clamp)(static_cast<float>(g.real.x), g.left, g.right);
    g.y = rc.bottom / 2.0f;
    return g;
}

// A press on the drawn thumb is moved onto the real thumb, and the moves of that drag by the same offset, so the
// whole circle grabs the thumb and the thumb then follows the mouse without a jump.
POINT g_sliderDragShift{};

LPARAM ShiftPoint(LPARAM lParam, POINT shift) {
    return MAKELPARAM(GET_X_LPARAM(lParam) + shift.x, GET_Y_LPARAM(lParam) + shift.y);
}

void PaintSlider(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    const int cx = rc.right;
    const int cy = rc.bottom;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, cx, cy);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillRect(dc, &rc, w.card);
    const bool disabled = !IsWindowEnabled(h);
    const bool pressed = GetCapture() == h;
    const bool hot = w.hotId == GetDlgCtrlID(h);
    const SliderGeometry geo = SliderGeometryOf(h);
    const float d = geo.d;
    const float left = geo.left;
    const float right = geo.right;
    const float mid = geo.y;
    const float x = geo.x;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float t = static_cast<float>((std::max)(2, Scale(4)));
        const COLORREF accent = disabled ? ThemeDisabledText() : ThemeAccent();
        Gdiplus::GraphicsPath rest;
        RoundedPath(rest, Gdiplus::RectF(left, mid - t / 2, right - left, t), t / 2);
        Gdiplus::SolidBrush restBrush(ToColor(BlendColor(ThemeDisabledText(), ThemeCard(), 35)));
        g.FillPath(&restBrush, &rest);
        if (x > left) {
            Gdiplus::GraphicsPath done;
            RoundedPath(done, Gdiplus::RectF(left, mid - t / 2, x - left, t), t / 2);
            Gdiplus::SolidBrush doneBrush(ToColor(accent));
            g.FillPath(&doneBrush, &done);
        }
        const float bw = static_cast<float>((std::max)(1, Scale(1)));
        Gdiplus::SolidBrush outer(ToColor(ThemeControl()));
        g.FillEllipse(&outer, x - d / 2, mid - d / 2, d, d);
        Gdiplus::Pen ring(ToColor(ThemeControlBorder()), bw);
        g.DrawEllipse(&ring, x - d / 2 + bw / 2, mid - d / 2 + bw / 2, d - bw, d - bw);
        const float inner = d * (pressed ? 0.4f : (hot ? 0.6f : 0.5f));
        Gdiplus::SolidBrush dot(ToColor(accent));
        g.FillEllipse(&dot, x - inner / 2, mid - inner / 2, inner, inner);
        if (GetFocus() == h && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
            const float f = d + Scale(4);
            Gdiplus::Pen focus(ToColor(ThemeText()), static_cast<float>((std::max)(1, Scale(2))) * 0.75f);
            g.DrawEllipse(&focus, x - f / 2, mid - f / 2, f, f);
        }
    }
    BitBlt(target, 0, 0, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

LRESULT CALLBACK SliderProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (IsHighContrast() || msg == TBM_GETPOS || msg == TBM_GETRANGEMIN || msg == TBM_GETRANGEMAX ||
        msg == TBM_GETCHANNELRECT || msg == TBM_GETTHUMBRECT)
        return DefSubclassProc(h, msg, wParam, lParam);
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintSlider(h, dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (w.hotId != GetDlgCtrlID(h)) {
                w.hotId = GetDlgCtrlID(h);
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            if (w.hotId == GetDlgCtrlID(h)) w.hotId = 0;
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_NCDESTROY: RemoveWindowSubclass(h, SliderProc, 2); break;
        default: break;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        const SliderGeometry geo = SliderGeometryOf(h);
        const float dx = GET_X_LPARAM(lParam) - geo.x;
        const float dy = GET_Y_LPARAM(lParam) - geo.y;
        g_sliderDragShift = {};
        if (dx * dx + dy * dy <= geo.d * geo.d / 4)
            g_sliderDragShift = {geo.real.x - static_cast<LONG>(std::lround(geo.x)),
                                 geo.real.y - static_cast<LONG>(std::lround(geo.y))};
        lParam = ShiftPoint(lParam, g_sliderDragShift);
    } else if ((msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) && GetCapture() == h) {
        lParam = ShiftPoint(lParam, g_sliderDragShift);
    }
    // The trackbar repaints only the parts it knows; the own look changes with position, focus and press, so the
    // whole control is repainted after anything that can change one of them.
    const LRESULT before = SendMessageW(h, TBM_GETPOS, 0, 0);
    const LRESULT r = DefSubclassProc(h, msg, wParam, lParam);
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case WM_UPDATEUISTATE:
        case WM_SIZE:
            InvalidateRect(h, nullptr, FALSE);
            break;
        default:
            if (msg != WM_NCDESTROY && msg != WM_DESTROY && IsWindow(h) && SendMessageW(h, TBM_GETPOS, 0, 0) != before)
                InvalidateRect(h, nullptr, FALSE);
            break;
    }
    return r;
}

LRESULT OnCustomDraw(NMCUSTOMDRAW* nm) {
    if (IsHighContrast() || nm->dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    HWND h = nm->hdr.hwndFrom;
    wchar_t cls[16];
    GetClassNameW(h, cls, static_cast<int>(std::size(cls)));
    if (_wcsicmp(cls, L"Button") != 0) return CDRF_DODEFAULT;
    LONG type = GetWindowLongW(h, GWL_STYLE) & BS_TYPEMASK;
    HDC dc = nm->hdc;
    RECT rc = nm->rc;
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(h, WM_GETFONT, 0, 0));
    HGDIOBJ oldFont = SelectObject(dc, font);
    wchar_t text[256];
    GetWindowTextW(h, text, static_cast<int>(std::size(text)));
    const bool disabled = (nm->uItemState & CDIS_DISABLED) != 0;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, disabled ? ThemeDisabledText() : ThemeText());
    LRESULT result = CDRF_DODEFAULT;

    if (type == BS_AUTOCHECKBOX || type == BS_AUTORADIOBUTTON) {
        FillRect(dc, &rc, w.card);
        const bool radio = type == BS_AUTORADIOBUTTON;
        const bool checked = SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const bool pressed = (nm->uItemState & CDIS_SELECTED) != 0;
        const bool hot = (nm->uItemState & CDIS_HOT) != 0;
        // The theme only gives the box size (it follows the DPI); the box itself is drawn in the accent colour.
        SIZE box{Scale(16), Scale(16)};
        if (HTHEME theme = OpenThemeData(h, L"Button")) {
            GetThemePartSize(theme, dc, radio ? BP_RADIOBUTTON : BP_CHECKBOX, radio ? RBS_UNCHECKEDNORMAL : CBS_UNCHECKEDNORMAL,
                             nullptr, TS_DRAW, &box);
            CloseThemeData(theme);
        }
        RECT br{rc.left, rc.top + (rc.bottom - rc.top - box.cy) / 2, rc.left + box.cx, 0};
        br.bottom = br.top + box.cy;
        DrawCheckMark(dc, br, radio, checked, disabled, hot, pressed);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        RECT tr{br.right + tm.tmHeight / 2, rc.top, rc.right, rc.bottom};
        // A label that does not fit on one line wraps; the lines stay vertically centred in the row.
        const UINT wrap = (GetWindowLongW(h, GWL_STYLE) & BS_MULTILINE) ? DT_WORDBREAK : DT_SINGLELINE;
        RECT body = tr;
        DrawTextW(dc, text, -1, &body, wrap | DT_LEFT | DT_NOPREFIX | DT_CALCRECT);
        const int textH = body.bottom - body.top;
        tr.top = rc.top + std::max<LONG>(0, (rc.bottom - rc.top - textH) / 2);
        tr.bottom = tr.top + textH;
        DrawTextW(dc, text, -1, &tr, wrap | DT_LEFT | DT_NOPREFIX);
        if ((nm->uItemState & CDIS_FOCUS) && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
            RECT fr = tr;
            DrawTextW(dc, text, -1, &fr, wrap | DT_LEFT | DT_NOPREFIX | DT_CALCRECT);
            fr.left -= 2;
            fr.right += 2;
            DrawFocusRect(dc, &fr);
        }
        result = CDRF_SKIPDEFAULT;
    }
    SelectObject(dc, oldFont);
    return result;
}

bool ShowFocus(const DRAWITEMSTRUCT* di) { return (di->itemState & ODS_FOCUS) && !(di->itemState & ODS_NOFOCUSRECT); }

// Drawn off screen first: GDI+ output and GDI text on the same window DC can land out of order.
// The close button is the accent button; reset uses the standard button look, red while it waits for the second click.
void DrawButton(const DRAWITEMSTRUCT* di, bool accent) {
    const int cx = di->rcItem.right - di->rcItem.left;
    const int cy = di->rcItem.bottom - di->rcItem.top;
    HDC dc = CreateCompatibleDC(di->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(di->hDC, cx, cy);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    RECT all{0, 0, cx, cy};
    // The pick button sits on a card, the footer buttons on the window background.
    FillRect(dc, &all, di->CtlID == IDC_MUSIC_PICK || di->CtlID == IDC_PREMIUM_SHOW ? w.card : w.bg);
    const bool pressed = (di->itemState & ODS_SELECTED) != 0;
    const bool hot = w.hotId == static_cast<int>(di->CtlID);
    const bool critical = di->CtlID == IDC_RESET && w.resetArmed;
    COLORREF fill;
    COLORREF border;
    if (critical) {
        fill = ThemeCritical();
        border = fill;
    } else if (accent) {
        fill = pressed ? ThemeAccentPressed() : (hot ? ThemeAccentHot() : ThemeAccent());
        border = fill;
    } else {
        fill = pressed ? ThemeControlPressed() : (hot ? ThemeControlHot() : ThemeControl());
        border = ThemeControlBorder();
    }
    const int ring = Scale(3);
    RECT body = all;
    InflateRect(&body, -ring, -ring);
    const float radius = static_cast<float>(Scale(5));
    FillRounded(dc, body, radius, fill, border);
    if (ShowFocus(di)) StrokeRounded(dc, all, radius + ring, ThemeText(), static_cast<float>(Scale(2)));
    HGDIOBJ oldFont = SelectObject(dc, w.font);
    wchar_t text[256];
    GetWindowTextW(di->hwndItem, text, static_cast<int>(std::size(text)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, critical ? ThemeCriticalText() : (accent ? ThemeAccentText() : ThemeText()));
    DrawTextW(dc, text, -1, &body, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    SelectObject(dc, oldFont);
    BitBlt(di->hDC, di->rcItem.left, di->rcItem.top, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// The on/off switch: a pill track (accent fill with a light knob on the right while on, outline with the knob on the
// left while off) and the state word below it. Drawn off screen like the buttons.
// Thumb of the on/off switch inside its track.
Gdiplus::RectF ToggleThumb(const RECT& track, float diameter, const ToggleState& state) {
    const float height = static_cast<float>(track.bottom - track.top);
    const float gap = (height - diameter) / 2;
    const float width = diameter * (1 + state.stretch);
    const float room = track.right - track.left - 2 * gap - width;
    return {track.left + gap + room * state.pos, track.top + gap, width, diameter};
}

void DrawToggle(const DRAWITEMSTRUCT* di) {
    const int cx = di->rcItem.right - di->rcItem.left;
    const int cy = di->rcItem.bottom - di->rcItem.top;
    HDC dc = CreateCompatibleDC(di->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(di->hDC, cx, cy);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    RECT all{0, 0, cx, cy};
    FillRect(dc, &all, w.bg);
    const ToggleState state = ToggleNow();
    const bool pressed = (di->itemState & ODS_SELECTED) != 0;
    const bool hot = w.hotId == static_cast<int>(di->CtlID);
    HDC measure = dc;
    HGDIOBJ oldFont = SelectObject(measure, w.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(measure, &tm);
    const int u = tm.tmHeight;
    const int ring = Scale(4);
    const int trackH = u * 5 / 4;
    const int trackW = trackH * 2 + trackH / 4;
    RECT track{(cx - trackW) / 2, ring, (cx - trackW) / 2 + trackW, ring + trackH};
    const float radius = trackH / 2.0f;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float border = static_cast<float>(Scale(1));
        Gdiplus::RectF r(track.left + border / 2, track.top + border / 2, trackW - border, trackH - border);
        Gdiplus::GraphicsPath path;
        RoundedPath(path, r, radius - border / 2);
        // The colours fade over with the thumb's way.
        const int percentOn = static_cast<int>(std::lround(state.pos * 100));
        const COLORREF onFill = pressed ? ThemeAccentPressed() : (hot ? ThemeAccentHot() : ThemeAccent());
        const COLORREF offFill = pressed ? ThemeControlPressed() : (hot ? ThemeControlHot() : ThemeControl());
        Gdiplus::SolidBrush brush(ToColor(BlendColor(offFill, onFill, percentOn)));
        g.FillPath(&brush, &path);
        if (percentOn < 100) {
            const COLORREF line = ThemeText();
            const BYTE alpha = static_cast<BYTE>(255 * (100 - percentOn) / 100);
            Gdiplus::Pen pen(Gdiplus::Color(alpha, GetRValue(line), GetGValue(line), GetBValue(line)), border);
            g.DrawPath(&pen, &path);
        }
        // The knob grows a little under the mouse, like the Windows switch.
        const float knobD = trackH * (hot && !pressed ? 0.62f : 0.54f);
        Gdiplus::SolidBrush knobBrush(ToColor(BlendColor(ThemeText(), ThemeAccentText(), percentOn)));
        Gdiplus::GraphicsPath knob;
        RoundedPath(knob, ToggleThumb(track, knobD, state), knobD / 2);
        g.FillPath(&knobBrush, &knob);
    }
    if (ShowFocus(di)) {
        RECT focus = track;
        InflateRect(&focus, ring - Scale(1), ring - Scale(1));
        StrokeRounded(dc, focus, radius + ring, ThemeText(), static_cast<float>(Scale(2)));
    }
    wchar_t text[64];
    GetWindowTextW(di->hwndItem, text, static_cast<int>(std::size(text)));
    RECT label{0, track.bottom + ring, cx, cy};
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ThemeText());
    DrawTextW(dc, text, -1, &label, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    SelectObject(measure, oldFont);
    BitBlt(di->hDC, di->rcItem.left, di->rcItem.top, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    FillRect(mem, &rc, w.bg);
    const float radius = static_cast<float>(Scale(8));
    for (const RECT& card : w.cards)
        if (card.bottom > card.top) FillRounded(mem, card, radius, ThemeCard(), ThemeCardBorder());
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

bool OnCard(int id) { return id != IDC_GROUP_ADS && id != IDC_VERSION && id != IDC_ADS_COUNT &&
                                                   id != IDC_ADS_CAPTION && id != IDC_STATUS; }

LRESULT OnCtlColor(HDC dc, HWND ctl) {
    int id = GetDlgCtrlID(ctl);
    COLORREF text = ThemeText();
    if (const SliderDef* slider = SliderFor(id); slider && id != slider->track && !IsWindowEnabled(Ctl(slider->track)))
        text = ThemeDisabledText();
    if (id == IDC_MUSIC_PATH && CurrentSettings().adMusicPath.empty()) text = ThemeDisabledText();
    if (id == IDC_ADS_COUNT) text = IsHighContrast() ? ThemeText() : ThemeAccentOnBackground();
    if (id == IDC_ADS_CAPTION) text = ThemeDisabledText();
    const bool card = OnCard(id);
    SetTextColor(dc, text);
    SetBkColor(dc, card ? ThemeCard() : ThemeBackground());
    return reinterpret_cast<LRESULT>(card ? w.card : w.bg);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            w.hwnd = hwnd;
            w.dpi = GetDpiForWindow(hwnd);
            w.countText.clear();
            w.countFrom.clear();
            w.countRollStart = 0;
            w.toggleOn = CurrentSettings().enabled;
            w.toggleStart = 0;
            Gdiplus::GdiplusStartupInput input;
            Gdiplus::GdiplusStartup(&w.gdiplus, &input, nullptr);
            w.bg = CreateSolidBrush(ThemeBackground());
            w.card = CreateSolidBrush(ThemeCard());
            CreateControls();
            ApplyWindowIcons();
            MakeFonts();
            ApplyTexts();
            LoadFromSettings();
            RefreshTheme();
            Layout(Placement::Center);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: OnPaint(hwnd); return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORDLG: return OnCtlColor(reinterpret_cast<HDC>(wParam), reinterpret_cast<HWND>(lParam));
        case WM_NOTIFY: {
            auto* hdr = reinterpret_cast<NMHDR*>(lParam);
            if (hdr->code == NM_CUSTOMDRAW) return OnCustomDraw(reinterpret_cast<NMCUSTOMDRAW*>(lParam));
            break;
        }
        case WM_DRAWITEM: {
            auto* di = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (TrayMenuDraw(di)) return TRUE;
            if (di->CtlID == IDC_ENABLED) {
                DrawToggle(di);
                return TRUE;
            }
            if (di->CtlID == IDC_RESET || di->CtlID == IDC_CLOSE || di->CtlID == IDC_MUSIC_PICK ||
                di->CtlID == IDC_PREMIUM_SHOW) {
                DrawButton(di, di->CtlID == IDC_CLOSE);
                return TRUE;
            }
            break;
        }
        case WM_MEASUREITEM:
            if (TrayMenuMeasure(reinterpret_cast<MEASUREITEMSTRUCT*>(lParam))) return TRUE;
            break;
        case WM_COMMAND: OnCommand(LOWORD(wParam), HIWORD(wParam)); return 0;
        case WM_HSCROLL: OnScroll(reinterpret_cast<HWND>(lParam), LOWORD(wParam)); return 0;
        case DM_GETDEFID: return MAKELRESULT(IDC_CLOSE, DC_HASDEFID);
        case WM_GETDPISCALEDSIZE: {
            auto* size = reinterpret_cast<SIZE*>(lParam);
            *size = MeasureForDpi(static_cast<UINT>(wParam));
            return TRUE;
        }
        case WM_DPICHANGED: {
            w.dpi = HIWORD(wParam);
            const RECT* r = reinterpret_cast<const RECT*>(lParam);
            // One visible step: no frame shows the new size with the old fonts. The suggested size already is the
            // final one (WM_GETDPISCALEDSIZE), so Layout keeps it.
            // A tooltip that is showing keeps the size of the old scaling; it reopens on the next hover.
            if (w.tip) SendMessageW(w.tip, TTM_POP, 0, 0);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
            ApplyWindowIcons();
            MakeFonts();
            Layout(Placement::Keep);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (wParam == SPI_SETHIGHCONTRAST || IsColorSetChange(lParam))
                RefreshTheme();
            else if (wParam == SPI_SETNONCLIENTMETRICS) {
                // Text size or system font changed.
                MakeFonts();
                InvalidateAll();
                Layout(Placement::KeepFit);
            }
            return 0;
        case WM_THEMECHANGED:
            MakeFonts();
            InvalidateAll();
            Layout(Placement::KeepFit);
            return 0;
        case WM_SYSCOLORCHANGE:
        case WM_DWMCOLORIZATIONCOLORCHANGED: RefreshTheme(); return 0;
        case WM_SIZE:
            if (wParam == SIZE_RESTORED && (w.layoutStale || SpotifyPremium() != w.premiumShown)) {
                w.layoutStale = false;
                ApplyPlanLayout();
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                DisarmReset();
                HWND focus = GetFocus();
                if (focus && IsChild(hwnd, focus)) w.lastFocus = focus;
            } else {
                // Task Manager may have switched the startup entry while the window was in the background.
                LoadAutostart();
            }
            break;
        case WM_SETFOCUS:
            // Coming back puts the focus on the window itself: pass it on to the control that had it, or keys go nowhere.
            if (HWND target = FocusTarget()) SetFocus(target);
            return 0;
        case WM_TIMER:
            if (wParam == kResetTimer) DisarmReset();
            return 0;
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kResetTimer);
            w.resetArmed = false;
            w.premiumExpanded = false;
            w.tip = nullptr;
            w.hwnd = nullptr;
            w.lastFocus = nullptr;
            w.layoutStale = false;
            w.hotId = 0;
            return 0;
        case WM_NCDESTROY:
            // Fonts, brushes and icons go last, after the child windows that still use them are gone.
            if (w.iconSmall) DestroyIcon(w.iconSmall);
            if (w.iconBig) DestroyIcon(w.iconBig);
            w.iconSmall = nullptr;
            w.iconBig = nullptr;
            if (w.font) DeleteObject(w.font);
            if (w.headFont) DeleteObject(w.headFont);
            if (w.bigFont) DeleteObject(w.bigFont);
            if (w.bg) DeleteObject(w.bg);
            if (w.card) DeleteObject(w.card);
            w.font = w.headFont = w.bigFont = nullptr;
            w.bg = w.card = nullptr;
            if (w.gdiplus) Gdiplus::GdiplusShutdown(w.gdiplus);
            w.gdiplus = 0;
            break;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

HWND SettingsWindowHandle() { return w.hwnd; }

#ifdef ADMUTIFY_REVIEW
void SettingsWindowTogglePosition(float* pos, float* stretch) {
    const ToggleState now = ToggleNow();
    *pos = now.pos;
    *stretch = now.stretch;
}
#endif

void SettingsWindowUpdateCounter() {
    if (w.hwnd) UpdateCounterText(true);
}

bool SettingsWindowCancelPicker(HWND closeAfter) {
    if (!w.picker) return false;
    w.pickerCancelled = true;
    w.closeAfterPicker = closeAfter;
    // Close only works from inside the dialog's own callbacks; a Cancel command to its window works from anywhere.
    IOleWindow* ole = nullptr;
    HWND dialog = nullptr;
    if (SUCCEEDED(w.picker->QueryInterface(IID_PPV_ARGS(&ole)))) {
        if (FAILED(ole->GetWindow(&dialog))) dialog = nullptr;
        ole->Release();
    }
    if (dialog) PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    else w.picker->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));
    return true;
}

void SettingsWindowReload() {
    if (!w.hwnd) return;
    ApplyTexts();
    LoadFromSettings();
    Layout(Placement::KeepFit);
}

void SettingsWindowUpdateStatus() {
    if (!w.hwnd) return;
    UpdateStatusText();
    // A plan change swaps the ad choices and the Premium hint.
    // A minimized window is laid out when it is restored (WM_SIZE): its rectangle is the parking spot now.
    if (SpotifyPremium() != w.premiumShown && !IsIconic(w.hwnd)) ApplyPlanLayout();
    // The tray menu can hide the icon while the window is open.
    SendMessageW(Ctl(IDC_HIDETRAY), BM_SETCHECK, CurrentSettings().hideTray ? BST_CHECKED : BST_UNCHECKED, 0);
}

void OpenSettingsWindow() {
    if (w.hwnd) {
        if (IsIconic(w.hwnd)) ShowWindow(w.hwnd, SW_RESTORE);
        // An open message or picker keeps the focus: the window behind it takes no input.
        SetForegroundWindow(GetLastActivePopup(w.hwnd));
        return;
    }
    if (!w.classRegistered) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(kAppIconId));
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        w.classRegistered = true;
    }
    // Created on the monitor of the mouse pointer so the window starts with that monitor's DPI.
    POINT pt{};
    GetCursorPos(&pt);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    int cx = (mi.rcWork.left + mi.rcWork.right) / 2;
    int cy = (mi.rcWork.top + mi.rcWork.bottom) / 2;
    HWND hwnd = CreateWindowExW(0, kClassName, L"", WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, cx, cy, 100, 100,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOW);
    // The first call of a process follows how it was started: launched hidden, the window would stay invisible.
    if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}

bool SettingsWindowPreTranslate(MSG* msg) {
    if (!w.hwnd) return false;
    // A key still held from the choice in an open list must not go on to close the window.
    if (msg->message == WM_KEYDOWN && (msg->wParam == VK_RETURN || msg->wParam == VK_ESCAPE) && (HIWORD(msg->lParam) & KF_REPEAT) &&
        (msg->hwnd == w.hwnd || IsChild(w.hwnd, msg->hwnd)))
        return true;
    // Esc ends the confirm state first and leaves the window open.
    if (w.resetArmed && msg->message == WM_KEYDOWN && msg->wParam == VK_ESCAPE && (msg->hwnd == w.hwnd || IsChild(w.hwnd, msg->hwnd))) {
        DisarmReset();
        return true;
    }
    return IsDialogMessageW(w.hwnd, msg);
}

void SettingsWindowArmReset() {
    if (w.hwnd && !w.resetArmed) OnReset();
}
