#pragma once
#include "detector_log.h"
#include "simd.h"
#include "taps.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace light
{
using Pair = float __attribute__((vector_size(8)));
using Frame = float __attribute__((vector_size(16)));

struct Ramp
{
    float value, target = value, step = 0;
    int left = 0;
    void set(float v, int n, bool exponential = false)
    {
        if (v == target)
            return;
        target = v;
        left = n;
        step = exponential ? std::exp((std::log(v) - std::log(value)) / n) : (v - value) / n;
    }
    float next(bool exponential = false)
    {
        if (!left)
            return value;
        if (!--left)
            return value = target;
        return value = exponential ? value * step : value + step;
    }
    void advance(int n, bool exponential = false)
    {
        if (!left || n <= 0)
            return;
        if (n >= left)
        {
            value = target;
            left = 0;
            return;
        }
        left -= n;
        value = exponential ? value * std::pow(step, float(n)) : value + step * float(n);
    }
};

struct Filter
{
    float g, h;
    void tune(float hz, double rate)
    {
        g = float(std::tan(std::numbers::pi * hz / rate));
        h = float(1.0 / (1.0 + g * std::numbers::sqrt2_v<float> + g * g));
    }
    struct State
    {
        Pair a{}, b{};
        Pair tick(Pair x, Filter c, bool high)
        {
            Pair hp = (x - (c.g + std::numbers::sqrt2_v<float>)*a - b) * c.h;
            Pair bp = c.g * hp + a;
            a = c.g * hp + bp;
            Pair lp = c.g * bp + b;
            b = c.g * bp + lp;
            return high ? hp : lp;
        }
        void snap()
        {
            for (int i = 0; i < 2; ++i)
            {
                if (std::abs(a[i]) <= 1.e-8f)
                    a[i] = 0;
                if (std::abs(b[i]) <= 1.e-8f)
                    b[i] = 0;
            }
        }
    };
};

namespace detail
{
constexpr int kBlockSize = 128;

template <size_t N> constexpr std::array<float, N> doubledTaps(const float (&t)[N])
{
    std::array<float, N> out{};
    for (size_t i = 0; i < N; ++i)
        out[i] = t[i] * 2.f;
    return out;
}

inline constexpr auto up0x2 = doubledTaps(up0);
inline constexpr auto up1x2 = doubledTaps(up1);
inline constexpr auto up2x2 = doubledTaps(up2);

struct BiquadCoeffs
{
    float b0, b1, ma1, ma2;
    double m00, m01, m10, m11, invDet;
};

inline BiquadCoeffs makeBiquad(Filter f, bool high)
{
    double g = f.g, h = f.h, sq2 = std::numbers::sqrt2;
    double b0 = high ? h : h * g * g;
    double b1 = high ? -2.0 * b0 : 2.0 * b0;
    double a1 = 2.0 * h * (g * g - 1.0);
    double a2 = h * (1.0 - sq2 * g + g * g);
    double k = g + sq2;
    // Probe zero-input SVF basis vectors (1,0) and (0,1) for exact SVF <-> DF2T state conversion.
    auto probe = [&](double a, double b) -> std::pair<double, double> {
        auto step = [&](double& sa, double& sb) {
            double hp = (-k * sa - sb) * h;
            double bp = g * hp + sa;
            sa = g * hp + bp;
            double lp = g * bp + sb;
            sb = g * bp + lp;
            return high ? hp : lp;
        };
        double y0 = step(a, b);
        double y1 = step(a, b);
        return {y0, y1 + a1 * y0};
    };
    auto [m00, m10] = probe(1.0, 0.0);
    auto [m01, m11] = probe(0.0, 1.0);
    double det = m00 * m11 - m01 * m10;
    return {float(b0), float(b1), float(-a1), float(-a2), m00, m01, m10, m11, det != 0.0 ? 1.0 / det : 0.0};
}

template <int MaxDelay> struct DelayLine
{
    float hist[2][MaxDelay]{};

    void process(const float* src, float* dst, int ch, int n, int D)
    {
        float* h = hist[ch];
        if (D == 0)
        {
            if (dst != src)
                std::memcpy(dst, src, size_t(n) * sizeof(float));
        }
        else
        {
            int fromHist = std::min(n, D);
            std::memcpy(dst, h + (MaxDelay - D), size_t(fromHist) * sizeof(float));
            if (n > D)
                std::memcpy(dst + D, src, size_t(n - D) * sizeof(float));
        }
        if (n >= MaxDelay)
        {
            std::memcpy(h, src + (n - MaxDelay), size_t(MaxDelay) * sizeof(float));
        }
        else
        {
            std::memmove(h, h + n, size_t(MaxDelay - n) * sizeof(float));
            std::memcpy(h + (MaxDelay - n), src, size_t(n) * sizeof(float));
        }
    }
};

template <size_t U, size_t D> struct PlanarStage
{
    static constexpr int u = int(U), d = int(D);
    static constexpr int upHist = 2 * u - 1;
    static constexpr int dnHist = 2 * d - 1;
    float audUp[2][upHist]{};
    float sideUp[2][upHist]{};
    float evenDn[2][dnHist]{};
    float oddDn[2][d]{};
};
} // namespace detail

struct Compressor
{
    Ramp threshold{0}, ratio{1}, knee{0}, attack{0}, release{0};
    float env[2][3]{};
    float peak = 0;
    double scale = 0;
    float rise = 0, fall = 0, slope = 0, quiet = 0;

    void configure(double hz, float db, float r, float width, bool reset)
    {
        int n = int(hz * .05);
        threshold.set(db, n);
        ratio.set(r, n, true);
        knee.set(width, n);
        attack.set(2, n);
        release.set(10, n);
        if (reset)
        {
            *this = Compressor{{db}, {r}, {width}, {2}, {10}};
        }
        // Leave a margin below the knee so rounding cannot change the gain.
        quiet = std::pow(10.f, (db - width - 0.01f) * .05f);
        scale = -2000 * std::numbers::pi / hz;
        update();
    }
    void startPlayback()
    {
        // A transport start finishes parameter ramps without clearing the envelope.
        for (auto r : {&threshold, &ratio, &knee, &attack, &release})
        {
            r->value = r->target;
            r->left = 0;
        }
        update();
    }
    void update()
    {
        rise = attack.value < .001f ? 0 : float(std::exp(scale / attack.value));
        fall = release.value < .001f ? 0 : float(std::exp(scale / release.value));
        slope = 1.f - 1.f / ratio.value;
    }
    bool ramping() const
    {
        return attack.left || release.left || ratio.left || threshold.left || knee.left;
    }
    void advanceRamps(int n)
    {
        bool upd = attack.left || release.left || ratio.left;
        attack.advance(n);
        release.advance(n);
        ratio.advance(n, true);
        threshold.advance(n);
        knee.advance(n);
        if (upd)
            update();
    }
    void processRamping(const float* const aud[2], const float* const side[2], float* const out[2], int channels,
                        int count)
    {
        for (int t = 0; t < count; ++t)
        {
            if (attack.left || release.left || ratio.left)
            {
                attack.next();
                release.next();
                ratio.next(true);
                update();
            }
            float quietLimit = (threshold.left || knee.left) ? 1.e-5f : quiet;
            float th = threshold.next(), k = knee.next();
            float inv4k = k > 0.f ? slope * 0.25f / k : 0.f;
            for (int c = 0; c < channels; ++c)
            {
                float v = std::abs(side[c][t]);
                float db = v > quietLimit ? simd::fastDbScalar(v) : -100.f;
                float reduction = 0.f;
                if (db > th - k)
                {
                    float over = db - th;
                    if (db >= th + k)
                        reduction = over * slope;
                    else
                    {
                        over += k;
                        reduction = over * over * inv4k;
                    }
                }
                for (float& e : env[c])
                {
                    e = reduction + (e - reduction) * (reduction > e ? rise : fall);
                    reduction = e;
                }
                peak = std::max(peak, reduction);
                float gain = reduction == 0.f ? 1.f : simd::gainFromDbScalar(reduction);
                out[c][t] = aud[c][t] * gain;
            }
        }
    }
};

struct Settings
{
    bool on;
    float threshold, ratio, knee;
    int band, quality;
    float mix, makeup;
    int mode;
    bool bypass;
    bool operator==(const Settings&) const = default;
};

namespace detail
{
#define LIGHT_SIMD_NS base
#define LIGHT_SIMD_VEC simd::Vec4
#define LIGHT_SIMD_ATTR
#define LIGHT_SIMD_IS_AVX2 0
#include "dsp_kernel.h"
#undef LIGHT_SIMD_NS
#undef LIGHT_SIMD_VEC
#undef LIGHT_SIMD_ATTR
#undef LIGHT_SIMD_IS_AVX2

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define LIGHT_SIMD_NS avx2
#define LIGHT_SIMD_VEC simd::Vec8
#define LIGHT_SIMD_ATTR LIGHT_AVX2_TARGET
#define LIGHT_SIMD_IS_AVX2 1
#include "dsp_kernel.h"
#undef LIGHT_SIMD_NS
#undef LIGHT_SIMD_VEC
#undef LIGHT_SIMD_ATTR
#undef LIGHT_SIMD_IS_AVX2
#endif
} // namespace detail

struct DSP
{
    // Ramp both detector cutoffs from 5 Hz over the first 50 ms.
    Ramp low{5}, high{5}, dry{0}, wet{1}, gain{1}, normal{1}, diff{0}, filtered{0}, effect{1}, off{0}, on{1};
    Filter hp{}, lp{};
    Filter::State filters[3][4]{};
    // Steady-state DF2T detector biquads (exact state equivalence with SVF filters).
    float bqS1[2][12]{}, bqS2[2][12]{};
    detail::BiquadCoeffs bqHp{}, bqLp{};
    bool bqActive = false;

    Compressor comp;
    detail::PlanarStage<std::size(up0), std::size(down0)> first;
    detail::PlanarStage<std::size(up1), std::size(down1)> second;
    detail::PlanarStage<std::size(up2), std::size(down2)> third;
    detail::DelayLine<70> dryDelay, detector, processed, bypassed;
    float previous[2]{}, allpass[2]{};
    int quality = 1, compressorQuality = 1;
    double rate = 0;
    bool bypass = false;
    bool playing = false;
    float meter = 0;
    int silentFrames = 256;

    void syncToSvf()
    {
        if (!bqActive)
            return;
        for (int c = 0; c < 2; ++c)
            for (int s = 0; s < 3; ++s)
                for (int j = 0; j < 4; ++j)
                {
                    int idx = s * 4 + j;
                    const auto& co = (j < 2) ? bqHp : bqLp;
                    double s1 = bqS1[c][idx], s2 = bqS2[c][idx];
                    filters[s][j].a[c] = float((co.m11 * s1 - co.m01 * s2) * co.invDet);
                    filters[s][j].b[c] = float((-co.m10 * s1 + co.m00 * s2) * co.invDet);
                }
        bqActive = false;
    }

    void syncToBiquad()
    {
        if (bqActive)
            return;
        bqHp = detail::makeBiquad(hp, true);
        bqLp = detail::makeBiquad(lp, false);
        for (int c = 0; c < 2; ++c)
            for (int s = 0; s < 3; ++s)
                for (int j = 0; j < 4; ++j)
                {
                    int idx = s * 4 + j;
                    const auto& co = (j < 2) ? bqHp : bqLp;
                    double a = filters[s][j].a[c], b = filters[s][j].b[c];
                    bqS1[c][idx] = float(co.m00 * a + co.m01 * b);
                    bqS2[c][idx] = float(co.m10 * a + co.m11 * b);
                }
        bqActive = true;
    }

    void transport(bool moving)
    {
        if (bypass)
            return;
        if (moving && !playing)
            comp.startPlayback();
        playing = moving;
    }

    void configure(Settings s, double hz)
    {
        if (quality != s.quality)
        {
            first = {};
            second = {};
            third = {};
            previous[0] = previous[1] = allpass[0] = allpass[1] = 0.f;
            quality = s.quality;
        }
        bypass = s.bypass;
        if (bypass)
            return; // Apply pending controls when processing resumes.
        int n = int(.05 * hz);
        constexpr float bands[][2] = {{700, 6400}, {1200, 6400}, {3000, 13500}, {3000, 20000}};
        low.set(std::min(bands[s.band][0], float(hz) * .475f), n);
        high.set(std::min(bands[s.band][1], float(hz) * .475f), n);
        if (!rate || rate != hz)
        {
            syncToSvf();
            hp.tune(low.value, hz);
            lp.tune(high.value, hz);
        }
        rate = hz;
        comp.configure(rate * (1 << s.quality), s.threshold, s.ratio, s.knee, compressorQuality != quality);
        compressorQuality = quality;
        wet.set(s.mix, n);
        dry.set(1 - s.mix, n);
        gain.set(std::pow(10.f, s.makeup * .05f), n);
        normal.set(s.mode != 1, n);
        diff.set(s.mode == 1, n);
        filtered.set(s.mode == 2, n);
        effect.set(s.mode != 2, n);
        off.set(!s.on, n);
        on.set(s.on, n);
    }

    bool outputRamping() const
    {
        return wet.left || dry.left || gain.left || normal.left || diff.left || filtered.left || effect.left ||
               on.left || off.left;
    }

    bool statesZero(int channels) const
    {
        for (int c = 0; c < channels; ++c)
        {
            for (float e : comp.env[c])
                if (e != 0.f)
                    return false;
            if (bqActive)
            {
                for (int j = 0; j < 12; ++j)
                    if (bqS1[c][j] != 0.f || bqS2[c][j] != 0.f)
                        return false;
            }
            else
            {
                for (const auto& sec : filters)
                    for (const auto& f : sec)
                        if (f.a[c] != 0.f || f.b[c] != 0.f)
                            return false;
            }
        }
        return true;
    }

    void advanceAllRamps(int n)
    {
        bool retuneLow = low.left != 0;
        bool retuneHigh = high.left != 0;
        if (retuneLow || retuneHigh)
            syncToSvf();
        low.advance(n);
        high.advance(n);
        if (retuneLow)
            hp.tune(low.value, rate);
        if (retuneHigh)
            lp.tune(high.value, rate);
        comp.advanceRamps(n << quality);
        wet.advance(n);
        dry.advance(n);
        gain.advance(n);
        normal.advance(n);
        diff.advance(n);
        filtered.advance(n);
        effect.advance(n);
        on.advance(n);
        off.advance(n);
    }

    void snapStates(int channels)
    {
        for (int c = 0; c < channels; ++c)
            for (float& e : comp.env[c])
                if (std::abs(e) <= 1.e-8f)
                    e = 0.f;
        if (bqActive)
        {
            for (int c = 0; c < channels; ++c)
                for (int j = 0; j < 12; ++j)
                    if (std::abs(bqS1[c][j]) <= 1.e-8f && std::abs(bqS2[c][j]) <= 1.e-8f)
                        bqS1[c][j] = bqS2[c][j] = 0.f;
        }
        else
        {
            for (auto& section : filters)
                for (auto& f : section)
                    f.snap();
        }
    }

    template <int Q, int C> void render(float** in, float** out, int count)
    {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        if (simd::hasAvx2Fma())
        {
            detail::avx2::renderLoop<Q, C>(*this, in, out, count);
            return;
        }
#endif
        detail::base::renderLoop<Q, C>(*this, in, out, count);
    }

    void process(float** in, float** out, int channels, int count)
    {
        comp.peak = 0;
        if (bypass)
        {
            for (int pos = 0; pos < count; pos += detail::kBlockSize)
            {
                int n = std::min(detail::kBlockSize, count - pos);
                for (int c = 0; c < channels; ++c)
                    bypassed.process(in[c] + pos, out[c] + pos, c, n, 70);
            }
            meter = 0.f;
            return;
        }

        // Silent-track auto-sleep: exact bit-for-bit silence when input & all internal states are zero.
        bool allZero = true;
        for (int c = 0; c < channels && allZero; ++c)
        {
            const float* p = in[c];
            int i = 0;
            auto acc = simd::Vec4::zero();
            for (; i + 4 <= count; i += 4)
                acc = simd::Vec4::max(acc, simd::Vec4::abs(simd::Vec4::load(p + i)));
            if (simd::Vec4::hmax(acc) != 0.f)
                allZero = false;
            for (; i < count && allZero; ++i)
                if (p[i] != 0.f)
                    allZero = false;
        }
        if (allZero)
        {
            if (silentFrames >= 256 && statesZero(channels))
            {
                advanceAllRamps(count);
                for (int c = 0; c < channels; ++c)
                    std::memset(out[c], 0, size_t(count) * sizeof(float));
                meter = !on.value ? 0.f : std::max(0.f, meter - float(30 * double(count) / rate));
                return;
            }
        }
        else
        {
            silentFrames = 0;
        }

        auto dispatch = [&](auto chTag) {
            constexpr int C = decltype(chTag)::value;
            switch (quality)
            {
            case 0:
                render<0, C>(in, out, count);
                break;
            case 1:
                render<1, C>(in, out, count);
                break;
            case 2:
                render<2, C>(in, out, count);
                break;
            case 3:
                render<3, C>(in, out, count);
                break;
            }
        };
        if (channels == 1)
            dispatch(std::integral_constant<int, 1>{});
        else
            dispatch(std::integral_constant<int, 2>{});

        snapStates(channels);
        if (allZero && statesZero(channels))
            silentFrames = std::min(256, silentFrames + count);
        else if (!allZero)
            silentFrames = 0;

        // Catch short S sounds between redraws with a 30 dB/s fallback.
        meter = bypass || !on.value ? 0.f : std::max(comp.peak, meter - float(30 * double(count) / rate));
    }
};
} // namespace light
