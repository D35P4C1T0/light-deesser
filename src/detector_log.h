/* origin: FreeBSD /usr/src/lib/msun/src/e_log10f.c */
/*
 * ====================================================
 * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 *
 * Developed at SunPro, a Sun Microsystems, Inc. business.
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice
 * is preserved.
 * ====================================================
 */
// Adapted from musl log10f for the detector's positive, normal inputs.
// Keep split constants and evaluation order for reproducible rounding.
#pragma once
#include <bit>
#include <cstdint>

namespace light
{
inline float detectorLog(float x)
{
    static const float ivln10hi = 4.3432617188e-01, /* 0x3ede6000 */
        ivln10lo = -3.1689971365e-05,               /* 0xb804ead9 */
        log10_2hi = 3.0102920532e-01,               /* 0x3e9a2080 */
        log10_2lo = 7.9034151668e-07,               /* 0x355427db */
        /* |(log(1+s)-log(1-s))/s - Lg(s)| < 2**-34.24 (~[-4.95e-11, 4.97e-11]). */
        Lg1 = 0xaaaaaa.0p-24, /* 0.66666662693 */
        Lg2 = 0xccce13.0p-25, /* 0.40000972152 */
        Lg3 = 0x91e9ee.0p-25, /* 0.28498786688 */
        Lg4 = 0xf89e26.0p-26; /* 0.24279078841 */
    auto bits = std::bit_cast<uint32_t>(x) + (0x3f800000u - 0x3f3504f3u);
    float dk = int(bits >> 23) - 127;
    float f = std::bit_cast<float>((bits & 0x007fffffu) + 0x3f3504f3u) - 1.f;
    float s = f / (2.f + f), z = s * s, w = z * z;
    float R = w * (Lg2 + w * Lg4) + z * (Lg1 + w * Lg3);
    float hfsq = .5f * f * f;
    float hi = std::bit_cast<float>(std::bit_cast<uint32_t>(f - hfsq) & 0xfffff000u);
    float lo = f - hi - hfsq + s * (hfsq + R);
    return dk * log10_2lo + (lo + hi) * ivln10lo + lo * ivln10hi + hi * ivln10hi + dk * log10_2hi;
}
} // namespace light
