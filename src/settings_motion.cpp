#include "settings_ui.h"

#include <uxtheme.h>

#include <array>
#include <cmath>
#include <map>
#include <vector>

#include "app.h"
#include "stats.h"
#include "theme.h"
#include "util.h"

namespace settings_ui {

// Each changed digit rolls for kRollMs; when several change, the next one to the left starts kRollStaggerMs later.
constexpr ULONGLONG kRollMs = 420;
constexpr ULONGLONG kRollStaggerMs = 70;

// Windows' "Animation effects" switch; off means every change shows at once.
static bool AnimationsOn() {
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

bool MotionAllowed() { return IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd) && !IsHighContrast() && AnimationsOn(); }

// The number with the thousands separator of the window's language. roll: a new count rolls in like an odometer
// (the old digit moves up and out, the new one comes up from below); otherwise it shows at once.
void UpdateCounterText(bool roll) {
    HWND ctl = Ctl(IDC_ADS_COUNT);
    const std::wstring text = FormatCount(StatsAdsMuted());
    if (text == w.countText && w.countRollStart == 0) return;
    if (roll && !w.countText.empty() && text != w.countText && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd) && AnimationsOn()) {
        w.countFrom = w.countText;
        w.countRollStart = MotionClock();
        NeedFrame();
    } else {
        w.countFrom.clear();
        w.countRollStart = 0;
    }
    w.countText = text;
    // The window text stays the plain number for UI Automation and screen readers.
    SetText(IDC_ADS_COUNT, text.c_str());
    InvalidateRect(ctl, nullptr, FALSE);
}

// Draws the counter centred like the static would, rolling the digits that differ from countFrom. Both numbers are
// aligned at their right end, so unchanged digits stay in place; the digits of Segoe UI share one width.
static void PaintCounter(HWND h, HDC dc) {
    RECT rc;
    GetClientRect(h, &rc);
    const int cx = rc.right;
    const int cy = rc.bottom;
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
        const ULONGLONG elapsed = MotionClock() - w.countRollStart;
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
        }
    }
    SelectObject(dc, oldFont);
}

// Draws a control off screen and puts it on screen in one step.
void PaintBuffered(HWND h, HDC target, void (*paint)(HWND, HDC)) {
    RECT rc{};
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, std::max(1L, rc.right), std::max(1L, rc.bottom));
    HGDIOBJ old = SelectObject(dc, bmp);
    paint(h, dc);
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Lets the system control handle a message without drawing. Some messages make it paint its own look straight to the
// screen (a choice box its blue selection, a static its new text), which would flash before our paint covers it.
LRESULT HandleQuietly(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    const bool shown = (GetWindowLongPtrW(h, GWL_STYLE) & WS_VISIBLE) != 0;
    if (shown) DefWindowProcW(h, WM_SETREDRAW, FALSE, 0);
    const LRESULT r = DefSubclassProc(h, msg, wParam, lParam);
    if (shown) DefWindowProcW(h, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(h, nullptr, FALSE);
    return r;
}

LRESULT CALLBACK CounterProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        // The static would show the new number at once, before it rolls in.
        case WM_SETTEXT: return HandleQuietly(h, msg, wParam, lParam);
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: PaintBuffered(h, reinterpret_cast<HDC>(wParam), PaintCounter); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintBuffered(h, dc, PaintCounter);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(h, CounterProc, 1); break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Longest stretch, as a share of the thumb's diameter.
constexpr float kToggleStretch = 0.6f;

ToggleState ToggleNow() {
    const float target = w.toggleOn ? 1.0f : 0.0f;
    if (!w.toggleStart) return {target, 0};
    const float t = std::min(1.0f, static_cast<float>(MotionClock() - w.toggleStart) / kToggleMs);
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
    if (MotionAllowed()) {
        w.toggleFrom = now.pos;
        w.toggleStretchFrom = now.stretch;
        w.toggleStart = MotionClock();
        NeedFrame();
    } else {
        w.toggleStart = 0;
    }
    InvalidateRect(ctl, nullptr, FALSE);
}

// The soft changes of one control. Painting tells it the state it is about to show and gets back how far that is
// reached; whatever is still on its way asks for the next frame.
struct ControlMotion {
    std::array<MotionValue, static_cast<size_t>(Channel::Count)> values;
    std::array<bool, static_cast<size_t>(Channel::Count)> known{};
    MotionText text;
    bool textKnown = false;
    // Still to be drawn, the last frame at its end included.
    bool live = false;

    bool Moving(ULONGLONG now) const {
        if (text.Moving(now)) return true;
        return std::any_of(values.begin(), values.end(), [&](const MotionValue& v) { return v.Moving(now); });
    }
};
static std::map<HWND, ControlMotion> g_motions;

constexpr UINT kStateMs = 120;
constexpr UINT kCheckMs = 150;
constexpr UINT kTextMs = 200;

void NeedFrame() { StartFrames(w.hwnd, kMsgFrame); }

// Shows the new look of a control within this frame.
static void DrawFrame(HWND ctl) {
    InvalidateRect(ctl, nullptr, FALSE);
    UpdateWindow(ctl);
    RefreshInRows(ctl);
}

void OnFrame() {
    if (!w.hwnd || !FramesRunning()) return;
    // Minimized, nothing is painted; the values run out by themselves.
    if (IsIconic(w.hwnd)) {
        w.countRollStart = 0;
        w.countFrom.clear();
        w.toggleStart = 0;
        for (auto& [ctl, motion] : g_motions) motion.live = false;
        RowsFrame();
        RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        StopFrames();
        return;
    }
    const ULONGLONG now = MotionClock();
    // Painting may add an entry: collected first, drawn then.
    std::vector<HWND> due;
    for (auto& [ctl, motion] : g_motions) {
        if (!motion.live) continue;
        motion.live = motion.Moving(now);
        due.push_back(ctl);
    }
    for (HWND ctl : due) {
        // Windows fades check boxes and radio buttons on its own and would skip our frames meanwhile.
        BufferedPaintStopAllAnimations(ctl);
        DrawFrame(ctl);
    }
    if (w.toggleStart) {
        if (now - w.toggleStart >= kToggleMs) w.toggleStart = 0;
        DrawFrame(Ctl(IDC_ENABLED));
    }
    if (w.countRollStart) {
        // Its paint ends the roll; the time limit covers a counter Windows sends no paint message.
        const ULONGLONG limit = kRollMs + kRollStaggerMs * std::max(w.countText.size(), w.countFrom.size());
        if (now - w.countRollStart >= limit) {
            w.countRollStart = 0;
            w.countFrom.clear();
        }
        DrawFrame(Ctl(IDC_ADS_COUNT));
    }
    bool more = RowsFrame() || w.toggleStart || w.countRollStart;
    for (const auto& [ctl, motion] : g_motions) more = more || motion.live;
    if (!more) StopFrames();
}

// How far the control has reached the state (0 = off, 1 = on). The first look shows it at once.
float Motion(HWND ctl, Channel channel, bool on) {
    ControlMotion& motion = g_motions[ctl];
    const size_t i = static_cast<size_t>(channel);
    MotionValue& value = motion.values[i];
    const float target = on ? 1.0f : 0.0f;
    const ULONGLONG now = MotionClock();
    if (!motion.known[i]) {
        motion.known[i] = true;
        value.Set(target);
    } else if (value.Target() != target) {
        const bool soft = MotionAllowed();
        value.Go(target, now, soft ? (channel == Channel::Check ? kCheckMs : kStateMs) : 0);
        if (soft) {
            motion.live = true;
            NeedFrame();
        }
    }
    return value.At(now);
}

// The text of the control and, after a change, the one it replaces.
const MotionText& TextMotion(HWND ctl) {
    ControlMotion& motion = g_motions[ctl];
    wchar_t text[256];
    GetWindowTextW(ctl, text, static_cast<int>(std::size(text)));
    if (!motion.textKnown) {
        motion.textKnown = true;
        motion.text.Set(text);
    } else if (motion.text.Shown() != text) {
        const bool soft = MotionAllowed();
        motion.text.Go(text, MotionClock(), soft ? kTextMs : 0);
        if (soft) {
            motion.live = true;
            NeedFrame();
        }
    }
    return motion.text;
}

// The next texts show at once (another language).
void SettleTexts() {
    for (auto& [ctl, motion] : g_motions) motion.textKnown = false;
}

void ClearMotions() {
    g_motions.clear();
    StopFrames();
}

#ifdef ADMUTIFY_REVIEW
float MotionNow(HWND ctl, Channel channel) {
    return g_motions[ctl].values[static_cast<size_t>(channel)].At(MotionClock());
}

float TextMotionNow(HWND ctl, const std::wstring& second) {
    const MotionText& text = g_motions[ctl].text;
    const float way = text.At(MotionClock());
    return text.Shown() == second ? way : 1 - way;
}
#endif

}  // namespace settings_ui
