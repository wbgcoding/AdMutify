#include "settings_ui.h"

#include <dwmapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <cstdio>
#include <utility>
#include <vector>

#include "accessible.h"
#include "ad_music.h"
#include "app.h"
#include "autostart.h"
#include "stats.h"
#include "theme.h"
#include "tray.h"
#include "util.h"
#include "version.h"

namespace settings_ui {

constexpr wchar_t kClassName[] = L"AdMutify.Settings";
constexpr UINT_PTR kResetTimer = 1;
constexpr UINT kResetArmMs = 4000;
// Folders the music picker looks through for a music file before it accepts the choice unchecked.
constexpr size_t kPickerScanFolders = 2000;
constexpr DWORD kCaptionColor = 35;
constexpr COLORREF kDefaultCaptionColor = 0xFFFFFFFF;

Win w;

static int LanguageIndex(Language language) {
    for (int i = 0; i < kLanguageCount; ++i)
        if (kLanguageMenuOrder[i] == language) return i;
    return 0;
}

static Language LanguageAt(int index) {
    return index >= 0 && index < kLanguageCount ? kLanguageMenuOrder[index] : Language::System;
}

const wchar_t* ComboItemText(const ComboDef& def, size_t i) {
    if (def.id == IDC_LANGUAGE) return i == 0 ? Str(StrId::LangSystem) : LanguageNativeName(LanguageAt(static_cast<int>(i)));
    return Str(def.items[i]);
}

const ComboDef* ComboFor(int id) {
    for (const ComboDef& c : kCombos)
        if (c.id == id) return &c;
    return nullptr;
}

// Fills the box from its definition, keeping the selection (texts change with the language).
static void FillCombo(const ComboDef& def) {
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

// A greyed control gets no mouse input, Windows sends it to the window below: "Without tray icon" shows its hint through
// this second tool on its area (kept in place by Layout).
static TTTOOLINFOW DisabledHideTrayTip() {
    TTTOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_SUBCLASS;
    ti.hwnd = w.hwnd;
    ti.uId = IDC_HIDETRAY;
    ti.lpszText = const_cast<wchar_t*>(Str(StrId::OptHideTrayHint));
    return ti;
}

void PlaceDisabledTip() {
    if (!w.tip) return;
    TTTOOLINFOW ti = DisabledHideTrayTip();
    GetWindowRect(Ctl(IDC_HIDETRAY), &ti.rect);
    MapWindowPoints(nullptr, w.hwnd, reinterpret_cast<POINT*>(&ti.rect), 2);
    SendMessageW(w.tip, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&ti));
}

static HWND Make(const wchar_t* cls, int id, DWORD style) {
    return CreateWindowExW(0, cls, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, 0, 0, 10, 10, w.hwnd,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

// Layout repaints only what it moves; new texts and fonts need the whole window.
static void InvalidateAll() { RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN); }

// Setting the same text again would make the control draw itself once more.
void SetText(int id, const wchar_t* text) {
    HWND ctl = Ctl(id);
    const int length = GetWindowTextLengthW(ctl);
    std::wstring current(static_cast<size_t>(length) + 1, L'\0');
    current.resize(static_cast<size_t>(GetWindowTextW(ctl, current.data(), length + 1)));
    if (current != text) SetWindowTextW(ctl, text);
}

// A label, check box or radio button with the system's look, drawn without flicker.
static void MakeBuffered(const wchar_t* cls, int id, DWORD style) { SetWindowSubclass(Make(cls, id, style), BufferedProc, 1, 0); }

static void CreateControls() {
    // Header: the on/off button, right of it the status, the counter and its caption.
    SetWindowSubclass(Make(L"BUTTON", IDC_ENABLED, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);
    SetWindowSubclass(Make(L"STATIC", IDC_STATUS, SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX), StatusProc, 1, 0);
    SetWindowSubclass(Make(L"STATIC", IDC_ADS_COUNT, SS_CENTER | SS_NOPREFIX), CounterProc, 1, 0);
    MakeBuffered(L"STATIC", IDC_ADS_CAPTION, SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX);
    MakeBuffered(L"STATIC", IDC_GROUP_ADS, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    // Shown instead of the ad choices while Spotify runs a Premium account.
    MakeBuffered(L"STATIC", IDC_PREMIUM_HINT, SS_LEFT | SS_NOPREFIX);
    SetWindowSubclass(Make(L"BUTTON", IDC_PREMIUM_SHOW, BS_OWNERDRAW | WS_TABSTOP), FlatButtonProc, 1, 0);
    MakeBuffered(L"BUTTON", IDC_MODE_MUTE, BS_AUTORADIOBUTTON | BS_MULTILINE | WS_GROUP | WS_TABSTOP);
    MakeBuffered(L"BUTTON", IDC_MODE_LOWER, BS_AUTORADIOBUTTON);
    MakeBuffered(L"BUTTON", IDC_MODE_MUSIC, BS_AUTORADIOBUTTON | BS_MULTILINE);
    Make(TRACKBAR_CLASSW, IDC_PERCENT, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    MakeBuffered(L"STATIC", IDC_PERCENT_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    MakeBuffered(L"STATIC", IDC_MUSIC_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_MUSIC, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP), ComboProc, 1, 0);
    // SS_NOTIFY for the tooltip with the full path; long paths are shortened in the middle.
    MakeBuffered(L"STATIC", IDC_MUSIC_PATH, SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX | SS_PATHELLIPSIS);
    SetWindowSubclass(Make(L"BUTTON", IDC_MUSIC_PICK, BS_OWNERDRAW | WS_GROUP | WS_TABSTOP), FlatButtonProc, 1, 0);
    MakeBuffered(L"STATIC", IDC_MUSIC_VOLUME_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(TRACKBAR_CLASSW, IDC_MUSIC_VOLUME, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    MakeBuffered(L"STATIC", IDC_MUSIC_VOLUME_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    // SS_NOTIFY lets the label receive the mouse for its tooltip.
    MakeBuffered(L"STATIC", IDC_MEDIA_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_MEDIA, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP), ComboProc, 1, 0);
    MakeBuffered(L"STATIC", IDC_MEDIA_PERCENT_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    Make(TRACKBAR_CLASSW, IDC_MEDIA_PERCENT, TBS_HORZ | TBS_NOTICKS | WS_GROUP | WS_TABSTOP);
    MakeBuffered(L"STATIC", IDC_MEDIA_PERCENT_VALUE, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX);
    MakeBuffered(L"STATIC", IDC_LANGUAGE_LABEL, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX);
    SetWindowSubclass(Make(L"COMBOBOX", IDC_LANGUAGE, CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP),
                      ComboProc, 1, 0);
    MakeBuffered(L"BUTTON", IDC_AUTOSTART, BS_AUTOCHECKBOX | BS_MULTILINE | WS_GROUP | WS_TABSTOP);
    MakeBuffered(L"BUTTON", IDC_HIDETRAY, BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP);
    // Selectable for copying, but no tab stop and a group of its own, out of reach of the arrow keys: it has no label,
    // so keyboard focus there would read as an unnamed field.
    Make(L"EDIT", IDC_VERSION, ES_READONLY | ES_CENTER | ES_AUTOHSCROLL | WS_GROUP);
    SetWindowSubclass(Make(L"BUTTON", IDC_RESET, BS_OWNERDRAW | WS_GROUP | WS_TABSTOP), FlatButtonProc, 1, 0);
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
        TTTOOLINFOW disabled = DisabledHideTrayTip();
        SendMessageW(w.tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&disabled));
    }
}

static void UpdatePercentLabels() {
    for (const SliderDef& slider : kSliders) {
        int pct = static_cast<int>(SendMessageW(Ctl(slider.track), TBM_GETPOS, 0, 0));
        SetText(slider.value, FormatText(Str(StrId::PercentValue), pct).c_str());
    }
}

// Starting without a tray icon only matters while AdMutify starts with Windows; the choice keeps its value.
static void LoadAutostart() {
    const bool on = IsAutostartEnabled();
    SendMessageW(Ctl(IDC_AUTOSTART), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    if (!on && GetFocus() == Ctl(IDC_HIDETRAY)) SetFocus(Ctl(IDC_AUTOSTART));
    EnableWindow(Ctl(IDC_HIDETRAY), on);
}

static bool MusicIsFolder(AdMusic m) { return m == AdMusic::Shuffle || m == AdMusic::Order; }

// The chosen file or folder, or a grey note that none is chosen; the tooltip carries the full path.
static void UpdateMusicPath() {
    const Settings& s = CurrentSettings();
    const bool none = s.adMusicPath.empty();
    SetText(IDC_MUSIC_PATH, none ? Str(MusicIsFolder(s.adMusic) ? StrId::MusicNoFolder : StrId::MusicNoFile) : s.adMusicPath.c_str());
    if (w.tip) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND;
        ti.hwnd = w.hwnd;
        ti.uId = reinterpret_cast<UINT_PTR>(Ctl(IDC_MUSIC_PATH));
        ti.lpszText = const_cast<wchar_t*>(none ? L"" : s.adMusicPath.c_str());
        SendMessageW(w.tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }
    InvalidateRect(Ctl(IDC_MUSIC_PATH), nullptr, TRUE);
}

// Sets a text and repaints only when it changed: the status is pushed on every state check.
static void SetTextIfChanged(int id, const wchar_t* text) {
    wchar_t current[256];
    GetWindowTextW(Ctl(id), current, static_cast<int>(std::size(current)));
    if (wcscmp(current, text) == 0) return;
    SetText(id, text);
    InvalidateRect(Ctl(id), nullptr, TRUE);
}

static void UpdateStatusText() {
    const bool enabled = CurrentSettings().enabled;
    UpdateToggle();
    const wchar_t* state = Str(enabled ? StrId::ToggleOn : StrId::ToggleOff);
    SetTextIfChanged(IDC_ENABLED, state);
    // The state word alone does not tell a screen reader what is switched.
    SetAccessibleName(Ctl(IDC_ENABLED), std::wstring(L"AdMutify: ") + state);
    // Before the first state check (review shots) there is no status yet.
    SetTextIfChanged(IDC_STATUS, CurrentStatus().empty() ? Str(SpotifyPremium() ? StrId::StatusPremium : StrId::StatusActive)
                                                        : CurrentStatus().c_str());
}

static void ApplyTexts() {
    // Another language replaces every text at once.
    const Language language = ResolveLanguage(CurrentSettings().language);
    if (language != w.textLanguage) SettleTexts();
    w.textLanguage = language;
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
            ti.uFlags = TTF_IDISHWND;
            ti.hwnd = w.hwnd;
            ti.uId = reinterpret_cast<UINT_PTR>(Ctl(tip.id));
            ti.lpszText = const_cast<wchar_t*>(Str(tip.text));
            SendMessageW(w.tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
        }
        TTTOOLINFOW disabled = DisabledHideTrayTip();
        SendMessageW(w.tip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&disabled));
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
    // UI Automation takes no name from the window text of a slider.
    SetAccessibleName(Ctl(IDC_PERCENT), Str(StrId::ModeLower));
    SetAccessibleName(Ctl(IDC_MUSIC_VOLUME), Str(StrId::MusicVolumeLabel));
    SetAccessibleName(Ctl(IDC_MEDIA_PERCENT), Str(StrId::MediaPercentLabel));
    SetText(IDC_LANGUAGE_LABEL, Str(StrId::LanguageLabel));
    for (const ComboDef& def : kCombos) FillCombo(def);
    SetText(IDC_RESET, Str(w.resetArmed ? StrId::ResetConfirm : StrId::ResetButton));
    SetText(IDC_CLOSE, Str(StrId::Close));
    wchar_t version[128];
    swprintf_s(version, L"AdMutify %hs  " ADMUTIFY_COPYRIGHT_W, ADMUTIFY_VERSION_STR);
    SetText(IDC_VERSION, version);
    UpdatePercentLabels();
}

static void LoadFromSettings() {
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
    UpdatePercentLabels();
    w.loading = false;
}

static void RefreshTheme() {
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
static void OnReset() {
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
static bool MusicPathFits(AdMusic mode, const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    return ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) == MusicIsFolder(mode);
}

// The Windows file or folder picker, opened at the current choice (or the Music folder). A folder without playable
// files is refused with a note. Returns the chosen path, empty when cancelled.
static std::wstring PickMusicPath(AdMusic mode, const std::wstring& current) {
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
        // "C:" alone would mean the current folder of that drive, not its root.
        const bool root = slash == 2 && start[1] == L':';
        start = slash == std::wstring::npos ? std::wstring() : start.substr(0, root ? slash + 1 : slash);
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
        w.pickerNote = true;
        MessageBoxW(w.hwnd, text.c_str(), L"AdMutify", MB_OK | MB_ICONWARNING);
        w.pickerNote = false;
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
static HWND CheckedModeRadio() {
    const Mode m = CurrentSettings().mode;
    return Ctl(m == Mode::Lower ? IDC_MODE_LOWER : m == Mode::Music ? IDC_MODE_MUSIC : IDC_MODE_MUTE);
}

// Swaps the ad choices and the Premium hint after a plan change. The swap may hide the control that had the
// keyboard focus (an ad choice, or the Show settings button); keys must not reach a hidden control.
static void ApplyPlanLayout() {
    Layout(Placement::KeepFit);
    HWND focus = GetFocus();
    if (focus && IsChild(w.hwnd, focus) && !IsWindowVisible(focus))
        SetFocus(IsWindowVisible(Ctl(IDC_PREMIUM_SHOW)) ? Ctl(IDC_PREMIUM_SHOW) : CheckedModeRadio());
}

// Where the focus goes when the window gets it back; null before any control had it.
static HWND FocusTarget() {
    HWND h = w.lastFocus;
    if (!h) return nullptr;
    const int id = GetDlgCtrlID(h);
    if (id == IDC_HIDETRAY && !IsWindowEnabled(h)) return Ctl(IDC_AUTOSTART);
    if (id == IDC_MODE_MUTE || id == IDC_MODE_LOWER || id == IDC_MODE_MUSIC) h = CheckedModeRadio();
    return IsWindowVisible(h) && IsWindowEnabled(h) ? h : Ctl(IDC_ENABLED);
}

static void OnCommand(int id, int code) {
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
                HWND radio = CheckedModeRadio();
                SetFocus(radio);
                RefreshInRows(radio);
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

static void OnScroll(HWND from, int code) {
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

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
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
        case kMsgFrame:
            OnFrame();
            FrameDone();
            return 0;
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
            // Minimized, it is laid out and sized when it comes back.
            if (!IsIconic(hwnd))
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
            ClearMotions();
            ForgetRows();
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

}  // namespace settings_ui

using namespace settings_ui;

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
    if (w.pickerNote) {
        HWND note = GetLastActivePopup(w.hwnd);
        if (note && note != w.hwnd) PostMessageW(note, WM_CLOSE, 0, 0);
        return true;
    }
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
