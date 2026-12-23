#include "editor.h"
#import <Cocoa/Cocoa.h>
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
NSColor* rgbColor(int rgb)
{
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                               green:((rgb >> 8) & 255) / 255.0
                                blue:(rgb & 255) / 255.0
                               alpha:1.0];
}
} // namespace

struct Editor::WindowData
{
    NSView* view;
    NSTimer* timer;
};

struct EditorMacAccess
{
    static void draw(Editor* self, NSRect);
    static void mouse(Editor* self, int kind, int x, int y);
    static void scroll(Editor* self, int x, int y, double dy);
    static void key(Editor* self, unsigned short code, unsigned long mods);
    static void tick(Editor* self);
};
} // namespace light

@interface LightDeesserMacView : NSView
{
@public
    light::Editor* editor;
}
- (void)onTimer:(NSTimer*)timer;
@end

@implementation LightDeesserMacView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)dirtyRect
{
    if (editor)
        light::EditorMacAccess::draw(editor, dirtyRect);
}
- (void)mouseDown:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [[self window] makeFirstResponder:self];
    if (editor)
        light::EditorMacAccess::mouse(editor, 1, int(p.x), int(p.y));
}
- (void)mouseDragged:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 2, int(p.x), int(p.y));
}
- (void)mouseUp:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 3, int(p.x), int(p.y));
}
- (void)rightMouseDown:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 4, int(p.x), int(p.y));
}
- (void)scrollWheel:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor && event.scrollingDeltaY != 0)
        light::EditorMacAccess::scroll(editor, int(p.x), int(p.y), event.scrollingDeltaY);
}
- (void)keyDown:(NSEvent*)event
{
    if (editor)
        light::EditorMacAccess::key(editor, event.keyCode, event.modifierFlags);
}
- (void)onTimer:(NSTimer*)timer
{
    (void)timer;
    if (editor)
        light::EditorMacAccess::tick(editor);
}
@end

namespace light
{
void EditorMacAccess::draw(Editor* self, NSRect)
{
        auto box = [](int x, int y, int w, int h, int rgb) {
            [rgbColor(rgb) setFill];
            NSRectFill(NSMakeRect(x, y, w, h));
        };
        auto text = [](int x, int y, const char* s, int rgb, int size = 12, double align = 0, bool bold = false) {
            NSFont* font = bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
            NSDictionary* attrs = @{NSFontAttributeName : font, NSForegroundColorAttributeName : rgbColor(rgb)};
            NSString* str = [NSString stringWithUTF8String:s];
            NSSize sz = [str sizeWithAttributes:attrs];
            CGFloat dx = std::round(x - align * sz.width);
            CGFloat dy = std::round(y - font.ascender);
            [str drawAtPoint:NSMakePoint(dx, dy) withAttributes:attrs];
        };
        box(0, 0, Editor::width, Editor::height, bg);
        for (int i = 0; i < 5; ++i)
        {
            int h[] = {6, 14, 20, 10, 5};
            box(12 + 4 * i, 17 - h[i] / 2, 2, h[i], mint);
        }
        text(40, 22, "LIGHT DEESSER", ink, 14, 0, true);
        box(0, 35, Editor::width, 45, 0x101417);
        text(12, 53, "S REDUCTION", muted, 11, 0, true);
        char buf[40];
        float db = self->values[10];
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
            auto v = self->values[i];
            int y = c.y;
            if (c.hi == 1)
            {
                auto active = v >= .5f;
                int x = buttonX(i), w = i == 0 ? 44 : 71;
                box(x, y - 10, w, 20, active ? (i == 0 ? mint : amber) : track);
                text(x + w / 2, y + 4, i == 0 && !active ? "OFF" : c.name, active ? bg : ink, 11, .5, true);
                if (i == self->focus)
                    box(x, y + 11, w, 1, ink);
                continue;
            }
            text(12, y + 4, c.name, i == self->focus ? mint : ink);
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
        self->dirty = false;
    }

void EditorMacAccess::mouse(Editor* self, int kind, int x, int y)
    {
        auto slide = [&](int sx) {
            auto& c = controls[self->drag];
            self->change(self->drag, c.lo + (c.hi - c.lo) * (sx - left) / span);
        };
        if (kind == 1 && self->drag < 0)
        {
            int i = hit(x, y);
            if (i < 0)
                return;
            self->focus = i;
            self->dirty = true;
            auto& c = controls[i];
            if (c.hi == 1)
                self->change(i, 1 - self->values[i]);
            else if (c.format)
            {
                self->drag = i;
                self->gesture(i, true);
                slide(x);
            }
            else
                self->change(i, std::floor((x - left) * (c.hi + 1) / (400 - left)));
        }
        else if (kind == 2 && self->drag >= 0)
        {
            slide(x);
        }
        else if (kind == 3 && self->drag >= 0)
        {
            self->gesture(self->drag, false);
            self->drag = -1;
        }
        else if (kind == 4 && self->drag < 0)
        {
            int i = hit(x, y);
            if (i >= 0)
            {
                self->focus = i;
                self->change(i, controls[i].initial);
            }
        }
        self->idle();
    }

void EditorMacAccess::scroll(Editor* self, int x, int y, double dy)
    {
        if (self->drag >= 0)
            return;
        int i = hit(x, y);
        if (i < 0)
            return;
        self->focus = i;
        self->change(i, self->values[i] + (dy > 0 ? 1 : -1) * controls[i].step);
        self->idle();
    }

void EditorMacAccess::key(Editor* self, unsigned short code, unsigned long mods)
    {
        if (self->drag >= 0)
            return;
        if (code == 48) // Tab
        {
            int pos = int(std::find(order, order + 10, self->focus) - order);
            self->focus = order[pos == 10 ? 0 : (pos + (mods & NSEventModifierFlagShift ? 9 : 1)) % 10];
            self->dirty = true;
            self->idle();
            return;
        }
        if (self->focus < 0)
            return;
        auto& c = controls[self->focus];
        if (code == 123 || code == 125) // Left / Down
            self->change(self->focus, self->values[self->focus] - c.step);
        else if (code == 124 || code == 126) // Right / Up
            self->change(self->focus, self->values[self->focus] + c.step);
        else if (code == 49 && !c.format) // Space
            self->change(self->focus, self->values[self->focus] >= c.hi ? 0 : self->values[self->focus] + 1);
        else if (code == 115) // Home
            self->change(self->focus, c.initial);
        self->idle();
    }

void EditorMacAccess::tick(Editor* self)
{
    self->poll();
    self->idle();
}

bool Editor::open(uintptr_t parent)
{
    if (!parent || window)
        return false;
    NSView* parentView = reinterpret_cast<NSView*>(parent);
    LightDeesserMacView* view = [[LightDeesserMacView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
    if (!view)
        return false;
    window = new WindowData{view, nil};
    view->editor = this;
    [parentView addSubview:view];
    window->timer = [[NSTimer scheduledTimerWithTimeInterval:0.033
                                                      target:view
                                                    selector:@selector(onTimer:)
                                                    userInfo:nil
                                                     repeats:YES] retain];
    [[NSRunLoop mainRunLoop] addTimer:window->timer forMode:NSRunLoopCommonModes];
    dirty = true;
    idle();
    return true;
}

uintptr_t Editor::handle() const
{
    return window ? reinterpret_cast<uintptr_t>(window->view) : 0;
}

void Editor::close()
{
    if (!window)
        return;
    if (drag >= 0)
        gesture(drag, false);
    drag = focus = -1;
    if (window->timer)
    {
        [window->timer invalidate];
        [window->timer release];
    }
    if (window->view)
    {
        auto* view = static_cast<LightDeesserMacView*>(window->view);
        view->editor = nullptr;
        [view removeFromSuperview];
        [view release];
    }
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
    if (window && dirty)
        [window->view setNeedsDisplay:YES];
}

void Editor::paint()
{
    idle();
}
} // namespace light
