#pragma once
#include "dsp.h"

namespace light
{
constexpr std::uint32_t ids[] = {2559,      268176179, 355809299,  432862497, 1250789729,
                                 168384735, 77372,     1072382024, 719403620, 1652125811};
using Values = std::array<double, std::size(ids)>;
constexpr Values defaults{1, 2.f / 3, .49999988079071045, .5, 2.f / 3, 1.f / 3, 1, 1.f / 3, 0, 0};
inline float ratio(float x)
{
    // Preserve the exact default ratio across state restores.
    if (x == float(defaults[2]))
        return 4.00000048f;
    return 1 + .01f * std::round(900.f * std::pow(x, 1.5849625f));
}
inline float range(float x, float min, float max)
{
    return min + .1f * std::round((max - min) * x * 10);
}
inline Settings settings(const Values& v)
{
    return {v[0] >= .5,
            range(v[1], -60, 0),
            ratio(v[2]),
            -range(v[3], -20, 0),
            int(std::nearbyint(float(v[4]) * 3)),
            int(std::nearbyint(float(v[5]) * 3)),
            range(v[6], 0, 100) * .01f,
            range(v[7], -10, 20),
            int(std::nearbyint(float(v[8]) * 2)),
            v[9] >= .5};
}
} // namespace light
