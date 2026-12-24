#pragma once

// Shared by the parts of the settings window (settings_window, settings_layout, settings_paint, settings_motion,
// settings_roll).

#include <windows.h>
#include <commctrl.h>
#include <objidl.h>
#include <shobjidl.h>

#include <algorithm>
#include <functional>
#include <string>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include "frame_clock.h"
#include "motion.h"
#include "settings.h"
#include "settings_window.h"
#include "strings.h"

namespace settings_ui {

// IDI_APP in app.rc.
constexpr int kAppIconId = 1;
constexpr UINT kMsgOpenCombo = WM_APP + 20;
// The next frame of whatever moves in the window is due (frame_clock).
constexpr UINT kMsgFrame = WM_APP + 21;
// The video and language boxes stand alone in their cards and get a taller field; the music source keeps the
// standard height of its row. The box drops the height again when it is moved, re-themed or gets a font, so the
// wanted height is kept as a property and ComboProc puts it back.
constexpr wchar_t kComboHeightProp[] = L"AdMutifyComboHeight";
// The thumb of the on/off switch stretches while it travels and settles round at the other end.
constexpr ULONGLONG kToggleMs = 220;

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
    // The "no music in this folder" note is open instead of the picker itself.
    bool pickerNote = false;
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
    // The language the texts were last set in.
    Language textLanguage = Language::System;
    bool loading = false;
    bool classRegistered = false;
    // Title bar and Alt+Tab icons, loaded for the window's DPI.
    HICON iconSmall = nullptr;
    HICON iconBig = nullptr;
};

extern Win w;

inline HWND Ctl(int id) { return GetDlgItem(w.hwnd, id); }

inline int Scale(int px) { return MulDiv(px, static_cast<int>(w.dpi), 96); }

// The closed choice boxes (video reaction, language, ad music): control id and the strings of its entries.
constexpr size_t kComboMaxItems = kLanguageCount;
struct ComboDef {
    int id;
    size_t count;
    StrId items[kComboMaxItems];
};
// The language box lists "System" (translated) and then each language by its own name; its entry order is
// kLanguageMenuOrder (LanguageIndex and LanguageAt in settings_window.cpp translate).
inline constexpr ComboDef kCombos[] = {
    {IDC_MEDIA, 4, {StrId::MediaOff, StrId::MediaLower, StrId::MediaMute, StrId::MediaPause}},
    {IDC_LANGUAGE, kLanguageCount, {StrId::LangSystem}},
    {IDC_MUSIC, 3, {StrId::MusicFile, StrId::MusicShuffle, StrId::MusicOrder}},
};

// The sliders (ad level, video level, music volume): trackbar, value label, the setting each one edits and its top.
struct SliderDef {
    int track;
    int value;
    int Settings::*field;
    int max;
};
inline constexpr SliderDef kSliders[] = {
    {IDC_PERCENT, IDC_PERCENT_VALUE, &Settings::lowerPercent, 90},
    {IDC_MEDIA_PERCENT, IDC_MEDIA_PERCENT_VALUE, &Settings::mediaPercent, 90},
    {IDC_MUSIC_VOLUME, IDC_MUSIC_VOLUME_VALUE, &Settings::adMusicVolume, 100},
};

struct ToggleState {
    // 0 = off, 1 = on.
    float pos = 0;
    float stretch = 0;
};

// What moves softly in a control: mouse over it, pressed, checked (or waiting for the confirming click), menu open.
enum class Channel { Hover, Press, Check, Open, Count };

// Center: middle of the monitor under the cursor. KeepFit: same top-left, pulled back into the monitor the window is
// on. Keep: same top-left untouched, used after a DPI change where Windows already chose the spot; pulling the window
// back there would move it to the old monitor and flip the scaling again.
enum class Placement { Center, KeepFit, Keep };

// Rows that only exist with some choices: where they start, how tall they are, whether the layout has them.
struct RowGroup {
    int top = 0;
    int height = 0;
    bool open = false;
};

// What a layout looks like as far as its rows can roll open and shut.
struct RowsShape {
    int density = 0;
    UINT dpi = 0;
    // Client size.
    int width = 0;
    int height = 0;
    bool premium = false;
    // The ad choices show (always without Premium); all of them, music rows included, as one block.
    bool choices = false;
    int choicesTop = 0;
    int choicesHeight = 0;
    // The music rows and the video level row.
    RowGroup groups[2];
    // Slider and value of the ad level, beside its choice.
    RECT level{};
    bool levelOn = false;
};

// settings_window.cpp
const wchar_t* ComboItemText(const ComboDef& def, size_t i);
const ComboDef* ComboFor(int id);
void SetText(int id, const wchar_t* text);
void DisarmReset();

// settings_layout.cpp
void ApplyWindowIcons();
void MakeFonts();
void SetComboHeights();
SIZE Layout(Placement placement, int density = 0);
// Keeps the hint of the greyed "Without tray icon" on its place after a layout.
void PlaceDisabledTip();
SIZE MeasureForDpi(UINT dpi);

// settings_motion.cpp
void UpdateCounterText(bool roll = false);
void PaintBuffered(HWND h, HDC target, void (*paint)(HWND, HDC));
LRESULT HandleQuietly(HWND h, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK CounterProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
ToggleState ToggleNow();
void UpdateToggle();
float Motion(HWND ctl, Channel channel, bool on);
const MotionText& TextMotion(HWND ctl);
void SettleTexts();
void ClearMotions();
// Windows animations are on and the window can be seen.
bool MotionAllowed();
// Asks for the next frame.
void NeedFrame();
// Draws the next frame of everything that moves.
void OnFrame();
#ifdef ADMUTIFY_REVIEW
// What the control shows right now; a text counts from 0 (first) to 1 (second), whichever way it changes.
float MotionNow(HWND ctl, Channel channel);
float TextMotionNow(HWND ctl, const std::wstring& second);
#endif

// settings_roll.cpp
// Before the controls take their new places: true when the change to this layout is shown softly. RunRows then follows
// once they stand, and the window reaches its new height by itself. Otherwise the caller sizes the window.
bool BeginRows(const RowsShape& wanted, bool allowed);
void RunRows();
// Ends the motion at its final state.
void FinishRows();
// Drops the motion where it is.
void ClearRows();
// Next frame of the rows; true while they go on.
bool RowsFrame();
// A control under the moving picture looks different now: brings the picture up to date.
void RefreshInRows(HWND ctl);
// Puts the whole laid out content on screen in one step instead of one control after the other. False when it cannot
// (hidden window, high contrast); the window is then left as it is.
bool ShowAtOnce();
// The window is gone.
void ForgetRows();
#ifdef ADMUTIFY_REVIEW
bool RowsMoving();
// Called with the last picture still covering the controls.
void OnRowsHandOver(std::function<void()> look);
// How far the ad level slider shows (0 to 1).
float LevelRowNow();
#endif

// settings_paint.cpp
LRESULT CALLBACK FlatButtonProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
int ComboChrome();
LRESULT CALLBACK ComboProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK SliderProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
// Labels, check boxes and radio buttons: painted off screen first.
LRESULT CALLBACK BufferedProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK StatusProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR);
LRESULT OnCustomDraw(NMCUSTOMDRAW* nm);
void DrawButton(const DRAWITEMSTRUCT* di, bool accent);
void DrawToggle(const DRAWITEMSTRUCT* di);
// The window's own surface: background and cards.
void PaintBackground(HDC dc, const RECT& rc, const RECT (&cards)[4]);
void OnPaint(HWND hwnd);
LRESULT OnCtlColor(HDC dc, HWND ctl);

}  // namespace settings_ui
