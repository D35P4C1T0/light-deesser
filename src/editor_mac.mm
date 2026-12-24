#include "editor.h"
#import <Cocoa/Cocoa.h>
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

struct Control
{
    const char* name;
    float lo, hi, initial, step;
    const char* format;
    const char* choices[4]{};
};

// Parameter indices match VST3 / LV2 / AU (0..9 controls, 10 = S Gain Reduction meter).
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
    float x, y, w, h;
    bool contains(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

// Layout geometry (520 x 412)
constexpr Rect kBtnOn{362, 20, 58, 28};
constexpr Rect kBtnBypass{424, 20, 72, 28};
constexpr Rect kHeaderPill{358, 16, 142, 36};
constexpr Rect kHeroCard{20, 68, 480, 100};
constexpr Rect kSpecBox{266, 80, 222, 76};

// 3 primary rotary arc knobs (indices 1, 2, 3)
struct KnobGeom
{
    int param;
    float cx, cy, r;
    int accent;
};
constexpr KnobGeom kKnobs[3] = {
    {1, 102, 220, 28, kAmber},
    {2, 260, 220, 28, kAmber},
    {3, 418, 220, 28, kTeal},
};

// 2 horizontal pill sliders (indices 6, 7)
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

// 3 recessed segmented pill trays (indices 4, 5, 8)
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

int hitTest(float x, float y)
{
    if (kBtnOn.contains(x, y))
        return 0;
    if (kBtnBypass.contains(x, y))
        return 9;
    if (kSpecBox.contains(x, y))
        return 4;
    for (const auto& k : kKnobs)
    {
        float dx = x - k.cx, dy = y - k.cy;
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

NSColor* colorRGB(int rgb, CGFloat alpha = 1.0)
{
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                               green:((rgb >> 8) & 255) / 255.0
                                blue:(rgb & 255) / 255.0
                               alpha:alpha];
}

void setFillRGB(CGContextRef ctx, int rgb, CGFloat alpha = 1.0)
{
    CGContextSetRGBFillColor(ctx, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

void setStrokeRGB(CGContextRef ctx, int rgb, CGFloat alpha = 1.0)
{
    CGContextSetRGBStrokeColor(ctx, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0,
                               alpha);
}

void addRoundedRect(CGContextRef ctx, Rect r, CGFloat rad)
{
    CGPathRef p = CGPathCreateWithRoundedRect(CGRectMake(r.x, r.y, r.w, r.h), rad, rad, nullptr);
    CGContextAddPath(ctx, p);
    CGPathRelease(p);
}

void fillRounded(CGContextRef ctx, Rect r, CGFloat rad, int rgb, CGFloat alpha = 1.0)
{
    setFillRGB(ctx, rgb, alpha);
    addRoundedRect(ctx, r, rad);
    CGContextFillPath(ctx);
}

void strokeRounded(CGContextRef ctx, Rect r, CGFloat rad, int rgb, CGFloat alpha, CGFloat lw = 1.0)
{
    setStrokeRGB(ctx, rgb, alpha);
    CGContextSetLineWidth(ctx, lw);
    addRoundedRect(ctx, {r.x + 0.5f, r.y + 0.5f, r.w - 1.f, r.h - 1.f}, rad);
    CGContextStrokePath(ctx);
}

void drawText(const char* s, CGFloat x, CGFloat y, int rgb, CGFloat size, CGFloat align, NSFontWeight weight,
              bool tabular = false, CGFloat kern = 0.0, CGFloat alpha = 1.0)
{
    NSFont* font = tabular ? [NSFont monospacedDigitSystemFontOfSize:size weight:weight]
                           : [NSFont systemFontOfSize:size weight:weight];
    NSMutableDictionary* attrs = [NSMutableDictionary dictionaryWithObjectsAndKeys:
        font, NSFontAttributeName,
        colorRGB(rgb, alpha), NSForegroundColorAttributeName,
        @(kern), NSKernAttributeName,
        nil];
    NSString* str = [NSString stringWithUTF8String:s];
    NSSize sz = [str sizeWithAttributes:attrs];
    CGFloat dx = std::round(x - align * sz.width);
    CGFloat dy = std::round(y - font.ascender);
    [str drawAtPoint:NSMakePoint(dx, dy) withAttributes:attrs];
}

// Compute 4th-order LR4 bandpass magnitude squared at frequency f for band [fL, fH].
float lr4BandMag(float f, float fL, float fH)
{
    float rL = f / fL;
    float rL4 = rL * rL * rL * rL;
    float hp = rL4 / (1.f + rL4);
    float rH = f / fH;
    float rH4 = rH * rH * rH * rH;
    float lp = 1.f / (1.f + rH4);
    return hp * lp;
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
    static void mouse(Editor* self, int kind, float x, float y, unsigned long mods, int clicks);
    static void scroll(Editor* self, float x, float y, double dy);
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
- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    for (NSTrackingArea* area in [self trackingAreas])
        [self removeTrackingArea:area];
    NSTrackingArea* ta = [[[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                      NSTrackingInVisibleRect)
               owner:self
            userInfo:nil] autorelease];
    [self addTrackingArea:ta];
}
- (void)drawRect:(NSRect)dirtyRect
{
    if (editor)
        light::EditorMacAccess::draw(editor, dirtyRect);
}
- (void)mouseMoved:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 0, float(p.x), float(p.y), event.modifierFlags, 0);
}
- (void)mouseExited:(NSEvent*)event
{
    (void)event;
    if (editor)
        light::EditorMacAccess::mouse(editor, 5, -1, -1, 0, 0);
}
- (void)mouseDown:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [[self window] makeFirstResponder:self];
    if (editor)
        light::EditorMacAccess::mouse(editor, 1, float(p.x), float(p.y), event.modifierFlags, int(event.clickCount));
}
- (void)mouseDragged:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 2, float(p.x), float(p.y), event.modifierFlags, 0);
}
- (void)mouseUp:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 3, float(p.x), float(p.y), event.modifierFlags, 0);
}
- (void)rightMouseDown:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor)
        light::EditorMacAccess::mouse(editor, 4, float(p.x), float(p.y), event.modifierFlags, 1);
}
- (void)scrollWheel:(NSEvent*)event
{
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (editor && event.scrollingDeltaY != 0)
        light::EditorMacAccess::scroll(editor, float(p.x), float(p.y), event.scrollingDeltaY);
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
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);

    const bool isOn = self->values[0] >= .5f;
    const bool isBypass = self->values[9] >= .5f;
    const bool active = isOn && !isBypass;
    const float grDb = active ? self->values[10] : 0.f;
    const int bandIdx = std::clamp(int(std::lround(self->values[4])), 0, 3);
    const int modeIdx = std::clamp(int(std::lround(self->values[8])), 0, 2);

    // 1. Obsidian background canvas (#141518).
    setFillRGB(ctx, kBg);
    CGContextFillRect(ctx, CGRectMake(0, 0, Editor::width, Editor::height));

    // Subtle top ambient warm radial wash (ultra-restrained, editorial depth).
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGFloat washColors[] = {0.988, 0.733, 0.0, 0.045, 0.988, 0.733, 0.0, 0.0};
    CGGradientRef wash = CGGradientCreateWithColorComponents(cs, washColors, nullptr, 2);
    CGContextDrawRadialGradient(ctx, wash, CGPointMake(120, 0), 0, CGPointMake(120, 0), 260, 0);
    CGGradientRelease(wash);
    CGColorSpaceRelease(cs);

    // 2. Header (quando.tonypitony.ovh style: tiny amber kicker + bold tight-tracked title with amber dot).
    drawText("SPLIT-BAND · 4 MS LOOKAHEAD", 20, 20, kAmber, 8.5, 0, NSFontWeightSemibold, false, 0.9, 0.88);
    drawText("Light Deesser", 20, 44, kWhite, 21.0, 0, NSFontWeightBold, false, -0.9);
    // Signature amber punctuation mark echoing "Tra quanto passa?"
    NSFont* titleFont = [NSFont systemFontOfSize:21.0 weight:NSFontWeightBold];
    NSSize titleSz = [@"Light Deesser" sizeWithAttributes:@{NSFontAttributeName : titleFont, NSKernAttributeName : @(-0.9)}];
    drawText(".", 20 + titleSz.width - 1.0, 44, kAmber, 21.0, 0, NSFontWeightBold, false, 0.0);

    // Header right recessed pill container: ON/OFF + BYPASS.
    fillRounded(ctx, kHeaderPill, 10, kWell, 0.85);
    strokeRounded(ctx, kHeaderPill, 10, kWhite, 0.10);

    // ON button
    if (isOn)
        fillRounded(ctx, kBtnOn, 7, kSecondary, 1.0);
    else if (self->hover == 0)
        fillRounded(ctx, kBtnOn, 7, kWhite, 0.06);
    if (isOn)
        strokeRounded(ctx, kBtnOn, 7, kWhite, 0.12);
    // Tiny status LED dot
    setFillRGB(ctx, isOn ? kTeal : kDim);
    CGContextFillEllipseInRect(ctx, CGRectMake(kBtnOn.x + 11, kBtnOn.y + 11, 6, 6));
    drawText(isOn ? "ON" : "OFF", kBtnOn.x + 36, kBtnOn.y + 18, isOn ? kWhite : kMuted, 10.5, 0.5, NSFontWeightSemibold,
             false, 0.4);

    // BYPASS button
    if (isBypass)
        fillRounded(ctx, kBtnBypass, 7, kAmber, 1.0);
    else if (self->hover == 9)
        fillRounded(ctx, kBtnBypass, 7, kWhite, 0.06);
    drawText("BYPASS", kBtnBypass.x + kBtnBypass.w * 0.5f, kBtnBypass.y + 18, isBypass ? kAmberDark : kMuted, 10.5, 0.5,
             NSFontWeightSemibold, false, 0.4);

    // Crisp hairline divider under header
    setFillRGB(ctx, kWhite, 0.11);
    CGContextFillRect(ctx, CGRectMake(20, 58, Editor::width - 40, 1));

    // 3. Hero Card: Live Gain Reduction + Interactive S-Band Dip Visualizer
    fillRounded(ctx, kHeroCard, 14, kWell, 0.90);
    strokeRounded(ctx, kHeroCard, 14, kWhite, 0.10);

    // Left half of Hero Card: Gain Reduction readout + 28-segment rounded pill bar
    drawText("S REDUCTION", 34, 88, kMuted, 9.0, 0, NSFontWeightSemibold, false, 0.9);
    if (modeIdx == 1)
        drawText("DIFF MONITOR", 242, 88, kAmber, 8.5, 1.0, NSFontWeightBold, false, 0.7);
    else if (modeIdx == 2)
        drawText("BAND MONITOR", 242, 88, kTeal, 8.5, 1.0, NSFontWeightBold, false, 0.7);
    else if (isBypass)
        drawText("BYPASSED", 242, 88, kAmber, 8.5, 1.0, NSFontWeightBold, false, 0.7);

    char buf[48];
    if (grDb >= 0.05f)
        std::snprintf(buf, sizeof(buf), "-%.1f", grDb);
    else
        std::snprintf(buf, sizeof(buf), "0.0");
    drawText(buf, 34, 126, grDb >= 0.05f ? kAmber : kWhite, 30.0, 0, NSFontWeightBold, true, -1.0,
             active ? 1.0 : 0.45);
    NSFont* heroFont = [NSFont monospacedDigitSystemFontOfSize:30.0 weight:NSFontWeightBold];
    NSSize grSz = [[NSString stringWithUTF8String:buf]
        sizeWithAttributes:@{NSFontAttributeName : heroFont, NSKernAttributeName : @(-1.0)}];
    drawText("dB", 34 + grSz.width + 5, 125, kMuted, 12.0, 0, NSFontWeightMedium);

    // 28 rounded meter pills spanning 0..24 dB
    constexpr int kSegsCount = 28;
    const float barX = 34.f, barY = 136.f, pillW = 5.5f, pillGap = 2.1f;
    for (int i = 0; i < kSegsCount; ++i)
    {
        float segDb = (float(i) + 0.5f) * (24.f / float(kSegsCount));
        bool lit = active && grDb >= segDb;
        int col = segDb > 14.f ? kOrange : kAmber;
        fillRounded(ctx, {barX + i * (pillW + pillGap), barY, pillW, 11.f}, 2.f, lit ? col : kTrack,
                    lit ? 1.0 : 0.85);
    }
    const char* scaleLabels[] = {"0", "6", "12", "18", "24"};
    for (int i = 0; i < 5; ++i)
    {
        float sx = barX + (i / 4.f) * (kSegsCount * (pillW + pillGap) - pillGap);
        drawText(scaleLabels[i], sx, 160, kDim, 8.5, i == 0 ? 0.0 : (i == 4 ? 1.0 : 0.5), NSFontWeightMedium, true);
    }

    // Vertical hairline between meter and S-band visualizer
    setFillRGB(ctx, kWhite, 0.09);
    CGContextFillRect(ctx, CGRectMake(256, 80, 1, 76));

    // Right half of Hero Card: Live LR4 S-Band Response + Real-Time Attenuation Dip
    {
        const float sx = kSpecBox.x, sy = kSpecBox.y, sw = kSpecBox.w, sh = kSpecBox.h;
        const float fMin = 200.f, fMax = 22000.f;
        const float logMin = std::log(fMin), logSpan = std::log(fMax) - logMin;
        auto freqToX = [&](float f) { return sx + sw * (std::log(f) - logMin) / logSpan; };

        // Subtle log frequency grid + labels
        const float gridF[] = {500, 1000, 3000, 6000, 13000};
        const char* gridL[] = {"500", "1k", "3k", "6k", "13k"};
        for (int i = 0; i < 5; ++i)
        {
            float gx = freqToX(gridF[i]);
            setFillRGB(ctx, kWhite, 0.05);
            CGContextFillRect(ctx, CGRectMake(std::round(gx), sy + 2, 1, sh - 16));
            drawText(gridL[i], gx, sy + sh - 3, kDim, 8.0, 0.5, NSFontWeightMedium, true);
        }

        const float fL = kBandRanges[bandIdx][0], fH = kBandRanges[bandIdx][1];
        const float baseY = sy + 24.f; // 0 dB reference line (clear of top band caption)
        const float maxDipPx = sh - 39.f;
        const float dipNorm = std::min(1.f, grDb / 24.f);

        // Zero-dB unity reference line
        setFillRGB(ctx, kWhite, 0.14);
        CGContextFillRect(ctx, CGRectMake(sx, baseY, sw, 1));

        // Highlight active S-band window with subtle teal band-pass ribbon
        constexpr int kPts = 96;
        CGMutablePathRef bandFill = CGPathCreateMutable();
        CGMutablePathRef bandStroke = CGPathCreateMutable();
        CGMutablePathRef dipFill = CGPathCreateMutable();
        CGMutablePathRef dipStroke = CGPathCreateMutable();

        CGPathMoveToPoint(bandFill, nullptr, sx, baseY);
        CGPathMoveToPoint(dipFill, nullptr, sx, baseY);
        for (int i = 0; i <= kPts; ++i)
        {
            float u = float(i) / float(kPts);
            float f = fMin * std::exp(u * logSpan);
            float m = lr4BandMag(f, fL, fH);
            float px = sx + u * sw;
            float pyBand = baseY - m * 10.f;
            float pyDip = baseY + m * dipNorm * maxDipPx;
            CGPathAddLineToPoint(bandFill, nullptr, px, pyBand);
            CGPathAddLineToPoint(dipFill, nullptr, px, pyDip);
            if (i == 0)
            {
                CGPathMoveToPoint(bandStroke, nullptr, px, pyBand);
                CGPathMoveToPoint(dipStroke, nullptr, px, pyDip);
            }
            else
            {
                CGPathAddLineToPoint(bandStroke, nullptr, px, pyBand);
                CGPathAddLineToPoint(dipStroke, nullptr, px, pyDip);
            }
        }
        CGPathAddLineToPoint(bandFill, nullptr, sx + sw, baseY);
        CGPathCloseSubpath(bandFill);
        CGPathAddLineToPoint(dipFill, nullptr, sx + sw, baseY);
        CGPathCloseSubpath(dipFill);

        // Teal S-band selection highlight
        setFillRGB(ctx, kTeal, self->hover == 4 ? 0.18 : 0.12);
        CGContextAddPath(ctx, bandFill);
        CGContextFillPath(ctx);
        setStrokeRGB(ctx, kTeal, active ? 0.85 : 0.35);
        CGContextSetLineWidth(ctx, 1.4);
        CGContextAddPath(ctx, bandStroke);
        CGContextStrokePath(ctx);

        // Live amber attenuation dip curve
        if (active && dipNorm > 0.002f)
        {
            setFillRGB(ctx, kAmber, 0.22);
            CGContextAddPath(ctx, dipFill);
            CGContextFillPath(ctx);
            setStrokeRGB(ctx, kAmber, 0.95);
            CGContextSetLineWidth(ctx, 1.8);
            CGContextAddPath(ctx, dipStroke);
            CGContextStrokePath(ctx);
        }

        CGPathRelease(bandFill);
        CGPathRelease(bandStroke);
        CGPathRelease(dipFill);
        CGPathRelease(dipStroke);

        // Band range caption cleanly placed in top-left of spectrum box (zero overlap with curve)
        const char* bandCap[] = {"700 – 6.4k Hz", "1.2 – 6.4k Hz", "3 – 13.5k Hz", "3 – 20k Hz"};
        drawText("S BAND", sx + 2, sy + 9, kDim, 8.0, 0.0, NSFontWeightSemibold, false, 0.7);
        drawText(bandCap[bandIdx], sx + sw - 2, sy + 9, kTeal, 8.5, 1.0, NSFontWeightSemibold, true, 0.2, 0.92);
    }

    // 4. Primary Controls: 3 Tactile Rotary Arc-Knobs (Threshold, Intensity, Sharpness)
    constexpr float kStartAng = 135.f * float(M_PI) / 180.f; // bottom-left (in flipped coords: 0=right, 90=down)
    constexpr float kSweep = 270.f * float(M_PI) / 180.f;

    for (const auto& k : kKnobs)
    {
        const auto& c = kControls[k.param];
        float v = self->values[k.param];
        float norm = std::clamp((v - c.lo) / (c.hi - c.lo), 0.f, 1.f);
        bool focused = (self->focus == k.param || self->drag == k.param);
        bool hovered = (self->hover == k.param);

        // Subtle card backdrop on hover/focus
        if (focused || hovered)
        {
            Rect card{k.cx - 66, k.cy - 44, 132, 96};
            fillRounded(ctx, card, 12, kWhite, focused ? 0.045 : 0.025);
            if (focused)
                strokeRounded(ctx, card, 12, k.accent, 0.35);
        }

        // Track arc (270 degrees clockwise in flipped coords)
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetLineWidth(ctx, 4.0);
        setStrokeRGB(ctx, kTrack);
        CGContextAddArc(ctx, k.cx, k.cy, k.r, kStartAng, kStartAng + kSweep, 0);
        CGContextStrokePath(ctx);

        // Active value arc
        if (norm > 0.002f)
        {
            setStrokeRGB(ctx, k.accent, active ? 1.0 : 0.40);
            CGContextAddArc(ctx, k.cx, k.cy, k.r, kStartAng, kStartAng + norm * kSweep, 0);
            CGContextStrokePath(ctx);
        }

        // Inner obsidian dial cap with subtle vertical top-lit depth
        float capR = k.r - 7.f;
        CGContextSaveGState(ctx);
        CGContextAddEllipseInRect(ctx, CGRectMake(k.cx - capR, k.cy - capR, capR * 2, capR * 2));
        CGContextClip(ctx);
        CGColorSpaceRef kcs = CGColorSpaceCreateDeviceRGB();
        CGFloat capCols[] = {0.135, 0.140, 0.165, 1.0, 0.075, 0.078, 0.095, 1.0};
        CGGradientRef capGrad = CGGradientCreateWithColorComponents(kcs, capCols, nullptr, 2);
        CGContextDrawLinearGradient(ctx, capGrad, CGPointMake(k.cx, k.cy - capR), CGPointMake(k.cx, k.cy + capR), 0);
        CGGradientRelease(capGrad);
        CGColorSpaceRelease(kcs);
        CGContextRestoreGState(ctx);
        setStrokeRGB(ctx, kWhite, hovered || focused ? 0.24 : 0.13);
        CGContextSetLineWidth(ctx, 1.0);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(k.cx - capR, k.cy - capR, capR * 2, capR * 2));

        // Crisp radial pointer tick
        float ang = kStartAng + norm * kSweep;
        float x0 = k.cx + std::cos(ang) * (capR - 10.f);
        float y0 = k.cy + std::sin(ang) * (capR - 10.f);
        float x1 = k.cx + std::cos(ang) * (capR - 2.5f);
        float y1 = k.cy + std::sin(ang) * (capR - 2.5f);
        setStrokeRGB(ctx, focused ? k.accent : kWhite, active ? 0.95 : 0.5);
        CGContextSetLineWidth(ctx, 2.2);
        CGContextMoveToPoint(ctx, x0, y0);
        CGContextAddLineToPoint(ctx, x1, y1);
        CGContextStrokePath(ctx);

        // Readout + label below knob
        std::snprintf(buf, sizeof(buf), c.format, v);
        drawText(buf, k.cx, k.cy + 40, kWhite, 12.5, 0.5, NSFontWeightSemibold, true);
        drawText(c.name, k.cx, k.cy - 34, focused ? k.accent : kMuted, 8.8, 0.5, NSFontWeightSemibold, false, 0.9);
    }

    // Hairline divider
    setFillRGB(ctx, kWhite, 0.08);
    CGContextFillRect(ctx, CGRectMake(20, 276, Editor::width - 40, 1));

    // 5. Secondary Row: Mix & Make Up sleek pill sliders
    for (const auto& s : kSliders)
    {
        const auto& c = kControls[s.param];
        float v = self->values[s.param];
        float norm = std::clamp((v - c.lo) / (c.hi - c.lo), 0.f, 1.f);
        bool focused = (self->focus == s.param || self->drag == s.param);
        bool hovered = (self->hover == s.param);

        fillRounded(ctx, s.box, 10, kCard, hovered || focused ? 1.0 : 0.65);
        strokeRounded(ctx, s.box, 10, focused ? s.accent : kWhite, focused ? 0.45 : 0.08);

        drawText(c.name, s.box.x + 10, s.box.y + 16, focused ? s.accent : kMuted, 8.8, 0, NSFontWeightSemibold, false,
                 0.8);
        std::snprintf(buf, sizeof(buf), c.format, v);
        drawText(buf, s.box.x + s.box.w - 10, s.box.y + 16, kWhite, 11.5, 1.0, NSFontWeightSemibold, true);

        // Recessed pill track
        fillRounded(ctx, s.track, 3, kWell, 1.0);
        if (s.param == 7) // Make Up bipolar around 0 dB
        {
            float zeroX = s.track.x + s.track.w * ((0.f - c.lo) / (c.hi - c.lo));
            float valX = s.track.x + s.track.w * norm;
            float fx = std::min(zeroX, valX), fw = std::abs(valX - zeroX);
            if (fw > 1.f)
                fillRounded(ctx, {fx, s.track.y, fw, s.track.h}, 3, s.accent, active ? 0.95 : 0.40);
            // Zero detent tick
            setFillRGB(ctx, kWhite, 0.25);
            CGContextFillRect(ctx, CGRectMake(std::round(zeroX), s.track.y - 2, 1, s.track.h + 4));
        }
        else
        {
            float fw = s.track.w * norm;
            if (fw > 1.f)
                fillRounded(ctx, {s.track.x, s.track.y, fw, s.track.h}, 3, s.accent, active ? 0.95 : 0.40);
        }

        // Thumb circle
        float tx = s.track.x + s.track.w * norm;
        float ty = s.track.y + s.track.h * 0.5f;
        setFillRGB(ctx, kWhite);
        CGContextFillEllipseInRect(ctx, CGRectMake(tx - 5.5f, ty - 5.5f, 11.f, 11.f));
        setFillRGB(ctx, kBg);
        CGContextFillEllipseInRect(ctx, CGRectMake(tx - 2.2f, ty - 2.2f, 4.4f, 4.4f));
    }

    // 6. Footer: Recessed Segmented Trays (echoing quando.tonypitony.ovh Autobus|Treno pill nav)
    for (const auto& sg : kSegs)
    {
        const auto& c = kControls[sg.param];
        int selected = std::clamp(int(std::lround(self->values[sg.param])), 0, sg.count - 1);
        bool focused = (self->focus == sg.param);

        drawText(c.name, sg.tray.x + 2, sg.tray.y - 6, focused ? sg.accent : kMuted, 8.8, 0, NSFontWeightSemibold,
                 false, 0.9);

        fillRounded(ctx, sg.tray, 10, kWell, 0.90);
        strokeRounded(ctx, sg.tray, 10, focused ? sg.accent : kWhite, focused ? 0.40 : 0.10);

        float pad = 3.f;
        float innerW = sg.tray.w - 2 * pad;
        float segW = innerW / float(sg.count);
        for (int j = 0; j < sg.count; ++j)
        {
            Rect cell{sg.tray.x + pad + j * segW, sg.tray.y + pad, segW, sg.tray.h - 2 * pad};
            bool isSel = (j == selected);
            // Highlight Diff / Filter monitor modes with solid accent pill so solo state is unmistakable!
            bool strongAccent = isSel && sg.param == 8 && j > 0;
            if (strongAccent)
            {
                int accentCol = (j == 2) ? kTeal : kAmber;
                fillRounded(ctx, cell, 7, accentCol, 1.0);
                drawText(c.choices[j], cell.x + cell.w * 0.5f, cell.y + 19, j == 2 ? kTealDark : kAmberDark, 10.0, 0.5,
                         NSFontWeightBold);
            }
            else if (isSel)
            {
                fillRounded(ctx, cell, 7, kSecondary, 1.0);
                strokeRounded(ctx, cell, 7, kWhite, 0.12);
                // Tiny accent underline indicator
                fillRounded(ctx, {cell.x + cell.w * 0.5f - 7.f, cell.y + cell.h - 3.5f, 14.f, 2.f}, 1.f, sg.accent,
                            0.95);
                drawText(c.choices[j], cell.x + cell.w * 0.5f, cell.y + 18, kWhite, 10.0, 0.5, NSFontWeightSemibold);
            }
            else
            {
                drawText(c.choices[j], cell.x + cell.w * 0.5f, cell.y + 18, kMuted, 10.0, 0.5, NSFontWeightMedium);
            }
        }
    }

    self->dirty = false;
}

void EditorMacAccess::mouse(Editor* self, int kind, float x, float y, unsigned long mods, int clicks)
{
    if (kind == 0) // mouseMoved
    {
        int h = hitTest(x, y);
        if (h != self->hover)
        {
            self->hover = h;
            self->dirty = true;
            self->idle();
        }
        return;
    }
    if (kind == 5) // mouseExited
    {
        if (self->hover != -1)
        {
            self->hover = -1;
            self->dirty = true;
            self->idle();
        }
        return;
    }

    auto setSlider = [&](int param, float sx) {
        for (const auto& s : kSliders)
        {
            if (s.param != param)
                continue;
            const auto& c = kControls[param];
            float norm = std::clamp((sx - s.track.x) / s.track.w, 0.f, 1.f);
            self->change(param, c.lo + (c.hi - c.lo) * norm);
        }
    };

    if (kind == 1 && self->drag < 0) // left mouseDown
    {
        int i = hitTest(x, y);
        if (i < 0)
            return;
        self->focus = i;
        self->dirty = true;
        const auto& c = kControls[i];

        // Double-click resets any continuous knob/slider to default!
        if (clicks == 2 && c.format)
        {
            self->change(i, c.initial);
            self->idle();
            return;
        }

        if (i == 0 || i == 9)
        {
            self->change(i, self->values[i] >= .5f ? 0.f : 1.f);
        }
        else if (isKnob(i))
        {
            self->drag = i;
            self->dragStartY = int(y);
            self->dragStartVal = self->values[i];
            self->gesture(i, true);
        }
        else if (isSlider(i))
        {
            self->drag = i;
            self->gesture(i, true);
            setSlider(i, x);
        }
        else if (kSpecBox.contains(x, y))
        {
            // Clicking spectrum box cycles S-band
            int next = (int(std::lround(self->values[4])) + 1) % 4;
            self->change(4, float(next));
        }
        else
        {
            for (const auto& sg : kSegs)
            {
                if (sg.param != i)
                    continue;
                int j = std::clamp(int(std::floor((x - sg.tray.x) * sg.count / sg.tray.w)), 0, sg.count - 1);
                self->change(i, float(j));
            }
        }
    }
    else if (kind == 2 && self->drag >= 0) // mouseDragged
    {
        if (isKnob(self->drag))
        {
            const auto& c = kControls[self->drag];
            float sens = (mods & NSEventModifierFlagShift) ? 450.f : 150.f;
            float delta = (float(self->dragStartY) - y) / sens;
            self->change(self->drag, self->dragStartVal + delta * (c.hi - c.lo));
        }
        else if (isSlider(self->drag))
        {
            setSlider(self->drag, x);
        }
    }
    else if (kind == 3 && self->drag >= 0) // mouseUp
    {
        self->gesture(self->drag, false);
        self->drag = -1;
    }
    else if (kind == 4 && self->drag < 0) // rightMouseDown -> reset
    {
        int i = hitTest(x, y);
        if (i >= 0)
        {
            self->focus = i;
            self->change(i, kControls[i].initial);
        }
    }
    self->idle();
}

void EditorMacAccess::scroll(Editor* self, float x, float y, double dy)
{
    if (self->drag >= 0)
        return;
    int i = hitTest(x, y);
    if (i < 0)
        return;
    self->focus = i;
    float mult = (kControls[i].step <= .01f) ? 10.f : 1.f;
    self->change(i, self->values[i] + (dy > 0 ? 1.f : -1.f) * kControls[i].step * mult);
    self->idle();
}

void EditorMacAccess::key(Editor* self, unsigned short code, unsigned long mods)
{
    if (self->drag >= 0)
        return;
    if (code == 48) // Tab
    {
        int pos = int(std::find(kTabOrder, kTabOrder + 10, self->focus) - kTabOrder);
        self->focus = kTabOrder[pos == 10 ? 0 : (pos + (mods & NSEventModifierFlagShift ? 9 : 1)) % 10];
        self->dirty = true;
        self->idle();
        return;
    }
    if (self->focus < 0)
        return;
    const auto& c = kControls[self->focus];
    float mult = (mods & NSEventModifierFlagShift) ? 1.f : (c.step <= .01f ? 10.f : 5.f);
    if (!c.format)
        mult = 1.f;
    if (code == 123 || code == 125) // Left / Down
        self->change(self->focus, self->values[self->focus] - c.step * mult);
    else if (code == 124 || code == 126) // Right / Up
        self->change(self->focus, self->values[self->focus] + c.step * mult);
    else if (code == 49 && !c.format) // Space
        self->change(self->focus, self->values[self->focus] >= c.hi ? 0.f : self->values[self->focus] + 1.f);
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
    drag = focus = hover = -1;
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
    if (window && dirty)
        [window->view setNeedsDisplay:YES];
}

void Editor::paint()
{
    idle();
}
} // namespace light
