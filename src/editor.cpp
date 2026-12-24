#include "editor.h"
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <cairo/cairo-xlib.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace light
{
namespace
{
// Palette inspired by quando.tonypitony.ovh: obsidian canvas, recessed wells,
// elevated secondary pills, warm station-board amber (#fcbb00), and crisp teal (#46ecd5).
constexpr int kBg = 0x141518;
constexpr int kWell = 0x0d0e11;
constexpr int kCard = 0x18191e;
constexpr int kSecondary = 0x303138;
constexpr int kTrack = 0x26272e;
constexpr int kWhite = 0xf5f5f7;
constexpr int kMuted = 0xadadb9;
constexpr int kDim = 0x6c6d78;
constexpr int kAmber = 0xfcbb00;
constexpr int kAmberDark = 0x211906;
constexpr int kOrange = 0xfb923c;
constexpr int kTeal = 0x46ecd5;
constexpr int kTealDark = 0x06201d;
constexpr double kPi = 3.14159265358979323846;

struct Control
{
    const char* name;
    float lo, hi, initial, step;
    const char* format;
    const char* choices[4]{};
};

constexpr Control kControls[10] = {
    {"ON", 0, 1, 1, 1, nullptr},
    {"THRESHOLD", -60, 0, -20, .1f, "%.1f dB"},
    {"INTENSITY", 1, 10, 4, .01f, "%.2f:1"},
    {"SHARPNESS", 0, 20, 10, .1f, "%.1f"},
    {"S BAND", 0, 3, 2, 1, nullptr, {"Low-Hi", "Mid-Hi", "High", "Hi-End"}},
    {"QUALITY", 0, 3, 1, 1, nullptr, {"1×", "2×", "4×", "8×"}},
    {"MIX", 0, 100, 100, .1f, "%.1f %%"},
    {"MAKE UP", -10, 20, 0, .1f, "%+.1f dB"},
    {"MONITOR", 0, 2, 0, 1, nullptr, {"Normal", "Diff", "Filter"}},
    {"BYPASS", 0, 1, 0, 1, nullptr},
};

constexpr int kTabOrder[10] = {0, 9, 1, 2, 3, 6, 7, 4, 5, 8};

struct Rect
{
    double x, y, w, h;
    bool contains(double px, double py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

constexpr Rect kBtnOn{362, 20, 58, 28};
constexpr Rect kBtnBypass{424, 20, 72, 28};
constexpr Rect kHeaderPill{358, 16, 142, 36};
constexpr Rect kHeroCard{20, 68, 480, 100};
constexpr Rect kSpecBox{266, 80, 222, 76};

struct KnobGeom
{
    int param;
    double cx, cy, r;
    int accent;
};
constexpr KnobGeom kKnobs[3] = {
    {1, 102, 220, 28, kAmber},
    {2, 260, 220, 28, kAmber},
    {3, 418, 220, 28, kTeal},
};

struct SliderGeom
{
    int param;
    Rect box;
    Rect track;
    int accent;
};
constexpr SliderGeom kSliders[2] = {
    {6, {20, 282, 230, 44}, {28, 308, 214, 6}, kTeal},
    {7, {270, 282, 230, 44}, {278, 308, 214, 6}, kAmber},
};

struct SegGeom
{
    int param;
    Rect tray;
    int count;
    int accent;
};
constexpr SegGeom kSegs[3] = {
    {4, {20, 354, 192, 36}, 4, kTeal},
    {5, {222, 354, 126, 36}, 4, kAmber},
    {8, {358, 354, 142, 36}, 3, kAmber},
};

constexpr float kBandRanges[4][2] = {{700.f, 6400.f}, {1200.f, 6400.f}, {3000.f, 13500.f}, {3000.f, 20000.f}};

bool isKnob(int idx)
{
    return idx == 1 || idx == 2 || idx == 3;
}
bool isSlider(int idx)
{
    return idx == 6 || idx == 7;
}

int hitTest(double x, double y)
{
    if (kBtnOn.contains(x, y))
        return 0;
    if (kBtnBypass.contains(x, y))
        return 9;
    if (kSpecBox.contains(x, y))
        return 4;
    for (const auto& k : kKnobs)
    {
        double dx = x - k.cx, dy = y - k.cy;
        if (dx * dx + dy * dy <= (k.r + 14) * (k.r + 14) || (std::abs(dx) <= 56 && y >= k.cy - 34 && y <= k.cy + 50))
            return k.param;
    }
    for (const auto& s : kSliders)
        if (s.box.contains(x, y))
            return s.param;
    for (const auto& sg : kSegs)
        if (sg.tray.contains(x, y))
            return sg.param;
    return -1;
}

float lr4BandMag(float f, float fL, float fH)
{
    float rL = f / fL, rL4 = rL * rL * rL * rL;
    float rH = f / fH, rH4 = rH * rH * rH * rH;
    return (rL4 / (1.f + rL4)) * (1.f / (1.f + rH4));
}

void roundedPath(cairo_t* cr, Rect r, double rad)
{
    double x = r.x, y = r.y, w = r.w, h = r.h;
    rad = std::min(rad, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -kPi * 0.5, 0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0, kPi * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, kPi * 0.5, kPi);
    cairo_arc(cr, x + rad, y + rad, rad, kPi, kPi * 1.5);
    cairo_close_path(cr);
}
} // namespace

struct Editor::WindowData
{
    Display* display;
    Window child;
    cairo_surface_t* surface;
};

bool Editor::open(uintptr_t parent)
{
    if (!parent || window)
        return false;
    auto d = XOpenDisplay(nullptr);
    if (!d)
        return false;
    XWindowAttributes attr{};
    if (!XGetWindowAttributes(d, parent, &attr))
    {
        XCloseDisplay(d);
        return false;
    }
    auto child = XCreateSimpleWindow(d, parent, 0, 0, width, height, 0, 0, kBg);
    XSelectInput(d, child,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask |
                     KeyPressMask | FocusChangeMask);
    auto embed = XInternAtom(d, "_XEMBED_INFO", False);
    unsigned long info[] = {0, 1};
    XChangeProperty(d, child, embed, embed, 32, PropModeReplace, reinterpret_cast<unsigned char*>(info), 2);
    window = new WindowData{d, child, cairo_xlib_surface_create(d, child, attr.visual, width, height)};
    XMapWindow(d, child);
    dirty = true;
    idle();
    return true;
}

uintptr_t Editor::handle() const
{
    return window ? window->child : 0;
}

void Editor::close()
{
    if (!window)
        return;
    if (drag >= 0)
        gesture(drag, false);
    drag = focus = hover = -1;
    cairo_surface_destroy(window->surface);
    XDestroyWindow(window->display, window->child);
    XCloseDisplay(window->display);
    delete window;
    window = nullptr;
}

void Editor::set(int i, float v)
{
    if (i < 0 || i > 10 || !std::isfinite(v))
        return;
    v = i == 10 ? std::round(std::clamp(v, 0.f, 100.f) * 10) / 10
                : std::clamp(v, kControls[i].lo, kControls[i].hi);
    if (values[i] != v)
    {
        values[i] = v;
        dirty = true;
    }
}

void Editor::change(int i, float v)
{
    const auto& c = kControls[i];
    v = std::clamp(std::round(v / c.step) * c.step, c.lo, c.hi);
    if (values[i] == v)
        return;
    if (drag < 0)
        gesture(i, true);
    set(i, v);
    write(i, v);
    if (drag < 0)
        gesture(i, false);
}

void Editor::idle()
{
    if (!window)
        return;
    auto d = window->display;
    auto setSlider = [&](int param, double sx) {
        for (const auto& s : kSliders)
        {
            if (s.param != param)
                continue;
            const auto& c = kControls[param];
            double norm = std::clamp((sx - s.track.x) / s.track.w, 0.0, 1.0);
            change(param, float(c.lo + (c.hi - c.lo) * norm));
        }
    };
    while (XPending(d))
    {
        XEvent e;
        XNextEvent(d, &e);
        if (e.type == Expose)
            dirty = true;
        if (e.type == FocusOut)
        {
            focus = -1;
            dirty = true;
        }
        if (e.type == LeaveNotify && hover != -1)
        {
            hover = -1;
            dirty = true;
        }
        if (e.type == MotionNotify)
        {
            if (drag >= 0)
            {
                if (isKnob(drag))
                {
                    const auto& c = kControls[drag];
                    double sens = (e.xmotion.state & ShiftMask) ? 450.0 : 150.0;
                    double delta = (double(dragStartY) - e.xmotion.y) / sens;
                    change(drag, float(dragStartVal + delta * (c.hi - c.lo)));
                }
                else if (isSlider(drag))
                {
                    setSlider(drag, e.xmotion.x);
                }
            }
            else
            {
                int h = hitTest(e.xmotion.x, e.xmotion.y);
                if (h != hover)
                {
                    hover = h;
                    dirty = true;
                }
            }
        }
        if (e.type == ButtonPress && drag < 0)
        {
            auto b = e.xbutton;
            int i = hitTest(b.x, b.y);
            if (i < 0)
                continue;
            XSetInputFocus(d, window->child, RevertToParent, b.time);
            focus = i;
            dirty = true;
            const auto& c = kControls[i];
            if (b.button == 3)
                change(i, c.initial);
            if (b.button == 4 || b.button == 5)
            {
                float mult = (c.step <= .01f) ? 10.f : 1.f;
                change(i, values[i] + (b.button == 4 ? 1.f : -1.f) * c.step * mult);
            }
            if (b.button != 1)
                continue;
            if (i == 0 || i == 9)
                change(i, values[i] >= .5f ? 0.f : 1.f);
            else if (isKnob(i))
            {
                drag = i;
                dragStartY = b.y;
                dragStartVal = values[i];
                gesture(i, true);
            }
            else if (isSlider(i))
            {
                drag = i;
                gesture(i, true);
                setSlider(i, b.x);
            }
            else if (kSpecBox.contains(b.x, b.y))
            {
                change(4, float((int(std::lround(values[4])) + 1) % 4));
            }
            else
            {
                for (const auto& sg : kSegs)
                {
                    if (sg.param != i)
                        continue;
                    int j = std::clamp(int(std::floor((b.x - sg.tray.x) * sg.count / sg.tray.w)), 0, sg.count - 1);
                    change(i, float(j));
                }
            }
        }
        if (e.type == ButtonRelease && e.xbutton.button == 1 && drag >= 0)
        {
            gesture(drag, false);
            drag = -1;
        }
        if (e.type == KeyPress && drag < 0)
        {
            auto key = XLookupKeysym(&e.xkey, 0);
            if (key == XK_Tab)
            {
                int pos = int(std::find(kTabOrder, kTabOrder + 10, focus) - kTabOrder);
                focus = kTabOrder[pos == 10 ? 0 : (pos + (e.xkey.state & ShiftMask ? 9 : 1)) % 10];
                dirty = true;
            }
            if (focus < 0)
                continue;
            const auto& c = kControls[focus];
            float mult = !c.format ? 1.f : ((e.xkey.state & ShiftMask) ? 1.f : (c.step <= .01f ? 10.f : 5.f));
            if (key == XK_Left || key == XK_Down)
                change(focus, values[focus] - c.step * mult);
            if (key == XK_Right || key == XK_Up)
                change(focus, values[focus] + c.step * mult);
            if (key == XK_space && !c.format)
                change(focus, values[focus] >= c.hi ? 0.f : values[focus] + 1.f);
            if (key == XK_Home)
                change(focus, c.initial);
        }
    }
    if (dirty)
        paint();
}

void Editor::paint()
{
    auto cr = cairo_create(window->surface);
    cairo_push_group(cr);

    auto setColor = [&](int rgb, double a = 1.0) {
        cairo_set_source_rgba(cr, ((rgb >> 16) & 255) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255., a);
    };
    auto fillRound = [&](Rect r, double rad, int rgb, double a = 1.0) {
        setColor(rgb, a);
        roundedPath(cr, r, rad);
        cairo_fill(cr);
    };
    auto strokeRound = [&](Rect r, double rad, int rgb, double a, double lw = 1.0) {
        setColor(rgb, a);
        cairo_set_line_width(cr, lw);
        roundedPath(cr, {r.x + 0.5, r.y + 0.5, r.w - 1.0, r.h - 1.0}, rad);
        cairo_stroke(cr);
    };
    auto text = [&](const char* s, double x, double y, int rgb, double size, double align = 0, bool bold = false,
                    double a = 1.0) {
        cairo_select_font_face(cr, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                               bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, size);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, s, &ext);
        setColor(rgb, a);
        cairo_move_to(cr, std::round(x - align * ext.x_advance), std::round(y));
        cairo_show_text(cr, s);
        return ext.x_advance;
    };

    const bool isOn = values[0] >= .5f;
    const bool isBypass = values[9] >= .5f;
    const bool active = isOn && !isBypass;
    const float grDb = active ? values[10] : 0.f;
    const int bandIdx = std::clamp(int(std::lround(values[4])), 0, 3);
    const int modeIdx = std::clamp(int(std::lround(values[8])), 0, 2);

    // 1. Obsidian background + subtle warm radial wash.
    setColor(kBg);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);
    auto wash = cairo_pattern_create_radial(120, 0, 0, 120, 0, 260);
    cairo_pattern_add_color_stop_rgba(wash, 0, 0.988, 0.733, 0.0, 0.045);
    cairo_pattern_add_color_stop_rgba(wash, 1, 0.988, 0.733, 0.0, 0.0);
    cairo_set_source(cr, wash);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);
    cairo_pattern_destroy(wash);

    // 2. Header.
    text("SPLIT-BAND · 4 MS LOOKAHEAD", 20, 20, kAmber, 8.5, 0, true, 0.88);
    double tw = text("Light Deesser", 20, 44, kWhite, 21.0, 0, true);
    text(".", 20 + tw, 44, kAmber, 21.0, 0, true);

    fillRound(kHeaderPill, 10, kWell, 0.85);
    strokeRound(kHeaderPill, 10, kWhite, 0.10);
    if (isOn)
    {
        fillRound(kBtnOn, 7, kSecondary);
        strokeRound(kBtnOn, 7, kWhite, 0.12);
    }
    else if (hover == 0)
        fillRound(kBtnOn, 7, kWhite, 0.06);
    setColor(isOn ? kTeal : kDim);
    cairo_arc(cr, kBtnOn.x + 14, kBtnOn.y + 14, 3, 0, 2 * kPi);
    cairo_fill(cr);
    text(isOn ? "ON" : "OFF", kBtnOn.x + 36, kBtnOn.y + 18, isOn ? kWhite : kMuted, 10.5, 0.5, true);

    if (isBypass)
        fillRound(kBtnBypass, 7, kAmber);
    else if (hover == 9)
        fillRound(kBtnBypass, 7, kWhite, 0.06);
    text("BYPASS", kBtnBypass.x + kBtnBypass.w * 0.5, kBtnBypass.y + 18, isBypass ? kAmberDark : kMuted, 10.5, 0.5, true);

    setColor(kWhite, 0.11);
    cairo_rectangle(cr, 20, 58, width - 40, 1);
    cairo_fill(cr);

    // 3. Hero Card.
    fillRound(kHeroCard, 14, kWell, 0.90);
    strokeRound(kHeroCard, 14, kWhite, 0.10);
    text("S REDUCTION", 34, 88, kMuted, 9.0, 0, true);
    if (modeIdx == 1)
        text("DIFF MONITOR", 242, 88, kAmber, 8.5, 1.0, true);
    else if (modeIdx == 2)
        text("BAND MONITOR", 242, 88, kTeal, 8.5, 1.0, true);
    else if (isBypass)
        text("BYPASSED", 242, 88, kAmber, 8.5, 1.0, true);

    char buf[48];
    if (grDb >= 0.05f)
        std::snprintf(buf, sizeof(buf), "-%.1f", grDb);
    else
        std::snprintf(buf, sizeof(buf), "0.0");
    double gw = text(buf, 34, 126, grDb >= 0.05f ? kAmber : kWhite, 28.0, 0, true, active ? 1.0 : 0.45);
    text("dB", 34 + gw + 5, 125, kMuted, 12.0, 0, false);

    constexpr int kSegsCount = 28;
    const double barX = 34.0, barY = 136.0, pillW = 5.5, pillGap = 2.1;
    for (int i = 0; i < kSegsCount; ++i)
    {
        float segDb = (float(i) + 0.5f) * (24.f / float(kSegsCount));
        bool lit = active && grDb >= segDb;
        fillRound({barX + i * (pillW + pillGap), barY, pillW, 11.0}, 2.0, lit ? (segDb > 14.f ? kOrange : kAmber) : kTrack,
                  lit ? 1.0 : 0.85);
    }
    const char* scaleLabels[] = {"0", "6", "12", "18", "24"};
    for (int i = 0; i < 5; ++i)
    {
        double sx = barX + (i / 4.0) * (kSegsCount * (pillW + pillGap) - pillGap);
        text(scaleLabels[i], sx, 160, kDim, 8.5, i == 0 ? 0.0 : (i == 4 ? 1.0 : 0.5));
    }

    setColor(kWhite, 0.09);
    cairo_rectangle(cr, 256, 80, 1, 76);
    cairo_fill(cr);

    // Spectrum S-band dip graphic.
    {
        const double sx = kSpecBox.x, sy = kSpecBox.y, sw = kSpecBox.w, sh = kSpecBox.h;
        const float fMin = 200.f, fMax = 22000.f;
        const float logMin = std::log(fMin), logSpan = std::log(fMax) - logMin;
        const float gridF[] = {500, 1000, 3000, 6000, 13000};
        const char* gridL[] = {"500", "1k", "3k", "6k", "13k"};
        for (int i = 0; i < 5; ++i)
        {
            double gx = sx + sw * (std::log(gridF[i]) - logMin) / logSpan;
            setColor(kWhite, 0.05);
            cairo_rectangle(cr, std::round(gx), sy + 2, 1, sh - 16);
            cairo_fill(cr);
            text(gridL[i], gx, sy + sh - 3, kDim, 8.0, 0.5);
        }

        const float fL = kBandRanges[bandIdx][0], fH = kBandRanges[bandIdx][1];
        const double baseY = sy + 24.0, maxDipPx = sh - 39.0;
        const float dipNorm = std::min(1.f, grDb / 24.f);
        setColor(kWhite, 0.14);
        cairo_rectangle(cr, sx, baseY, sw, 1);
        cairo_fill(cr);

        constexpr int kPts = 96;
        // Teal band fill & stroke
        cairo_new_path(cr);
        cairo_move_to(cr, sx, baseY);
        for (int i = 0; i <= kPts; ++i)
        {
            float u = float(i) / float(kPts);
            float m = lr4BandMag(fMin * std::exp(u * logSpan), fL, fH);
            cairo_line_to(cr, sx + u * sw, baseY - m * 10.0);
        }
        cairo_line_to(cr, sx + sw, baseY);
        cairo_close_path(cr);
        setColor(kTeal, hover == 4 ? 0.18 : 0.12);
        cairo_fill(cr);

        cairo_new_path(cr);
        for (int i = 0; i <= kPts; ++i)
        {
            float u = float(i) / float(kPts);
            float m = lr4BandMag(fMin * std::exp(u * logSpan), fL, fH);
            double px = sx + u * sw, py = baseY - m * 10.0;
            if (i == 0)
                cairo_move_to(cr, px, py);
            else
                cairo_line_to(cr, px, py);
        }
        setColor(kTeal, active ? 0.85 : 0.35);
        cairo_set_line_width(cr, 1.4);
        cairo_stroke(cr);

        if (active && dipNorm > 0.002f)
        {
            cairo_new_path(cr);
            cairo_move_to(cr, sx, baseY);
            for (int i = 0; i <= kPts; ++i)
            {
                float u = float(i) / float(kPts);
                float m = lr4BandMag(fMin * std::exp(u * logSpan), fL, fH);
                cairo_line_to(cr, sx + u * sw, baseY + m * dipNorm * maxDipPx);
            }
            cairo_line_to(cr, sx + sw, baseY);
            cairo_close_path(cr);
            setColor(kAmber, 0.22);
            cairo_fill(cr);

            cairo_new_path(cr);
            for (int i = 0; i <= kPts; ++i)
            {
                float u = float(i) / float(kPts);
                float m = lr4BandMag(fMin * std::exp(u * logSpan), fL, fH);
                double px = sx + u * sw, py = baseY + m * dipNorm * maxDipPx;
                if (i == 0)
                    cairo_move_to(cr, px, py);
                else
                    cairo_line_to(cr, px, py);
            }
            setColor(kAmber, 0.95);
            cairo_set_line_width(cr, 1.8);
            cairo_stroke(cr);
        }

        const char* bandCap[] = {"700 – 6.4k Hz", "1.2 – 6.4k Hz", "3 – 13.5k Hz", "3 – 20k Hz"};
        text("S BAND", sx + 2, sy + 9, kDim, 8.0, 0.0, true);
        text(bandCap[bandIdx], sx + sw - 2, sy + 9, kTeal, 8.5, 1.0, true, 0.92);
    }

    // 4. Primary 3 Arc-Knobs.
    constexpr double kStartAng = 135.0 * kPi / 180.0;
    constexpr double kSweep = 270.0 * kPi / 180.0;
    for (const auto& k : kKnobs)
    {
        const auto& c = kControls[k.param];
        float v = values[k.param];
        double norm = std::clamp(double((v - c.lo) / (c.hi - c.lo)), 0.0, 1.0);
        bool focused = (focus == k.param || drag == k.param);
        bool hovered = (hover == k.param);

        if (focused || hovered)
        {
            Rect card{k.cx - 66, k.cy - 44, 132, 96};
            fillRound(card, 12, kWhite, focused ? 0.045 : 0.025);
            if (focused)
                strokeRound(card, 12, k.accent, 0.35);
        }

        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_width(cr, 4.0);
        setColor(kTrack);
        cairo_arc(cr, k.cx, k.cy, k.r, kStartAng, kStartAng + kSweep);
        cairo_stroke(cr);

        if (norm > 0.002)
        {
            setColor(k.accent, active ? 1.0 : 0.40);
            cairo_arc(cr, k.cx, k.cy, k.r, kStartAng, kStartAng + norm * kSweep);
            cairo_stroke(cr);
        }

        double capR = k.r - 7.0;
        auto grad = cairo_pattern_create_linear(k.cx, k.cy - capR, k.cx, k.cy + capR);
        cairo_pattern_add_color_stop_rgb(grad, 0, 0.135, 0.140, 0.165);
        cairo_pattern_add_color_stop_rgb(grad, 1, 0.075, 0.078, 0.095);
        cairo_set_source(cr, grad);
        cairo_arc(cr, k.cx, k.cy, capR, 0, 2 * kPi);
        cairo_fill(cr);
        cairo_pattern_destroy(grad);
        setColor(kWhite, hovered || focused ? 0.24 : 0.13);
        cairo_set_line_width(cr, 1.0);
        cairo_arc(cr, k.cx, k.cy, capR, 0, 2 * kPi);
        cairo_stroke(cr);

        double ang = kStartAng + norm * kSweep;
        setColor(focused ? k.accent : kWhite, active ? 0.95 : 0.5);
        cairo_set_line_width(cr, 2.2);
        cairo_move_to(cr, k.cx + std::cos(ang) * (capR - 10.0), k.cy + std::sin(ang) * (capR - 10.0));
        cairo_line_to(cr, k.cx + std::cos(ang) * (capR - 2.5), k.cy + std::sin(ang) * (capR - 2.5));
        cairo_stroke(cr);

        std::snprintf(buf, sizeof(buf), c.format, v);
        text(buf, k.cx, k.cy + 40, kWhite, 12.0, 0.5, true);
        text(c.name, k.cx, k.cy - 34, focused ? k.accent : kMuted, 8.8, 0.5, true);
    }

    setColor(kWhite, 0.08);
    cairo_rectangle(cr, 20, 276, width - 40, 1);
    cairo_fill(cr);

    // 5. Mix & Make Up Sliders.
    for (const auto& s : kSliders)
    {
        const auto& c = kControls[s.param];
        float v = values[s.param];
        double norm = std::clamp(double((v - c.lo) / (c.hi - c.lo)), 0.0, 1.0);
        bool focused = (focus == s.param || drag == s.param);
        bool hovered = (hover == s.param);

        fillRound(s.box, 10, kCard, hovered || focused ? 1.0 : 0.65);
        strokeRound(s.box, 10, focused ? s.accent : kWhite, focused ? 0.45 : 0.08);
        text(c.name, s.box.x + 10, s.box.y + 16, focused ? s.accent : kMuted, 8.8, 0, true);
        std::snprintf(buf, sizeof(buf), c.format, v);
        text(buf, s.box.x + s.box.w - 10, s.box.y + 16, kWhite, 11.5, 1.0, true);

        fillRound(s.track, 3, kWell);
        if (s.param == 7)
        {
            double zeroX = s.track.x + s.track.w * ((0.0 - c.lo) / (c.hi - c.lo));
            double valX = s.track.x + s.track.w * norm;
            double fw = std::abs(valX - zeroX);
            if (fw > 1.0)
                fillRound({std::min(zeroX, valX), s.track.y, fw, s.track.h}, 3, s.accent, active ? 0.95 : 0.40);
            setColor(kWhite, 0.25);
            cairo_rectangle(cr, std::round(zeroX), s.track.y - 2, 1, s.track.h + 4);
            cairo_fill(cr);
        }
        else
        {
            double fw = s.track.w * norm;
            if (fw > 1.0)
                fillRound({s.track.x, s.track.y, fw, s.track.h}, 3, s.accent, active ? 0.95 : 0.40);
        }

        double tx = s.track.x + s.track.w * norm, ty = s.track.y + s.track.h * 0.5;
        setColor(kWhite);
        cairo_arc(cr, tx, ty, 5.5, 0, 2 * kPi);
        cairo_fill(cr);
        setColor(kBg);
        cairo_arc(cr, tx, ty, 2.2, 0, 2 * kPi);
        cairo_fill(cr);
    }

    // 6. Footer Segmented Trays.
    for (const auto& sg : kSegs)
    {
        const auto& c = kControls[sg.param];
        int selected = std::clamp(int(std::lround(values[sg.param])), 0, sg.count - 1);
        bool focused = (focus == sg.param);
        text(c.name, sg.tray.x + 2, sg.tray.y - 6, focused ? sg.accent : kMuted, 8.8, 0, true);
        fillRound(sg.tray, 10, kWell, 0.90);
        strokeRound(sg.tray, 10, focused ? sg.accent : kWhite, focused ? 0.40 : 0.10);

        double pad = 3.0, segW = (sg.tray.w - 2 * pad) / sg.count;
        for (int j = 0; j < sg.count; ++j)
        {
            Rect cell{sg.tray.x + pad + j * segW, sg.tray.y + pad, segW, sg.tray.h - 2 * pad};
            bool isSel = (j == selected);
            bool strongAccent = isSel && sg.param == 8 && j > 0;
            if (strongAccent)
            {
                fillRound(cell, 7, j == 2 ? kTeal : kAmber);
                text(c.choices[j], cell.x + cell.w * 0.5, cell.y + 19, j == 2 ? kTealDark : kAmberDark, 10.0, 0.5, true);
            }
            else if (isSel)
            {
                fillRound(cell, 7, kSecondary);
                strokeRound(cell, 7, kWhite, 0.12);
                fillRound({cell.x + cell.w * 0.5 - 7.0, cell.y + cell.h - 3.5, 14.0, 2.0}, 1.0, sg.accent, 0.95);
                text(c.choices[j], cell.x + cell.w * 0.5, cell.y + 18, kWhite, 10.0, 0.5, true);
            }
            else
            {
                text(c.choices[j], cell.x + cell.w * 0.5, cell.y + 18, kMuted, 10.0, 0.5, false);
            }
        }
    }

    cairo_pop_group_to_source(cr);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(window->surface);
    XFlush(window->display);
    dirty = false;
}
} // namespace light
