// Extra rows roll open and shut: a cover shows one composed picture per frame while the window grows or shrinks with
// it. The controls below already stand at their final places, so each of them moves once per change.

#include "settings_ui.h"

#include "theme.h"

namespace settings_ui {

namespace {

constexpr unsigned kRowsMs = 220;
constexpr wchar_t kCoverClass[] = L"AdMutify.Cover";

// A bitmap with its own device context.
class Picture {
public:
    Picture() = default;
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;
    ~Picture() { Clear(); }

    bool Make(int width, int height) {
        Clear();
        HDC window = GetDC(w.hwnd);
        dc_ = CreateCompatibleDC(window);
        bmp_ = CreateCompatibleBitmap(window, (std::max)(1, width), (std::max)(1, height));
        ReleaseDC(w.hwnd, window);
        if (!dc_ || !bmp_) {
            Clear();
            return false;
        }
        old_ = SelectObject(dc_, bmp_);
        return true;
    }
    void Clear() {
        if (old_) SelectObject(dc_, old_);
        if (bmp_) DeleteObject(bmp_);
        if (dc_) DeleteDC(dc_);
        old_ = nullptr;
        bmp_ = nullptr;
        dc_ = nullptr;
    }
    HDC Dc() const { return dc_; }
    explicit operator bool() const { return dc_ != nullptr; }

private:
    HDC dc_ = nullptr;
    HBITMAP bmp_ = nullptr;
    HGDIOBJ old_ = nullptr;
};

// One group of rows on its way: how much of it shows and what it looks like.
struct Roll {
    MotionValue height;
    Picture rows;
    bool used = false;
};

struct Cover {
    HWND hwnd = nullptr;
    RECT rc{};
    Picture frame;
};

struct State {
    bool active = false;
    RowsShape shape;
    Roll rolls[2];
    Roll level;
    // The whole content as it will be.
    Picture content;
    Cover rows;
    Cover levelCover;
    // All ad choices are coming in as one group; another change is not a continuation of that.
    bool expanding = false;
    // The window is being resized for the next frame: the strip it gains is filled at once.
    bool resizing = false;
};
State g;

// The last layout, soft or not.
RowsShape g_last;

#ifdef ADMUTIFY_REVIEW
std::function<void()> g_beforeHandOver;
#endif

int Shown(const Roll& roll, ULONGLONG now) { return static_cast<int>(roll.height.At(now) + 0.5f); }

int OpenHeight(const RowGroup& group) { return group.open ? group.height : 0; }

// Client height while the rows are on their way.
int HeightAt(ULONGLONG now) {
    int height = g.shape.height;
    for (int i = 0; i < 2; ++i)
        if (g.rolls[i].used) height += Shown(g.rolls[i], now) - OpenHeight(g.shape.groups[i]);
    return height;
}

LRESULT CALLBACK CoverProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    const Cover& cover = h == g.levelCover.hwnd ? g.levelCover : g.rows;
    switch (msg) {
        case WM_ERASEBKGND:
            if (g.resizing) {
                RECT rc{};
                GetClientRect(h, &rc);
                FillRect(reinterpret_cast<HDC>(wParam), &rc, w.bg);
            }
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (cover.frame)
                BitBlt(dc, 0, 0, cover.rc.right - cover.rc.left, cover.rc.bottom - cover.rc.top, cover.frame.Dc(), 0, 0, SRCCOPY);
            EndPaint(h, &ps);
            return 0;
        }
        // What the picture shows is not where it will be: a click ends the motion instead of hitting the wrong control.
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: FinishRows(); return 0;
        default: break;
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

// Lays the cover over rc without touching the pixels already there.
bool ShowCover(Cover& cover, const RECT& rc) {
    if (!cover.hwnd) {
        static const ATOM cls = [] {
            WNDCLASSW wc{};
            wc.lpfnWndProc = CoverProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kCoverClass;
            return RegisterClassW(&wc);
        }();
        if (!cls) return false;
        cover.hwnd = CreateWindowExW(0, kCoverClass, L"", WS_CHILD | WS_CLIPSIBLINGS, rc.left, rc.top, 1, 1, w.hwnd, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
        if (!cover.hwnd) return false;
    }
    cover.rc = rc;
    if (!cover.frame.Make(rc.right - rc.left, rc.bottom - rc.top)) return false;
    SetWindowPos(cover.hwnd, HWND_TOP, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_SHOWWINDOW);
    return true;
}

void PrintControl(HDC dc, HWND ctl, const RECT& rc) {
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);
    SetViewportOrgEx(dc, rc.left, rc.top, nullptr);
    SendMessageW(ctl, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
    RestoreDC(dc, saved);
}

// Draws the window's content at its laid out size, also the part the window has no room for yet.
bool DrawContent(Picture& picture, const RECT (&cards)[4], int width, int height) {
    if (!picture.Make(width, height)) return false;
    HDC dc = picture.Dc();
    PaintBackground(dc, RECT{0, 0, width, height}, cards);
    for (HWND c = GetWindow(w.hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (c == g.rows.hwnd || c == g.levelCover.hwnd || !(GetWindowLongPtrW(c, GWL_STYLE) & WS_VISIBLE)) continue;
        RECT rc{};
        GetWindowRect(c, &rc);
        MapWindowPoints(nullptr, w.hwnd, reinterpret_cast<POINT*>(&rc), 2);
        PrintControl(dc, c, rc);
    }
    return true;
}

bool CutOut(Picture& to, const Picture& from, const RECT& rc) {
    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    return to.Make(width, height) && BitBlt(to.Dc(), 0, 0, width, height, from.Dc(), rc.left, rc.top, SRCCOPY);
}

RECT RowsRect(const RowsShape& shape, int i) {
    const RowGroup& group = shape.groups[i];
    return {0, group.top, shape.width, group.top + group.height};
}

// Puts the next frame together: what lies between the groups stays whole, each group shows its upper part.
void Compose(ULONGLONG now) {
    if (g.rows.hwnd) {
        HDC dc = g.rows.frame.Dc();
        const RECT all{0, 0, g.rows.rc.right, g.rows.rc.bottom - g.rows.rc.top};
        FillRect(dc, &all, w.bg);
        int from = g.rows.rc.top;
        int to = 0;
        for (int i = 0; i < 2; ++i) {
            const Roll& roll = g.rolls[i];
            const RowGroup& group = g.shape.groups[i];
            if (!roll.used) continue;
            BitBlt(dc, 0, to, g.shape.width, group.top - from, g.content.Dc(), 0, from, SRCCOPY);
            to += group.top - from;
            const int shown = Shown(roll, now);
            BitBlt(dc, 0, to, g.shape.width, shown, roll.rows.Dc(), 0, 0, SRCCOPY);
            to += shown;
            from = group.top + OpenHeight(group);
        }
        BitBlt(dc, 0, to, g.shape.width, g.shape.height - from, g.content.Dc(), 0, from, SRCCOPY);
    }
    if (g.levelCover.hwnd) {
        HDC dc = g.levelCover.frame.Dc();
        const RECT all{0, 0, g.levelCover.rc.right - g.levelCover.rc.left, g.levelCover.rc.bottom - g.levelCover.rc.top};
        FillRect(dc, &all, w.card);
        BitBlt(dc, 0, 0, all.right, Shown(g.level, now), g.level.rows.Dc(), 0, 0, SRCCOPY);
    }
}

void Present(const Cover& cover) {
    if (!cover.hwnd) return;
    HDC dc = GetDC(cover.hwnd);
    BitBlt(dc, 0, 0, cover.rc.right - cover.rc.left, cover.rc.bottom - cover.rc.top, cover.frame.Dc(), 0, 0, SRCCOPY);
    ReleaseDC(cover.hwnd, dc);
    ValidateRect(cover.hwnd, nullptr);
}

// The window as tall as the rows it shows now, pulled up where it would leave the monitor's work area.
void SizeWindow(int height) {
    RECT cur{};
    RECT client{};
    GetWindowRect(w.hwnd, &cur);
    GetClientRect(w.hwnd, &client);
    const LONG winW = cur.right - cur.left;
    const LONG winH = (cur.bottom - cur.top) - client.bottom + height;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    const LONG x = (std::max)(mi.rcWork.left, (std::min)(cur.left, mi.rcWork.right - winW));
    const LONG y = (std::max)(mi.rcWork.top, (std::min)(cur.top, mi.rcWork.bottom - winH));
    if (x == cur.left && y == cur.top && winH == cur.bottom - cur.top) return;
    g.resizing = true;
    SetWindowPos(w.hwnd, nullptr, x, y, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    g.resizing = false;
}

void ShowFrame(ULONGLONG now) {
    RECT client{};
    GetClientRect(w.hwnd, &client);
    Compose(now);
    const int height = HeightAt(now);
    // Growing, the window goes first; shrinking, the picture does: the footer is never cut off.
    const bool growing = height > client.bottom;
    if (growing) SizeWindow(height);
    Present(g.rows);
    Present(g.levelCover);
    if (!growing) SizeWindow(height);
}

bool Moving(ULONGLONG now) {
    return g.rolls[0].height.Moving(now) || g.rolls[1].height.Moving(now) || g.level.height.Moving(now);
}

// Whether old turns into next by rolling groups of rows alone.
bool OnlyRowsDiffer(const RowsShape& old, const RowsShape& next) {
    if (!old.width || old.width != next.width || old.density != next.density || old.dpi != next.dpi || old.premium != next.premium)
        return false;
    if (old.choices != next.choices) return next.choices && !g.active && old.groups[1].open == next.groups[1].open;
    int oldBase = old.height;
    int nextBase = next.height;
    for (int i = 0; i < 2; ++i) {
        if (old.groups[i].height != next.groups[i].height) return false;
        oldBase -= OpenHeight(old.groups[i]);
        nextBase -= OpenHeight(next.groups[i]);
    }
    return oldBase == nextBase && old.groups[0].top == next.groups[0].top && EqualRect(&old.level, &next.level);
}

}  // namespace

bool BeginRows(const RowsShape& wanted, bool allowed) {
    const RowsShape old = g_last;
    g_last = wanted;
    RowsShape next = wanted;
    if (!allowed || !MotionAllowed() || (g.active && g.expanding) || !OnlyRowsDiffer(old, next)) {
        ClearRows();
        return false;
    }
    const bool expanded = old.choices != next.choices;
    const bool level = !expanded && old.levelOn != next.levelOn;
    const bool changed = expanded || level || old.groups[0].open != next.groups[0].open || old.groups[1].open != next.groups[1].open;
    if (!changed && !g.active) return false;

    float expandFrom = 0;
    if (expanded) {
        // All ad choices come in as one group. Its start makes up for a hint that needs fewer lines now.
        next.groups[0] = {next.choicesTop, next.choicesHeight, true};
        expandFrom = static_cast<float>(std::clamp(old.height - (next.height - next.choicesHeight), 0, next.choicesHeight));
        g.expanding = true;
    }
    Picture before;
    auto needBefore = [&] { return before || DrawContent(before, w.shownCards, old.width, old.height); };
    const float levelHeight = static_cast<float>(next.level.bottom - next.level.top);
    bool ok = true;
    for (int i = 0; i < 2; ++i) {
        Roll& roll = g.rolls[i];
        if (roll.used || (expanded ? i != 0 : old.groups[i].open == next.groups[i].open)) continue;
        roll.used = true;
        roll.height.Set(expanded ? expandFrom : static_cast<float>(OpenHeight(old.groups[i])));
        if (!next.groups[i].open) ok = ok && needBefore() && CutOut(roll.rows, before, RowsRect(old, i));
    }
    if (level && !g.level.used) {
        g.level.used = true;
        g.level.height.Set(old.levelOn ? levelHeight : 0.0f);
        if (old.levelOn) ok = ok && needBefore() && CutOut(g.level.rows, before, old.level);
    }
    if (ok && (g.rolls[0].used || g.rolls[1].used)) {
        // From the first moving group down; the controls above it stay live.
        const int top = next.groups[g.rolls[0].used ? 0 : 1].top;
        RECT client{};
        GetClientRect(w.hwnd, &client);
        ok = ShowCover(g.rows, {0, top, next.width, (std::max)({static_cast<int>(client.bottom), old.height, next.height})});
    }
    if (ok && g.level.used) ok = ShowCover(g.levelCover, next.level);
    if (!ok) {
        ClearRows();
        return false;
    }
    g.active = true;
    g.shape = next;
    return true;
}

// What the opening rows look like, cut out of the content.
static bool CutOpenRows() {
    bool ok = true;
    for (int i = 0; i < 2; ++i)
        if (g.rolls[i].used && g.shape.groups[i].open) ok = ok && CutOut(g.rolls[i].rows, g.content, RowsRect(g.shape, i));
    if (g.level.used && g.shape.levelOn) ok = ok && CutOut(g.level.rows, g.content, g.shape.level);
    return ok;
}

void RunRows() {
    if (!DrawContent(g.content, w.cards, g.shape.width, g.shape.height) || !CutOpenRows()) {
        const int height = g.shape.height;
        ClearRows();
        SizeWindow(height);
        return;
    }
    // The way starts once the pictures are drawn, or its first part would be skipped.
    const ULONGLONG now = MotionClock();
    for (int i = 0; i < 2; ++i)
        if (g.rolls[i].used) g.rolls[i].height.Go(static_cast<float>(OpenHeight(g.shape.groups[i])), now, kRowsMs);
    if (g.level.used) g.level.height.Go(g.shape.levelOn ? static_cast<float>(g.shape.level.bottom - g.shape.level.top) : 0.0f, now, kRowsMs);
    ShowFrame(now);
    NeedFrame();
}

bool RowsFrame() {
    if (!g.active) return false;
    if (IsIconic(w.hwnd)) {
        // Laid out again when it comes back.
        ClearRows();
        w.layoutStale = true;
        return false;
    }
    const ULONGLONG now = MotionClock();
    if (!Moving(now)) {
        FinishRows();
        return false;
    }
    ShowFrame(now);
    return true;
}

void RefreshInRows(HWND ctl) {
    if (!g.active || !g.content || !(GetWindowLongPtrW(ctl, GWL_STYLE) & WS_VISIBLE)) return;
    RECT rc{};
    GetWindowRect(ctl, &rc);
    MapWindowPoints(nullptr, w.hwnd, reinterpret_cast<POINT*>(&rc), 2);
    PrintControl(g.content.Dc(), ctl, rc);
    RECT both{};
    bool inRows = g.level.used && g.shape.levelOn && IntersectRect(&both, &rc, &g.shape.level);
    for (int i = 0; i < 2; ++i) {
        const RECT rows = RowsRect(g.shape, i);
        inRows = inRows || (g.rolls[i].used && g.shape.groups[i].open && IntersectRect(&both, &rc, &rows));
    }
    if (inRows) CutOpenRows();
}

bool ShowAtOnce() {
    RECT client{};
    GetClientRect(w.hwnd, &client);
    Picture all;
    if (!IsWindowVisible(w.hwnd) || IsIconic(w.hwnd) || IsHighContrast() || !DrawContent(all, w.cards, client.right, client.bottom))
        return false;
    // Not clipped by the controls: their pixels are part of the picture.
    HDC dc = GetDCEx(w.hwnd, nullptr, DCX_CACHE);
    if (!dc) return false;
    BitBlt(dc, 0, 0, client.right, client.bottom, all.Dc(), 0, 0, SRCCOPY);
    ReleaseDC(w.hwnd, dc);
    RedrawWindow(w.hwnd, nullptr, nullptr, RDW_VALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
    return true;
}

void FinishRows() {
    if (!g.active || !w.hwnd) return;
    // Past every motion: the final size and the last picture.
    ShowFrame(MotionClock() + kRowsMs);
#ifdef ADMUTIFY_REVIEW
    if (g_beforeHandOver) g_beforeHandOver();
#endif
    // The covers go without a trace. Letting Windows uncover the controls would make them all draw themselves one
    // after the other, which shows as a flash.
    for (const Cover* cover : {&g.rows, &g.levelCover})
        if (cover->hwnd)
            SetWindowPos(cover->hwnd, nullptr, 0, 0, 0, 0,
                         SWP_HIDEWINDOW | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    const bool shown = ShowAtOnce();
    ClearRows();
    if (!shown) RedrawWindow(w.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    RedrawWindow(w.hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
}

void ClearRows() {
    g.active = false;
    g.expanding = false;
    for (Cover* cover : {&g.rows, &g.levelCover}) {
        const HWND h = cover->hwnd;
        cover->hwnd = nullptr;
        if (h && IsWindow(h)) DestroyWindow(h);
        cover->frame.Clear();
    }
    for (Roll* roll : {&g.rolls[0], &g.rolls[1], &g.level}) {
        roll->used = false;
        roll->height.Set(0);
        roll->rows.Clear();
    }
    g.content.Clear();
}

void ForgetRows() {
    ClearRows();
    g_last = {};
}

#ifdef ADMUTIFY_REVIEW
bool RowsMoving() { return g.active; }

void OnRowsHandOver(std::function<void()> look) { g_beforeHandOver = std::move(look); }

float LevelRowNow() {
    if (!g.level.used) return g_last.levelOn ? 1.0f : 0.0f;
    return g.level.height.At(MotionClock()) / static_cast<float>(g.shape.level.bottom - g.shape.level.top);
}
#endif

}  // namespace settings_ui
