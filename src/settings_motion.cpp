#include "settings_ui.h"

#include <cmath>
#include <cstdio>
#include <vector>

#include "app.h"
#include "stats.h"
#include "theme.h"
#include "util.h"

namespace settings_ui {

constexpr UINT_PTR kRollTimer = 1;
constexpr UINT kRollFrameMs = 15;
// Each changed digit rolls for kRollMs; when several change, the next one to the left starts kRollStaggerMs later.
constexpr ULONGLONG kRollMs = 420;
constexpr ULONGLONG kRollStaggerMs = 70;

// Windows' "Animation effects" switch; off means every change shows at once.
static bool AnimationsOn() {
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

// The number with the thousands separator of the window's language. roll: a new count rolls in like an odometer
// (the old digit moves up and out, the new one comes up from below); otherwise it shows at once.
void UpdateCounterText(bool roll) {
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
static void PaintCounter(HWND h, HDC target) {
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

constexpr UINT kToggleFrameMs = 15;
// Longest stretch, as a share of the thumb's diameter.
constexpr float kToggleStretch = 0.6f;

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

}  // namespace settings_ui
