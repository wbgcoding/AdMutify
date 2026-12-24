#include "settings_ui.h"

#include <cstdio>
#include <vector>

#include "app.h"
#include "theme.h"
#include "util.h"

namespace settings_ui {

// Set while Layout only measures the window for another DPI (WM_GETDPISCALEDSIZE): nothing is moved or shown.
static bool g_measuring = false;
// Frame of a choice box around its field (box height minus field height) at the DPI being measured.
static int g_measureComboFrame = 0;

// What Layout wants for its controls. Nothing is touched until the final positions are known, so each control makes at
// most one step and an unchanged one none at all.
struct PlannedControl {
    int id = 0;
    RECT rc{};
    bool placed = false;
    bool show = true;
    bool setShow = false;
};
static std::vector<PlannedControl> g_plan;

static PlannedControl& Plan(int id) {
    for (PlannedControl& p : g_plan)
        if (p.id == id) return p;
    g_plan.push_back({id});
    return g_plan.back();
}

static void Place(int id, int x, int y, int cx, int cy) {
    PlannedControl& p = Plan(id);
    p.rc = {x, y, x + cx, y + cy};
    p.placed = true;
}

static RECT ControlRect(HWND ctl) {
    RECT rc{};
    GetWindowRect(ctl, &rc);
    MapWindowPoints(nullptr, w.hwnd, reinterpret_cast<POINT*>(&rc), 2);
    return rc;
}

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

// Off in the most compact layout, where every pixel of height counts.
static bool g_tallCombos = true;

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
static int ComboFrame() {
    RECT box{};
    GetWindowRect(Ctl(IDC_LANGUAGE), &box);
    const int field = static_cast<int>(SendMessageW(Ctl(IDC_LANGUAGE), CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
    return std::max(0, static_cast<int>(box.bottom - box.top) - field);
}

static int TextWidth(HDC dc, HFONT font, int id) {
    wchar_t text[256];
    GetWindowTextW(Ctl(id), text, static_cast<int>(std::size(text)));
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &size);
    SelectObject(dc, old);
    return size.cx;
}

// Number of lines a label takes when it may wrap inside `width` pixels.
static int WrappedLines(HDC dc, HFONT font, int id, int width) {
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
static int TwoLineWidth(HDC dc, HFONT font, int id) {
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
static int WidestItem(HDC dc, HFONT font, const ComboDef& def) {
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
static bool MusicRowsShown() { return SendMessageW(Ctl(IDC_MODE_MUSIC), BM_GETCHECK, 0, 0) == BST_CHECKED; }

// The video level row only exists while the choice is "Lower Spotify".
static bool MediaLevelShown() {
    return SendMessageW(Ctl(IDC_MEDIA), CB_GETCURSEL, 0, 0) == static_cast<LRESULT>(MediaMode::Lower);
}

// Center: middle of the monitor under the cursor. KeepFit: same top-left, pulled back into the monitor the window is
// on. Keep: same top-left untouched, used after a DPI change where Windows already chose the spot; pulling the window
// back there would move it to the old monitor and flip the scaling again.
// density 0 is the normal layout; 1 to 3 tighten rows and gaps step by step while the window is taller than the
// monitor's work area (high scaling, large text, small screens).
constexpr int kMaxDensity = 3;
// From this density on the choice boxes, headings and the version line drop their extra height.
constexpr int kCompactDensity = 2;
// Shows or hides a row control.
static void ShowRow(int id, bool show) {
    PlannedControl& p = Plan(id);
    p.show = show;
    p.setShow = true;
}

// Carries out the planned positions and marks only what changed for repainting.
static void ApplyPlan() {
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
SIZE Layout(Placement placement, int density) {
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
    RowsShape shape;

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
    shape.choicesTop = y;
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
        shape.level = {x0 + lowerW, y, x0 + innerW, y + rowH};
        shape.levelOn = show;
        if (choices) y += rowH;
    }
    if (choices) {
        Place(IDC_MODE_MUSIC, x0, y, innerW, musicH);
        y += musicH;
    }
    {
        // Source, path and volume exist only while the music radio is selected.
        const bool show = choices && MusicRowsShown();
        shape.groups[0] = {y, 3 * rowH, show};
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
    shape.choicesHeight = y - shape.choicesTop;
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
        if (level) shape.groups[1] = {y, rowH, MediaLevelShown()};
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
    shape.density = density;
    shape.dpi = w.dpi;
    shape.width = clientW;
    shape.height = y;
    shape.premium = premium;
    shape.choices = choices;
    const bool soft = BeginRows(shape, placement == Placement::KeepFit);
    ApplyPlan();
    if (!soft) SetWindowPos(w.hwnd, nullptr, x, yy, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    // The cards are drawn by the window itself, below the controls.
    for (size_t i = 0; i < std::size(w.cards); ++i) {
        if (EqualRect(&w.shownCards[i], &w.cards[i])) continue;
        RECT changed{};
        UnionRect(&changed, &w.shownCards[i], &w.cards[i]);
        w.shownCards[i] = w.cards[i];
        // Rolling rows cover everything that changes.
        if (soft) continue;
        // The smoothed border reaches one pixel past the right and the bottom edge.
        InflateRect(&changed, 1, 1);
        RedrawWindow(w.hwnd, &changed, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    if (soft) RunRows();
    else if (GetUpdateRect(w.hwnd, nullptr, FALSE)) ShowAtOnce();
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

}  // namespace settings_ui
