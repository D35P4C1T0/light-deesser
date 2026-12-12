#pragma once
#include "detector_log.h"
#include "taps.h"
#include <algorithm>
#include <array>
#include <cmath>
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

// Mirrored history keeps both ends of each symmetric FIR contiguous.
template <class T, int N> struct History
{
    T samples[2 * N]{};
    int pos = 0;
    T* push(T x)
    {
        if (!pos)
            pos = N;
        --pos;
        samples[pos] = samples[pos + N] = x;
        return samples + pos;
    }
};
template <class T, size_t N> inline T fir(const T* x, const float (&taps)[N])
{
    T sum{};
    for (size_t i = 0; i < N; ++i)
        sum += (x[i] + x[2 * N - 1 - i]) * taps[i];
    return sum;
}

template <auto& Up, auto& Down> struct Stage
{
    static constexpr int u = std::size(Up), d = std::size(Down);
    History<Frame, 2 * u> input;
    History<Pair, 2 * d> even;
    History<Pair, d + 1> odd;
    template <class Next> Pair process(Frame x, Next next)
    {
        auto p = input.push(x + x);
        auto a = next(fir(p, Up));
        auto b = next(p[u - 1] * 0.5f);
        return fir(even.push(a), Down) + odd.push(b)[d] * 0.5f;
    }
};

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
    Pair tick(Frame x, int channels)
    {
        if (attack.left || release.left || ratio.left)
        {
            attack.next();
            release.next();
            ratio.next(true);
            update();
        }
        float quietLimit = (threshold.left || knee.left) ? 1.e-5f : quiet;
        float t = threshold.next(), k = knee.next();
        Pair out{};
        for (int i = 0; i < channels; ++i)
        {
            float v = std::abs(x[i + 2]);
            float db = v > quietLimit ? 20.f * detectorLog(v) : -100.f;
            float reduction = 0;
            if (db > t - k)
            {
                float over = db - t;
                if (db >= t + k)
                    reduction = over * slope;
                else
                {
                    over += k;
                    reduction = slope * .25f * over * over / k;
                }
            }
            for (float& e : env[i])
            {
                e = reduction + (e - reduction) * (reduction > e ? rise : fall);
                reduction = e;
            }
            peak = std::max(peak, reduction);
            float gain = reduction == 0 ? 1.f : reduction < 100 ? std::pow(10.f, -reduction * .05f) : 0.f;
            out[i] = x[i] * gain;
        }
        return out;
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

struct DSP
{
    // Ramp both detector cutoffs from 5 Hz over the first 50 ms.
    Ramp low{5}, high{5}, dry{0}, wet{1}, gain{1}, normal{1}, diff{0}, filtered{0}, effect{1}, off{0}, on{1};
    Filter hp{}, lp{};
    Filter::State filters[3][4]{};
    Compressor comp;
    Stage<up0, down0> first;
    Stage<up1, down1> second;
    Stage<up2, down2> third;
    History<Pair, 71> dryDelay, detector, processed, bypassed;
    Pair previous{}, allpass{};
    int quality = 1, compressorQuality = 1;
    double rate = 0;
    bool bypass = false;
    bool playing = false;
    float meter = 0;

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
            previous = allpass = Pair{};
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

    template <int Q> void render(float** in, float** out, int channels, int count)
    {
        constexpr int delay[] = {70, 21, 9, 5};
        for (int i = 0; i < count; ++i)
        {
            Pair x{in[0][i], channels == 2 ? in[1][i] : 0.f};
            Pair result;
            if (bypass)
                result = bypassed.push(x)[70];
            else
            {
                Pair clean = dryDelay.push(x)[70];
                if (low.left)
                    hp.tune(low.next(), rate);
                if (high.left)
                    lp.tune(high.next(), rate);
                Pair side = x;
                for (auto& f : filters)
                {
                    side = f[0].tick(side, hp, true);
                    side = f[1].tick(side, hp, true);
                    side = f[2].tick(side, lp, false);
                    side = f[3].tick(side, lp, false);
                }
                Frame block{x[0], x[1], side[0], side[1]};
                auto compress = [&](Frame a) { return comp.tick(a, channels); };
                auto stage3 = [&](Frame a) {
                    if constexpr (Q == 3)
                        return third.process(a, compress);
                    else
                        return compress(a);
                };
                auto stage2 = [&](Frame a) {
                    if constexpr (Q >= 2)
                        return second.process(a, stage3);
                    else
                        return compress(a);
                };
                Pair y;
                if constexpr (Q == 0)
                    y = compress(block);
                else
                    y = first.process(block, stage2);
                if constexpr (Q >= 2)
                {
                    constexpr float alpha = Q == 2 ? -.2f : 1.f / 7;
                    allpass = previous + (y - allpass) * alpha;
                    previous = y;
                    y = allpass;
                }
                y = processed.push(y)[delay[Q]] * wet.next() + clean * dry.next();
                Pair difference = clean - y;
                y = y * gain.next() * normal.next() + difference * diff.next();
                y = y * effect.next() + detector.push(side)[70] * filtered.next();
                result = y * on.next() + clean * off.next();
            }
            for (int c = 0; c < channels; ++c)
                out[c][i] = result[c];
        }
        for (auto& channel : comp.env)
            for (float& e : channel)
                if (std::abs(e) <= 1.e-8f)
                    e = 0;
        for (auto& section : filters)
            for (auto& f : section)
                f.snap();
    }
    void process(float** in, float** out, int channels, int count)
    {
        comp.peak = 0;
        switch (quality)
        {
        case 0:
            render<0>(in, out, channels, count);
            break;
        case 1:
            render<1>(in, out, channels, count);
            break;
        case 2:
            render<2>(in, out, channels, count);
            break;
        case 3:
            render<3>(in, out, channels, count);
            break;
        }
        // Catch short S sounds between redraws with a 30 dB/s fallback.
        meter = bypass || !on.value ? 0.f : std::max(comp.peak, meter - float(30 * double(count) / rate));
    }
};
} // namespace light
