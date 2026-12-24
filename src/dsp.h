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
        if (n <= 0)
        {
            value = v;
            left = 0;
            return;
        }
        left = n;
        step = exponential ? std::exp((std::log(v) - std::log(value)) / n) : (v - value) / n;
    }
    void snap(float v)
    {
        value = target = v;
        left = 0;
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
    enum class Mode
    {
        LP,
        HP,
        AP
    };
    float g, h;
    void tune(float hz, double rate)
    {
        g = float(std::tan(std::numbers::pi * hz / rate));
        h = float(1.0 / (1.0 + g * std::numbers::sqrt2_v<float> + g * g));
    }
    struct State
    {
        Pair a{}, b{};
        Pair tick(Pair x, Filter c, Mode mode)
        {
            Pair hp = (x - (c.g + std::numbers::sqrt2_v<float>)*a - b) * c.h;
            Pair bp = c.g * hp + a;
            a = c.g * hp + bp;
            Pair lp = c.g * bp + b;
            b = c.g * bp + lp;
            if (mode == Mode::HP)
                return hp;
            if (mode == Mode::LP)
                return lp;
            return lp - std::numbers::sqrt2_v<float> * bp + hp;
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
constexpr int kOsDelay = 70;
constexpr int kMaxLookahead = 1024;
constexpr int kMaxTotalLatency = kOsDelay + kMaxLookahead;
constexpr int kMaxBoxLen = 512;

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
    float b0, b1, b2, ma1, ma2;
    double m00, m01, m10, m11, invDet;
};

inline BiquadCoeffs makeBiquad(Filter f, Filter::Mode mode)
{
    double g = f.g, h = f.h, sq2 = std::numbers::sqrt2;
    double a1 = 2.0 * h * (g * g - 1.0);
    double a2 = h * (1.0 - sq2 * g + g * g);
    double b0, b1, b2;
    if (mode == Filter::Mode::HP)
    {
        b0 = b2 = h;
        b1 = -2.0 * h;
    }
    else if (mode == Filter::Mode::LP)
    {
        b0 = b2 = h * g * g;
        b1 = 2.0 * b0;
    }
    else // AP2: exact time-reversed denominator
    {
        b0 = a2;
        b1 = a1;
        b2 = 1.0;
    }
    double k = g + sq2;
    // Probe zero-input SVF basis vectors (1,0) and (0,1) for exact SVF <-> DF2T state conversion.
    auto probe = [&](double a, double b) -> std::pair<double, double> {
        auto step = [&](double& sa, double& sb) {
            double hp = (-k * sa - sb) * h;
            double bp = g * hp + sa;
            sa = g * hp + bp;
            double lp = g * bp + sb;
            sb = g * bp + lp;
            if (mode == Filter::Mode::HP)
                return hp;
            if (mode == Filter::Mode::LP)
                return lp;
            return lp - sq2 * bp + hp;
        };
        double y0 = step(a, b);
        double y1 = step(a, b);
        return {y0, y1 + a1 * y0};
    };
    auto [m00, m10] = probe(1.0, 0.0);
    auto [m01, m11] = probe(0.0, 1.0);
    double det = m00 * m11 - m01 * m10;
    return {float(b0), float(b1), float(b2), float(-a1), float(-a2), m00, m01, m10, m11, det != 0.0 ? 1.0 / det : 0.0};
}

template <int MaxDelay, int MaxCh = 2> struct DelayLine
{
    float hist[MaxCh][MaxDelay]{};

    // Safely handles both out-of-place and in-place (src == dst) calls for n <= kBlockSize.
    void process(const float* src, float* dst, int ch, int n, int D)
    {
        if (src == dst)
        {
            alignas(32) float tmp[kBlockSize];
            std::memcpy(tmp, src, size_t(n) * sizeof(float));
            process(tmp, dst, ch, n, D);
            return;
        }
        float* h = hist[ch];
        if (D == 0)
        {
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
    float evenDn[2][dnHist]{};
    float oddDn[2][d]{};
};
} // namespace detail

struct Compressor
{
    Ramp threshold{-20}, ratio{4}, knee{10};
    float rmsSq = 0.f;
    float env = 0.f;
    int holdLeft = 0;
    int holdSamples = 384;
    float rmsAtt = 0.f;
    float rmsRel = 0.f;
    float attCoeff = 0.f;
    float relCoeff = 0.f;
    float slope = 0.75f;
    float quietSq = 0.f;
    float peak = 0.f;

    // 2-stage boxcar (triangular) gain smoother centered inside the 3.0 ms lookahead.
    float box1[detail::kMaxBoxLen]{};
    float box2[detail::kMaxBoxLen]{};
    double boxSum1 = 0.0, boxSum2 = 0.0;
    int boxLen = 72;
    int boxPos = 0;

    void configure(double hz, float db, float r, float width, int lookahead, bool snapInit)
    {
        int n = snapInit ? 0 : int(hz * .05);
        threshold.set(db, n);
        ratio.set(r, n, true);
        knee.set(width, n);
        if (snapInit)
        {
            threshold.snap(db);
            ratio.snap(r);
            knee.snap(width);
        }
        rmsAtt = float(std::exp(-1.0 / (0.0004 * hz)));
        rmsRel = float(std::exp(-1.0 / (0.0025 * hz)));
        attCoeff = float(std::exp(-1.0 / (0.00015 * hz)));
        relCoeff = float(std::exp(-1.0 / (0.035 * hz)));
        holdSamples = std::max(1, int(std::lround(0.008 * hz)));
        int newBox = std::clamp((lookahead * 2) / 5, 1, detail::kMaxBoxLen);
        if (newBox != boxLen || snapInit)
        {
            std::memset(box1, 0, sizeof(box1));
            std::memset(box2, 0, sizeof(box2));
            boxSum1 = boxSum2 = 0.0;
            boxPos = 0;
            boxLen = newBox;
        }
        // Threshold calibrated against peak-equivalent RMS: 10*log10(2 * rmsSq) = db.
        quietSq = 0.5f * std::pow(10.f, (db - width - 0.05f) * 0.1f);
        update();
    }
    void startPlayback()
    {
        for (auto* r : {&threshold, &ratio, &knee})
        {
            r->value = r->target;
            r->left = 0;
        }
        update();
    }
    void update() { slope = 1.f - 1.f / ratio.value; }
    bool ramping() const { return ratio.left || threshold.left || knee.left; }
    void advanceRamps(int n)
    {
        bool upd = ratio.left != 0;
        ratio.advance(n, true);
        threshold.advance(n);
        knee.advance(n);
        if (upd)
            update();
    }
    void snapSilent()
    {
        if (rmsSq <= 1.e-16f)
            rmsSq = 0.f;
        if (env <= 1.e-8f)
            env = 0.f;
        if (env == 0.f && std::abs(boxSum1) <= 1.e-9 && std::abs(boxSum2) <= 1.e-9)
        {
            boxSum1 = boxSum2 = 0.0;
        }
    }
    bool isZero() const
    {
        return rmsSq == 0.f && env == 0.f && boxSum1 == 0.0 && boxSum2 == 0.0;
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
    static int lookaheadSamples(double hz)
    {
        if (!(hz > 0.0))
            return 192;
        return std::clamp(int(std::lround(hz * 0.004)), 16, detail::kMaxLookahead);
    }
    static int totalLatency(double hz) { return detail::kOsDelay + lookaheadSamples(hz); }

    Ramp low{3000}, high{13500}, dry{0}, wet{1}, gain{1}, normal{1}, diff{0}, filtered{0}, effect{1}, off{0}, on{1};
    Filter hp{}, lp{};
    // 6-biquad phase-coherent LR4 split: 4 S-band SVFs [HP_L, HP_L, LP_H, LP_H] + 2 allpass SVFs [AP_L, AP_H].
    Filter::State svfSBand[4]{};
    Filter::State svfAllpass[2]{};
    // Steady-state DF2T states (exact algebraic equivalence with SVFs).
    float bqS1[2][4]{}, bqS2[2][4]{};
    float apS1[2][2]{}, apS2[2][2]{};
    detail::BiquadCoeffs bqHp{}, bqLp{}, bqApL{}, bqApH{};
    bool bqActive = false;

    Compressor comp;
    detail::PlanarStage<std::size(up0), std::size(down0)> first;
    detail::PlanarStage<std::size(up1), std::size(down1)> second;
    detail::PlanarStage<std::size(up2), std::size(down2)> third;
    detail::DelayLine<detail::kMaxTotalLatency> cleanDelay, detectorDelay, bypassed;
    detail::DelayLine<detail::kMaxLookahead> sBandLaDelay;
    detail::DelayLine<detail::kOsDelay> deltaDelay;
    detail::DelayLine<40, 1> gainUpDelay;

    float previous[2]{}, allpass[2]{};
    float lastGainDelta = 0.f;
    int osActiveFrames = 0;
    int quality = 1;
    int lookahead = 192;
    double rate = 0;
    bool bypass = false;
    bool playing = false;
    float meter = 0;
    int silentFrames = 2048;

    void syncToSvf()
    {
        if (!bqActive)
            return;
        for (int c = 0; c < 2; ++c)
        {
            for (int j = 0; j < 4; ++j)
            {
                const auto& co = (j < 2) ? bqHp : bqLp;
                double s1 = bqS1[c][j], s2 = bqS2[c][j];
                svfSBand[j].a[c] = float((co.m11 * s1 - co.m01 * s2) * co.invDet);
                svfSBand[j].b[c] = float((-co.m10 * s1 + co.m00 * s2) * co.invDet);
            }
            for (int j = 0; j < 2; ++j)
            {
                const auto& co = (j == 0) ? bqApL : bqApH;
                double s1 = apS1[c][j], s2 = apS2[c][j];
                svfAllpass[j].a[c] = float((co.m11 * s1 - co.m01 * s2) * co.invDet);
                svfAllpass[j].b[c] = float((-co.m10 * s1 + co.m00 * s2) * co.invDet);
            }
        }
        bqActive = false;
    }

    void syncToBiquad()
    {
        if (bqActive)
            return;
        bqHp = detail::makeBiquad(hp, Filter::Mode::HP);
        bqLp = detail::makeBiquad(lp, Filter::Mode::LP);
        bqApL = detail::makeBiquad(hp, Filter::Mode::AP);
        bqApH = detail::makeBiquad(lp, Filter::Mode::AP);
        for (int c = 0; c < 2; ++c)
        {
            for (int j = 0; j < 4; ++j)
            {
                const auto& co = (j < 2) ? bqHp : bqLp;
                double a = svfSBand[j].a[c], b = svfSBand[j].b[c];
                bqS1[c][j] = float(co.m00 * a + co.m01 * b);
                bqS2[c][j] = float(co.m10 * a + co.m11 * b);
            }
            for (int j = 0; j < 2; ++j)
            {
                const auto& co = (j == 0) ? bqApL : bqApH;
                double a = svfAllpass[j].a[c], b = svfAllpass[j].b[c];
                apS1[c][j] = float(co.m00 * a + co.m01 * b);
                apS2[c][j] = float(co.m10 * a + co.m11 * b);
            }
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
        bool firstInit = (rate == 0.0 || rate != hz);
        if (quality != s.quality || firstInit)
        {
            first = {};
            second = {};
            third = {};
            gainUpDelay = {};
            previous[0] = previous[1] = allpass[0] = allpass[1] = 0.f;
            lastGainDelta = 0.f;
            osActiveFrames = 0;
            quality = s.quality;
        }
        bypass = s.bypass;
        if (bypass)
        {
            if (firstInit)
            {
                rate = hz;
                lookahead = lookaheadSamples(hz);
            }
            return; // Apply pending controls when processing resumes.
        }
        int n = firstInit ? 0 : int(.05 * hz);
        constexpr float bands[][2] = {{700, 6400}, {1200, 6400}, {3000, 13500}, {3000, 20000}};
        float loHz = std::min(bands[s.band][0], float(hz) * .475f);
        float hiHz = std::min(bands[s.band][1], float(hz) * .475f);
        if (firstInit)
        {
            syncToSvf();
            low.snap(loHz);
            high.snap(hiHz);
            hp.tune(loHz, hz);
            lp.tune(hiHz, hz);
        }
        else
        {
            low.set(loHz, n);
            high.set(hiHz, n);
        }
        rate = hz;
        lookahead = lookaheadSamples(hz);
        comp.configure(rate, s.threshold, s.ratio, s.knee, lookahead, firstInit);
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
        if (!comp.isZero() || osActiveFrames != 0)
            return false;
        for (int c = 0; c < channels; ++c)
        {
            if (bqActive)
            {
                for (int j = 0; j < 4; ++j)
                    if (bqS1[c][j] != 0.f || bqS2[c][j] != 0.f)
                        return false;
                for (int j = 0; j < 2; ++j)
                    if (apS1[c][j] != 0.f || apS2[c][j] != 0.f)
                        return false;
            }
            else
            {
                for (const auto& f : svfSBand)
                    if (f.a[c] != 0.f || f.b[c] != 0.f)
                        return false;
                for (const auto& f : svfAllpass)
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
        comp.advanceRamps(n);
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
        comp.snapSilent();
        if (bqActive)
        {
            for (int c = 0; c < channels; ++c)
            {
                for (int j = 0; j < 4; ++j)
                    if (std::abs(bqS1[c][j]) <= 1.e-8f && std::abs(bqS2[c][j]) <= 1.e-8f)
                        bqS1[c][j] = bqS2[c][j] = 0.f;
                for (int j = 0; j < 2; ++j)
                    if (std::abs(apS1[c][j]) <= 1.e-8f && std::abs(apS2[c][j]) <= 1.e-8f)
                        apS1[c][j] = apS2[c][j] = 0.f;
            }
        }
        else
        {
            for (auto& f : svfSBand)
                f.snap();
            for (auto& f : svfAllpass)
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
            const int totLat = detail::kOsDelay + lookahead;
            for (int pos = 0; pos < count; pos += detail::kBlockSize)
            {
                int n = std::min(detail::kBlockSize, count - pos);
                for (int c = 0; c < channels; ++c)
                    bypassed.process(in[c] + pos, out[c] + pos, c, n, totLat);
            }
            meter = 0.f;
            return;
        }

        const int sleepThreshold = detail::kOsDelay + lookahead + 256;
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
            if (silentFrames >= sleepThreshold && statesZero(channels))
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
            silentFrames = std::min(sleepThreshold, silentFrames + count);
        else if (!allZero)
            silentFrames = 0;

        // Catch short S sounds between redraws with a 30 dB/s fallback.
        meter = bypass || !on.value ? 0.f : std::max(comp.peak, meter - float(30 * double(count) / rate));
    }
};
} // namespace light
