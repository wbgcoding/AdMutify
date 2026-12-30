#include "settings_ui.h"

#include <uxtheme.h>
#include <vsstyle.h>
#include <vssym32.h>
#include <windowsx.h>

#include <cmath>

#include "app.h"
#include "theme.h"
#include "tray.h"
#include "util.h"

namespace settings_ui {

static Gdiplus::Color ToColor(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

static void RoundedPath(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float radius) {
    // A larger radius than half the shape would leave spikes at its round ends.
    const float d = (std::min)({radius * 2, r.Width, r.Height});
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

static float Mix(float from, float to, float way) { return from + (to - from) * way; }

static COLORREF MixColor(COLORREF from, COLORREF to, float way) {
    return BlendColor(from, to, static_cast<int>(std::lround(way * 100)));
}

// How far the mouse is over a control and how far it is pressed.
struct Touch {
    float hover;
    float press;
    float Size(float rest, float hot, float pressed) const { return Mix(Mix(rest, hot, hover), pressed, press); }
    COLORREF Color(COLORREF rest, COLORREF hot, COLORREF pressed) const {
        return MixColor(MixColor(rest, hot, hover), pressed, press);
    }
    COLORREF AccentFill() const { return Color(ThemeAccent(), ThemeAccentHot(), ThemeAccentPressed()); }
    COLORREF ControlFill() const { return Color(ThemeControl(), ThemeControlHot(), ThemeControlPressed()); }
};
static Touch TouchOf(HWND ctl, bool hot, bool pressed) {
    return {Motion(ctl, Channel::Hover, hot), Motion(ctl, Channel::Press, pressed)};
}

// Draws the text of a control centred in the area. A new text rolls in from below while the old one leaves at the top.
static void DrawRollingText(HDC dc, const RECT& area, HWND ctl) {
    const MotionText& text = TextMotion(ctl);
    const float way = text.At(MotionClock());
    const int height = area.bottom - area.top;
    const int shift = static_cast<int>(std::lround(way * height));
    const int saved = SaveDC(dc);
    if (shift < height) IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
    auto draw = [&](const std::wstring& s, int offset) {
        RECT rc = area;
        OffsetRect(&rc, 0, offset);
        DrawTextW(dc, s.c_str(), -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    };
    if (shift < height) draw(text.Leaving(), -shift);
    draw(text.Shown(), height - shift);
    RestoreDC(dc, saved);
}

// Anti-aliased rounded rectangle; the outline sits on the pixel grid so it stays one pixel wide. shrink pulls every
// side in by that much.
static void FillRounded(HDC dc, const RECT& rc, float radius, COLORREF fill, COLORREF border, float shrink = 0) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    constexpr float borderWidth = 1.0f;
    const float inset = borderWidth / 2 + shrink;
    Gdiplus::RectF r(rc.left + inset, rc.top + inset, rc.right - rc.left - 2 * inset, rc.bottom - rc.top - 2 * inset);
    Gdiplus::GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::SolidBrush brush(ToColor(fill));
    g.FillPath(&brush, &path);
    Gdiplus::Pen pen(ToColor(border), borderWidth);
    g.DrawPath(&pen, &path);
}

static void StrokeRounded(HDC dc, const RECT& rc, float radius, COLORREF color, float width) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float inset = width / 2;
    Gdiplus::RectF r(rc.left + inset, rc.top + inset, rc.right - rc.left - width, rc.bottom - rc.top - width);
    Gdiplus::GraphicsPath path;
    RoundedPath(path, r, radius);
    Gdiplus::Pen pen(ToColor(color), width);
    g.DrawPath(&pen, &path);
}

static void TrackHover(HWND h, UINT msg) {
    const int id = GetDlgCtrlID(h);
    if (msg == WM_MOUSEMOVE) {
        if (w.hotId == id) return;
        w.hotId = id;
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
    } else if (w.hotId == id) {
        w.hotId = 0;
    }
    InvalidateRect(h, nullptr, FALSE);
}

// Owner-drawn buttons get hover tracking, and Enter activates the focused one instead of the default button.
LRESULT CALLBACK FlatButtonProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_MOUSEMOVE:
        case WM_MOUSELEAVE: TrackHover(h, msg); break;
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
static void ShowComboMenu(HWND combo) {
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

// Inner layout of a closed choice box: text padding on both sides and the chevron with its gap to the text.
static int ComboPadX() { return Scale(11); }
static int ComboChevronW() { return Scale(10); }
static int ComboChevronGap() { return Scale(6); }
// Width a box needs beyond its text.
int ComboChrome() { return 2 * ComboPadX() + ComboChevronW() + ComboChevronGap(); }

// A closed choice box is drawn as a rounded field.
static void PaintCombo(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillRect(dc, &rc, w.card);
    const bool enabled = IsWindowEnabled(h) != FALSE;
    const bool dropped = w.menuOpenId == GetDlgCtrlID(h);
    const float open = Motion(h, Channel::Open, dropped);
    const Touch touch{Motion(h, Channel::Hover, w.hotId == GetDlgCtrlID(h)), open};
    const float radius = static_cast<float>(Scale(5));
    FillRounded(dc, rc, radius, touch.ControlFill(), ThemeControlBorder());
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
        // While the menu is open the arrow points up; it turns around its middle.
        const float turn = open * 3.14159265f;
        const float c = std::cos(turn);
        const float s = std::sin(turn);
        auto point = [&](float x, float y) { return Gdiplus::PointF(cx + x * c - y * s, cy + x * s + y * c); };
        const Gdiplus::PointF pts[3] = {point(-half, -drop), point(0, drop), point(half, -drop)};
        g.DrawLines(&pen, pts, 3);
    }

    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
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
                case VK_LEFT:
                case VK_RIGHT:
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
            // Accessibility clients expand and collapse the box this way; the menu opens once this call has returned.
            if (wParam) PostMessageW(h, kMsgOpenCombo, 0, 0);
            else if (w.menuOpenId == GetDlgCtrlID(h)) EndMenu();
            return TRUE;
        case CB_GETDROPPEDSTATE: return w.menuOpenId == GetDlgCtrlID(h);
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
        case WM_PRINTCLIENT:
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = wParam ? reinterpret_cast<HDC>(wParam) : BeginPaint(h, &ps);
            PaintCombo(h, dc);
            if (!wParam) EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEMOVE:
        case WM_MOUSELEAVE: TrackHover(h, msg); break;
        case CB_SETCURSEL:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case WM_UPDATEUISTATE: return HandleQuietly(h, msg, wParam, lParam);
        default: break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

// Check box and radio button in the Windows 11 look: accent fill with a mark in the accent text colour while checked,
// outlined box while unchecked.
static void DrawCheckMark(HDC dc, const RECT& box, bool radio, float checked, bool disabled, const Touch& touch) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float s = static_cast<float>((std::min)(box.right - box.left, box.bottom - box.top));
    const float bw = static_cast<float>((std::max)(1, Scale(1)));
    const Gdiplus::RectF r(box.left + bw / 2, box.top + bw / 2, s - bw, s - bw);
    Gdiplus::GraphicsPath shape;
    if (radio) shape.AddEllipse(r);
    else RoundedPath(shape, r, s * 0.2f);
    const COLORREF fillOn = disabled ? ThemeDisabledText() : touch.AccentFill();
    Gdiplus::SolidBrush brush(ToColor(MixColor(touch.ControlFill(), fillOn, checked)));
    g.FillPath(&brush, &shape);
    // The outline of the empty box fades out while the accent colour comes in.
    if (const BYTE alpha = static_cast<BYTE>(std::lround(255 * (1 - checked)))) {
        const COLORREF line = ThemeDisabledText();
        Gdiplus::Pen pen(Gdiplus::Color(alpha, GetRValue(line), GetGValue(line), GetBValue(line)), bw);
        g.DrawPath(&pen, &shape);
    }
    if (checked <= 0) return;
    const COLORREF mark = disabled ? ThemeCard() : ThemeAccentText();
    if (radio) {
        const float d = s * touch.Size(0.44f, 0.52f, 0.36f) * checked;
        Gdiplus::SolidBrush dot(ToColor(mark));
        g.FillEllipse(&dot, box.left + (s - d) / 2, box.top + (s - d) / 2, d, d);
        return;
    }
    Gdiplus::Pen pen(ToColor(mark), s * 0.11f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    // The mark is drawn like by hand: the short stroke down first, then the long one up.
    constexpr float kFirstStroke = 0.35f;
    const Gdiplus::PointF start(box.left + s * 0.27f, box.top + s * 0.52f);
    const Gdiplus::PointF corner(box.left + s * 0.43f, box.top + s * 0.68f);
    const Gdiplus::PointF end(box.left + s * 0.74f, box.top + s * 0.35f);
    auto between = [](const Gdiplus::PointF& from, const Gdiplus::PointF& to, float way) {
        return Gdiplus::PointF(Mix(from.X, to.X, way), Mix(from.Y, to.Y, way));
    };
    if (checked < kFirstStroke) {
        const Gdiplus::PointF pts[2] = {start, between(start, corner, checked / kFirstStroke)};
        g.DrawLines(&pen, pts, 2);
    } else {
        const Gdiplus::PointF pts[3] = {start, corner, between(corner, end, (checked - kFirstStroke) / (1 - kFirstStroke))};
        g.DrawLines(&pen, pts, 3);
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

static SliderGeometry SliderGeometryOf(HWND h) {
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

// A press on the drawn thumb is moved to the middle of the real thumb, which is narrower than the circle, and the
// moves of that drag by the same offset: the whole circle grabs the thumb, which then follows without a jump.
static POINT g_sliderDragShift{};

static LPARAM ShiftPoint(LPARAM lParam, POINT shift) {
    return MAKELPARAM(GET_X_LPARAM(lParam) + shift.x, GET_Y_LPARAM(lParam) + shift.y);
}

static void PaintSlider(HWND h, HDC target) {
    RECT rc;
    GetClientRect(h, &rc);
    const int cx = rc.right;
    const int cy = rc.bottom;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, cx, cy);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    FillRect(dc, &rc, w.card);
    const Touch touch = TouchOf(h, w.hotId == GetDlgCtrlID(h), GetCapture() == h);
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
        const COLORREF accent = ThemeAccent();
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
        const float inner = d * touch.Size(0.5f, 0.6f, 0.4f);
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
        case WM_PRINTCLIENT: PaintSlider(h, reinterpret_cast<HDC>(wParam)); return 0;
        case WM_MOUSEMOVE:
        case WM_MOUSELEAVE: TrackHover(h, msg); break;
        case WM_NCDESTROY: RemoveWindowSubclass(h, SliderProc, 2); break;
        default: break;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        const SliderGeometry geo = SliderGeometryOf(h);
        const float dx = GET_X_LPARAM(lParam) - geo.x;
        const float dy = GET_Y_LPARAM(lParam) - geo.y;
        g_sliderDragShift = {};
        if (dx * dx + dy * dy <= geo.d * geo.d / 4)
            g_sliderDragShift = {geo.real.x - GET_X_LPARAM(lParam), geo.real.y - GET_Y_LPARAM(lParam)};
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
        DrawCheckMark(dc, br, radio, Motion(h, Channel::Check, checked), disabled, TouchOf(h, hot, pressed));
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
            InflateRect(&fr, Scale(2), 0);
            DrawFocusRect(dc, &fr);
        }
        result = CDRF_SKIPDEFAULT;
    }
    SelectObject(dc, oldFont);
    return result;
}

static bool ShowFocus(const DRAWITEMSTRUCT* di) { return (di->itemState & ODS_FOCUS) && !(di->itemState & ODS_NOFOCUSRECT); }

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
    const Touch touch = TouchOf(di->hwndItem, hot, pressed);
    // The question before the reset turns the button red.
    const float critical = Motion(di->hwndItem, Channel::Check, di->CtlID == IDC_RESET && w.resetArmed);
    const COLORREF fill = MixColor(accent ? touch.AccentFill() : touch.ControlFill(), ThemeCritical(), critical);
    const COLORREF border = accent ? fill : MixColor(ThemeControlBorder(), ThemeCritical(), critical);
    const int ring = Scale(3);
    RECT body = all;
    InflateRect(&body, -ring, -ring);
    const float radius = static_cast<float>(Scale(5));
    // Pressed, the button dips a little; its text stays where it is.
    FillRounded(dc, body, radius, fill, border, Scale(1) * touch.press);
    if (ShowFocus(di)) StrokeRounded(dc, all, radius + ring, ThemeText(), static_cast<float>(Scale(2)));
    HGDIOBJ oldFont = SelectObject(dc, w.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, MixColor(accent ? ThemeAccentText() : ThemeText(), ThemeCriticalText(), critical));
    DrawRollingText(dc, body, di->hwndItem);
    SelectObject(dc, oldFont);
    BitBlt(di->hDC, di->rcItem.left, di->rcItem.top, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Thumb of the on/off switch inside its track.
static Gdiplus::RectF ToggleThumb(const RECT& track, float diameter, const ToggleState& state) {
    const float height = static_cast<float>(track.bottom - track.top);
    const float gap = (height - diameter) / 2;
    const float width = diameter * (1 + state.stretch);
    const float room = track.right - track.left - 2 * gap - width;
    return {track.left + gap + room * state.pos, track.top + gap, width, diameter};
}

// The on/off switch: a pill track (accent fill with a light knob on the right while on, outline with the knob on the
// left while off) and the state word below it. Drawn off screen like the buttons.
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
    const Touch touch = TouchOf(di->hwndItem, w.hotId == static_cast<int>(di->CtlID), pressed);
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
        Gdiplus::SolidBrush brush(ToColor(BlendColor(touch.ControlFill(), touch.AccentFill(), percentOn)));
        g.FillPath(&brush, &path);
        if (percentOn < 100) {
            const COLORREF line = ThemeText();
            const BYTE alpha = static_cast<BYTE>(255 * (100 - percentOn) / 100);
            Gdiplus::Pen pen(Gdiplus::Color(alpha, GetRValue(line), GetGValue(line), GetBValue(line)), border);
            g.DrawPath(&pen, &path);
        }
        // The knob grows a little under the mouse, like the Windows switch.
        const float knobD = trackH * touch.Size(0.54f, 0.62f, 0.54f);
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
    const RECT label{0, track.bottom + ring, cx, cy};
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ThemeText());
    DrawRollingText(dc, label, di->hwndItem);
    SelectObject(measure, oldFont);
    BitBlt(di->hDC, di->rcItem.left, di->rcItem.top, cx, cy, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// The status line: the old text fades out, then the new one in.
static void PaintStatus(HWND h, HDC dc) {
    RECT rc;
    GetClientRect(h, &rc);
    FillRect(dc, &rc, w.bg);
    HGDIOBJ oldFont = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(h, WM_GETFONT, 0, 0)));
    const MotionText& text = TextMotion(h);
    const float way = text.At(MotionClock());
    const std::wstring& shown = way < 0.5f ? text.Leaving() : text.Shown();
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, MixColor(ThemeBackground(), ThemeText(), std::abs(way * 2 - 1)));
    DrawTextW(dc, shown.c_str(), -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
}

// The system's own drawing on the ground the control stands on.
static void PaintSystemLook(HWND h, HDC dc) {
    RECT rc{};
    GetClientRect(h, &rc);
    const LRESULT ground = SendMessageW(w.hwnd, WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(h));
    if (ground) FillRect(dc, &rc, reinterpret_cast<HBRUSH>(ground));
    DefSubclassProc(h, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
}

LRESULT CALLBACK BufferedProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_SETTEXT: return HandleQuietly(h, msg, wParam, lParam);
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: PaintSystemLook(h, reinterpret_cast<HDC>(wParam)); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintBuffered(h, dc, PaintSystemLook);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(h, BufferedProc, 1); break;
        default: break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

LRESULT CALLBACK StatusProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_SETTEXT: return HandleQuietly(h, msg, wParam, lParam);
        case WM_ERASEBKGND: return 1;
        case WM_PRINTCLIENT: PaintBuffered(h, reinterpret_cast<HDC>(wParam), PaintStatus); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            PaintBuffered(h, dc, PaintStatus);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_NCDESTROY: RemoveWindowSubclass(h, StatusProc, 1); break;
        default: break;
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

void PaintBackground(HDC dc, const RECT& rc, const RECT (&cards)[4]) {
    FillRect(dc, &rc, w.bg);
    const float radius = static_cast<float>(Scale(8));
    for (const RECT& card : cards)
        if (card.bottom > card.top) FillRounded(dc, card, radius, ThemeCard(), ThemeCardBorder());
}

void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    PaintBackground(mem, rc, w.cards);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static bool OnCard(int id) { return id != IDC_GROUP_ADS && id != IDC_VERSION && id != IDC_ADS_COUNT &&
                                                   id != IDC_ADS_CAPTION && id != IDC_STATUS; }

LRESULT OnCtlColor(HDC dc, HWND ctl) {
    int id = GetDlgCtrlID(ctl);
    COLORREF text = ThemeText();
    if (id == IDC_MUSIC_PATH && CurrentSettings().adMusicPath.empty()) text = ThemeDisabledText();
    if (id == IDC_ADS_COUNT) text = IsHighContrast() ? ThemeText() : ThemeAccentOnBackground();
    if (id == IDC_ADS_CAPTION) text = ThemeDisabledText();
    const bool card = OnCard(id);
    SetTextColor(dc, text);
    SetBkColor(dc, card ? ThemeCard() : ThemeBackground());
    return reinterpret_cast<LRESULT>(card ? w.card : w.bg);
}

}  // namespace settings_ui
