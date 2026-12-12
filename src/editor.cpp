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
constexpr int bg = 0x191e22, track = 0x394147, ink = 0xe9eeec, muted = 0xabb6ba, mint = 0x77debf,
              amber = 0xffb958;
constexpr int left = 105, span = 212;
struct Control
{
    const char* name;
    int y;
    float lo, hi, initial, step;
    const char* format;
    const char* choices[4]{};
};
constexpr Control controls[] = {{"ON", 17, 0, 1, 1, 1, nullptr},
                                {"Threshold", 96, -60, 0, -20, .1f, "%.1f dB"},
                                {"Intensity", 120, 1, 10, 4, .01f, "%.2f:1"},
                                {"Sharpness", 144, 0, 20, 10, .1f, "%.1f"},
                                {"S band", 222, 0, 3, 2, 1, nullptr, {"Low-Hi", "Mid-Hi", "High", "Hi-End"}},
                                {"Quality", 248, 0, 3, 1, 1, nullptr, {"1×", "2×", "4×", "8×"}},
                                {"Mix", 168, 0, 100, 100, .1f, "%.1f %%"},
                                {"Make Up", 192, -10, 20, 0, .1f, "%+.1f dB"},
                                {"Monitor", 274, 0, 2, 0, 1, nullptr, {"Normal", "Diff", "Filter"}},
                                {"BYPASS", 17, 0, 1, 0, 1, nullptr}};
constexpr int order[] = {0, 9, 1, 2, 3, 6, 7, 4, 5, 8};
int buttonX(int i)
{
    return i == 0 ? 281 : 329;
}
int hit(int x, int y)
{
    for (int i : order)
    {
        auto& c = controls[i];
        if (std::abs(y - c.y) > 10)
            continue;
        if (c.hi == 1)
        {
            if (x >= buttonX(i) && x < buttonX(i) + (i == 0 ? 44 : 71))
                return i;
        }
        else if (x >= left - 4 && x < (c.format ? left + span + 5 : 400))
            return i;
    }
    return -1;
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
    auto child = XCreateSimpleWindow(d, parent, 0, 0, width, height, 0, 0, bg);
    XSelectInput(d, child,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask | KeyPressMask |
                     FocusChangeMask);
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
    return window->child;
}

void Editor::close()
{
    if (!window)
        return;
    if (drag >= 0)
        gesture(drag, false);
    drag = focus = -1;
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
                : std::clamp(v, controls[i].lo, controls[i].hi);
    if (values[i] != v)
    {
        values[i] = v;
        dirty = true;
    }
}

void Editor::change(int i, float v)
{
    auto& c = controls[i];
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
    while (XPending(d))
    {
        XEvent e;
        XNextEvent(d, &e);
        auto slide = [&](int x) {
            auto& c = controls[drag];
            change(drag, c.lo + (c.hi - c.lo) * (x - left) / span);
        };
        if (e.type == Expose)
            dirty = true;
        if (e.type == FocusOut)
        {
            focus = -1;
            dirty = true;
        }
        if (e.type == ButtonPress && drag < 0)
        {
            auto b = e.xbutton;
            int i = hit(b.x, b.y);
            if (i < 0)
                continue;
            XSetInputFocus(d, window->child, RevertToParent, b.time);
            focus = i;
            dirty = true;
            auto& c = controls[i];
            if (b.button == 3)
                change(i, c.initial);
            if (b.button == 4 || b.button == 5)
                change(i, values[i] + (b.button == 4 ? 1 : -1) * c.step);
            if (b.button != 1)
                continue;
            if (c.hi == 1)
                change(i, 1 - values[i]);
            else if (c.format)
            {
                drag = i;
                gesture(i, true);
                slide(b.x);
            }
            else
                change(i, std::floor((b.x - left) * (c.hi + 1) / (400 - left)));
        }
        if (e.type == MotionNotify && drag >= 0)
            slide(e.xmotion.x);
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
                int pos = std::find(order, order + 10, focus) - order;
                focus = order[pos == 10 ? 0 : (pos + (e.xkey.state & ShiftMask ? 9 : 1)) % 10];
                dirty = true;
            }
            if (focus < 0)
                continue;
            auto& c = controls[focus];
            if (key == XK_Left || key == XK_Down)
                change(focus, values[focus] - c.step);
            if (key == XK_Right || key == XK_Up)
                change(focus, values[focus] + c.step);
            if (key == XK_space && !c.format)
                change(focus, values[focus] >= c.hi ? 0 : values[focus] + 1);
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
    auto color = [&](int rgb) {
        cairo_set_source_rgb(cr, (rgb >> 16) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255.);
    };
    auto box = [&](int x, int y, int w, int h, int rgb) {
        color(rgb);
        cairo_rectangle(cr, x, y, w, h);
        cairo_fill(cr);
    };
    auto text = [&](int x, int y, const char* s, int rgb, int size = 12, double align = 0,
                    bool bold = false) {
        cairo_select_font_face(cr, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                               bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, size);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, s, &ext);
        color(rgb);
        cairo_move_to(cr, std::round(x - align * ext.x_advance), y);
        cairo_show_text(cr, s);
    };
    box(0, 0, width, height, bg);
    for (int i = 0; i < 5; ++i)
    {
        int h[] = {6, 14, 20, 10, 5};
        box(12 + 4 * i, 17 - h[i] / 2, 2, h[i], mint);
    }
    text(40, 22, "LIGHT DEESSER", ink, 14, 0, true);
    box(0, 35, width, 45, 0x101417);
    text(12, 53, "S REDUCTION", muted, 11, 0, true);
    char buf[40];
    float db = values[10];
    std::snprintf(buf, sizeof buf, "%.1f dB", db);
    text(400, 55, buf, amber, 16, 1, true);
    for (int i = 0; i < 48; ++i)
        box(left + 4 * i, 44, 3, 11, i < db * 2 ? amber : track);
    for (int i = 0; i <= 4; ++i)
    {
        std::snprintf(buf, sizeof buf, "%d", 6 * i);
        text(left + 48 * i, 70, buf, muted, 10, .5);
    }
    box(12, 206, 388, 1, track);
    for (int i : order)
    {
        auto& c = controls[i];
        auto v = values[i];
        int y = c.y;
        if (c.hi == 1)
        {
            auto active = v >= .5f;
            int x = buttonX(i), w = i == 0 ? 44 : 71;
            box(x, y - 10, w, 20, active ? (i == 0 ? mint : amber) : track);
            text(x + w / 2, y + 4, i == 0 && !active ? "OFF" : c.name, active ? bg : ink, 11, .5, true);
            if (i == focus)
                box(x, y + 11, w, 1, ink);
            continue;
        }
        text(12, y + 4, c.name, i == focus ? mint : ink);
        if (c.format)
        {
            int x = left + std::lround((v - c.lo) * span / (c.hi - c.lo));
            box(left, y - 2, span, 4, track);
            box(left, y - 2, x - left, 4, mint);
            box(x - 2, y - 6, 5, 12, ink);
            std::snprintf(buf, sizeof buf, c.format, v);
            text(400, y + 4, buf, ink, 12, 1, true);
        }
        else
        {
            int n = int(c.hi) + 1;
            for (int j = 0; j < n; ++j)
            {
                int x = left + j * (400 - left) / n, w = left + (j + 1) * (400 - left) / n - x;
                bool selected = j == std::lround(v);
                box(x, y - 10, w - 2, 20, selected ? mint : track);
                text(x + w / 2 - 1, y + 4, c.choices[j], selected ? bg : ink, 11, .5, selected);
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
