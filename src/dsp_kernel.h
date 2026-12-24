// Included by dsp.h once for baseline SIMD (NEON/SSE2/scalar) and, on x86-64,
// once with LIGHT_SIMD_ATTR = __attribute__((target("avx2,fma"))) for AVX2+FMA.
namespace LIGHT_SIMD_NS
{
using Vec = LIGHT_SIMD_VEC;
static constexpr int W = Vec::width;
using F = typename Vec::F;

template <size_t N>
LIGHT_SIMD_ATTR inline void firSym(const float* buf, const float* taps, float* out, int n, const float* addHalf)
{
    constexpr int hiOff = int(2 * N - 1);
    int t = 0;
    for (; t + 4 * W <= n; t += 4 * W)
    {
        F s0 = Vec::zero(), s1 = Vec::zero(), s2 = Vec::zero(), s3 = Vec::zero();
        const float* pLo = buf + t;
        const float* pHi = buf + t + hiOff;
        for (size_t i = 0; i < N; ++i)
        {
            F c = Vec::set1(taps[i]);
            s0 = Vec::fma(Vec::add(Vec::load(pLo + i), Vec::load(pHi - i)), c, s0);
            s1 = Vec::fma(Vec::add(Vec::load(pLo + W + i), Vec::load(pHi + W - i)), c, s1);
            s2 = Vec::fma(Vec::add(Vec::load(pLo + 2 * W + i), Vec::load(pHi + 2 * W - i)), c, s2);
            s3 = Vec::fma(Vec::add(Vec::load(pLo + 3 * W + i), Vec::load(pHi + 3 * W - i)), c, s3);
        }
        if (addHalf)
        {
            F half = Vec::set1(0.5f);
            s0 = Vec::fma(Vec::load(addHalf + t), half, s0);
            s1 = Vec::fma(Vec::load(addHalf + t + W), half, s1);
            s2 = Vec::fma(Vec::load(addHalf + t + 2 * W), half, s2);
            s3 = Vec::fma(Vec::load(addHalf + t + 3 * W), half, s3);
        }
        Vec::store(out + t, s0);
        Vec::store(out + t + W, s1);
        Vec::store(out + t + 2 * W, s2);
        Vec::store(out + t + 3 * W, s3);
    }
    for (; t + W <= n; t += W)
    {
        F s0 = Vec::zero();
        const float* pLo = buf + t;
        const float* pHi = buf + t + hiOff;
        for (size_t i = 0; i < N; ++i)
            s0 = Vec::fma(Vec::add(Vec::load(pLo + i), Vec::load(pHi - i)), Vec::set1(taps[i]), s0);
        if (addHalf)
            s0 = Vec::fma(Vec::load(addHalf + t), Vec::set1(0.5f), s0);
        Vec::store(out + t, s0);
    }
    for (; t < n; ++t)
    {
        float s = 0.f;
        const float* pLo = buf + t;
        const float* pHi = buf + t + hiOff;
        for (size_t i = 0; i < N; ++i)
            s += (pLo[i] + pHi[-int(i)]) * taps[i];
        if (addHalf)
            s += addHalf[t] * 0.5f;
        out[t] = s;
    }
}

template <size_t U, size_t D>
LIGHT_SIMD_ATTR inline void upsample(const float* in, float* hist, const float* tapsX2, float* out, int n)
{
    constexpr int H = int(2 * U - 1);
    alignas(32) float buf[H + kBlockSize * 4];
    alignas(32) float evenOut[kBlockSize * 4];
    std::memcpy(buf, hist, size_t(H) * sizeof(float));
    std::memcpy(buf + H, in, size_t(n) * sizeof(float));
    firSym<U>(buf, tapsX2, evenOut, n, nullptr);
    const float* oddSrc = buf + U;
    int t = 0;
    for (; t + W <= n; t += W)
        Vec::interleaveStore(out + 2 * t, Vec::load(evenOut + t), Vec::load(oddSrc + t));
    for (; t < n; ++t)
    {
        out[2 * t] = evenOut[t];
        out[2 * t + 1] = oddSrc[t];
    }
    std::memcpy(hist, buf + n, size_t(H) * sizeof(float));
}

template <size_t U, size_t D>
LIGHT_SIMD_ATTR inline void upsampleHistoryOnly(const float* in, float* hist, int n)
{
    constexpr int H = int(2 * U - 1);
    if (n >= H)
    {
        std::memcpy(hist, in + (n - H), size_t(H) * sizeof(float));
    }
    else
    {
        std::memmove(hist, hist + n, size_t(H - n) * sizeof(float));
        std::memcpy(hist + (H - n), in, size_t(n) * sizeof(float));
    }
}

template <size_t U, size_t D>
LIGHT_SIMD_ATTR inline void downsample(const float* in, float* histEven, float* histOdd, const float* taps, float* out,
                                       int n)
{
    constexpr int He = int(2 * D - 1);
    constexpr int Ho = int(D);
    alignas(32) float evenBuf[He + kBlockSize * 4];
    alignas(32) float oddBuf[Ho + kBlockSize * 4];
    std::memcpy(evenBuf, histEven, size_t(He) * sizeof(float));
    std::memcpy(oddBuf, histOdd, size_t(Ho) * sizeof(float));
    float* eDst = evenBuf + He;
    float* oDst = oddBuf + Ho;
    int t = 0;
    for (; t + W <= n; t += W)
    {
        F ev, od;
        Vec::deinterleaveLoad(in + 2 * t, ev, od);
        Vec::store(eDst + t, ev);
        Vec::store(oDst + t, od);
    }
    for (; t < n; ++t)
    {
        eDst[t] = in[2 * t];
        oDst[t] = in[2 * t + 1];
    }
    firSym<D>(evenBuf, taps, out, n, oddBuf);
    std::memcpy(histEven, evenBuf + n, size_t(He) * sizeof(float));
    std::memcpy(histOdd, oddBuf + n, size_t(Ho) * sizeof(float));
}

// 4-stage DF2T S-band extractor [HP_L, HP_L, LP_H, LP_H] (exact LR4 bandpass).
LIGHT_SIMD_ATTR inline void filterSBandMono(const BiquadCoeffs& hp, const BiquadCoeffs& lp, float s1[4], float s2[4],
                                            const float* in, float* out, int n)
{
    auto bqScalar = [&](int idx, float x) {
        const auto& c = (idx & 2) ? lp : hp;
        float y = c.b0 * x + s1[idx];
        s1[idx] = c.b1 * x + c.ma1 * y + s2[idx];
        s2[idx] = c.b2 * x + c.ma2 * y;
        return y;
    };
    if (n < 6)
    {
        for (int t = 0; t < n; ++t)
        {
            float x = in[t];
            for (int j = 0; j < 4; ++j)
                x = bqScalar(j, x);
            out[t] = x;
        }
        return;
    }
    alignas(16) float pipe[4]{};
    for (int k = 0; k < 3; ++k)
    {
        for (int j = k; j >= 1; --j)
            pipe[j] = bqScalar(j, pipe[j - 1]);
        pipe[0] = bqScalar(0, in[k]);
    }
    using V4 = simd::Vec4;
    using F4 = typename V4::F;
    F4 b0 = V4::set(hp.b0, hp.b0, lp.b0, lp.b0);
    F4 b1 = V4::set(hp.b1, hp.b1, lp.b1, lp.b1);
    F4 b2 = V4::set(hp.b2, hp.b2, lp.b2, lp.b2);
    F4 ma1 = V4::set(hp.ma1, hp.ma1, lp.ma1, lp.ma1);
    F4 ma2 = V4::set(hp.ma2, hp.ma2, lp.ma2, lp.ma2);
    F4 z1 = V4::load(s1), z2 = V4::load(s2), o = V4::load(pipe);
    for (int t = 3; t < n; ++t)
    {
        F4 x = V4::shiftIn(in[t], o);
        F4 y = V4::fma(b0, x, z1);
        z1 = V4::fma(ma1, y, V4::fma(b1, x, z2));
        z2 = V4::fma(ma2, y, V4::mul(b2, x));
        o = y;
        out[t - 3] = V4::lane3(o);
    }
    V4::store(s1, z1);
    V4::store(s2, z2);
    V4::store(pipe, o);
    for (int k = 1; k <= 3; ++k)
    {
        out[n - 4 + k] = bqScalar(3, pipe[2]);
        for (int j = 2; j >= k; --j)
            pipe[j] = bqScalar(j, pipe[j - 1]);
    }
}

LIGHT_SIMD_ATTR inline void filterSBandStereo(const BiquadCoeffs& hp, const BiquadCoeffs& lp, float s1[2][4],
                                              float s2[2][4], const float* inL, const float* inR, float* outL,
                                              float* outR, int n)
{
    auto bqScalar = [&](int c, int idx, float x) {
        const auto& co = (idx & 2) ? lp : hp;
        float y = co.b0 * x + s1[c][idx];
        s1[c][idx] = co.b1 * x + co.ma1 * y + s2[c][idx];
        s2[c][idx] = co.b2 * x + co.ma2 * y;
        return y;
    };
    if (n < 6)
    {
        for (int t = 0; t < n; ++t)
        {
            float xL = inL[t], xR = inR[t];
            for (int j = 0; j < 4; ++j)
            {
                xL = bqScalar(0, j, xL);
                xR = bqScalar(1, j, xR);
            }
            outL[t] = xL;
            outR[t] = xR;
        }
        return;
    }
    alignas(16) float pipeL[4]{}, pipeR[4]{};
    for (int k = 0; k < 3; ++k)
    {
        for (int j = k; j >= 1; --j)
        {
            pipeL[j] = bqScalar(0, j, pipeL[j - 1]);
            pipeR[j] = bqScalar(1, j, pipeR[j - 1]);
        }
        pipeL[0] = bqScalar(0, 0, inL[k]);
        pipeR[0] = bqScalar(1, 0, inR[k]);
    }
#if LIGHT_SIMD_IS_AVX2
    auto pack = [](const float* lo, const float* hi) LIGHT_SIMD_ATTR {
        return _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(lo)), _mm_loadu_ps(hi), 1);
    };
    auto unpack = [](__m256 v, float* lo, float* hi) LIGHT_SIMD_ATTR {
        _mm_storeu_ps(lo, _mm256_castps256_ps128(v));
        _mm_storeu_ps(hi, _mm256_extractf128_ps(v, 1));
    };
    __m256 b0 = _mm256_set_ps(lp.b0, lp.b0, hp.b0, hp.b0, lp.b0, lp.b0, hp.b0, hp.b0);
    __m256 b1 = _mm256_set_ps(lp.b1, lp.b1, hp.b1, hp.b1, lp.b1, lp.b1, hp.b1, hp.b1);
    __m256 b2 = _mm256_set_ps(lp.b2, lp.b2, hp.b2, hp.b2, lp.b2, lp.b2, hp.b2, hp.b2);
    __m256 ma1 = _mm256_set_ps(lp.ma1, lp.ma1, hp.ma1, hp.ma1, lp.ma1, lp.ma1, hp.ma1, hp.ma1);
    __m256 ma2 = _mm256_set_ps(lp.ma2, lp.ma2, hp.ma2, hp.ma2, lp.ma2, lp.ma2, hp.ma2, hp.ma2);
    __m256 z1 = pack(s1[0], s1[1]), z2 = pack(s2[0], s2[1]), o = pack(pipeL, pipeR);
    for (int t = 3; t < n; ++t)
    {
        __m256 x = simd::Vec8::shiftInStereo(inL[t], inR[t], o);
        __m256 y = _mm256_fmadd_ps(b0, x, z1);
        z1 = _mm256_fmadd_ps(ma1, y, _mm256_fmadd_ps(b1, x, z2));
        z2 = _mm256_fmadd_ps(ma2, y, _mm256_mul_ps(b2, x));
        o = y;
        __m128 lo = _mm256_castps256_ps128(o);
        __m128 hi = _mm256_extractf128_ps(o, 1);
        outL[t - 3] = _mm_cvtss_f32(_mm_shuffle_ps(lo, lo, 3));
        outR[t - 3] = _mm_cvtss_f32(_mm_shuffle_ps(hi, hi, 3));
    }
    unpack(z1, s1[0], s1[1]);
    unpack(z2, s2[0], s2[1]);
    unpack(o, pipeL, pipeR);
#else
    using V4 = simd::Vec4;
    using F4 = typename V4::F;
    F4 b0 = V4::set(hp.b0, hp.b0, lp.b0, lp.b0);
    F4 b1 = V4::set(hp.b1, hp.b1, lp.b1, lp.b1);
    F4 b2 = V4::set(hp.b2, hp.b2, lp.b2, lp.b2);
    F4 ma1 = V4::set(hp.ma1, hp.ma1, lp.ma1, lp.ma1);
    F4 ma2 = V4::set(hp.ma2, hp.ma2, lp.ma2, lp.ma2);
    F4 z1L = V4::load(s1[0]), z2L = V4::load(s2[0]), oL = V4::load(pipeL);
    F4 z1R = V4::load(s1[1]), z2R = V4::load(s2[1]), oR = V4::load(pipeR);
    for (int t = 3; t < n; ++t)
    {
        F4 xL = V4::shiftIn(inL[t], oL);
        F4 xR = V4::shiftIn(inR[t], oR);
        F4 yL = V4::fma(b0, xL, z1L);
        z1L = V4::fma(ma1, yL, V4::fma(b1, xL, z2L));
        z2L = V4::fma(ma2, yL, V4::mul(b2, xL));
        F4 yR = V4::fma(b0, xR, z1R);
        z1R = V4::fma(ma1, yR, V4::fma(b1, xR, z2R));
        z2R = V4::fma(ma2, yR, V4::mul(b2, xR));
        oL = yL;
        oR = yR;
        outL[t - 3] = V4::lane3(oL);
        outR[t - 3] = V4::lane3(oR);
    }
    V4::store(s1[0], z1L);
    V4::store(s2[0], z2L);
    V4::store(pipeL, oL);
    V4::store(s1[1], z1R);
    V4::store(s2[1], z2R);
    V4::store(pipeR, oR);
#endif
    for (int k = 1; k <= 3; ++k)
    {
        outL[n - 4 + k] = bqScalar(0, 3, pipeL[2]);
        outR[n - 4 + k] = bqScalar(1, 3, pipeR[2]);
        for (int j = 2; j >= k; --j)
        {
            pipeL[j] = bqScalar(0, j, pipeL[j - 1]);
            pipeR[j] = bqScalar(1, j, pipeR[j - 1]);
        }
    }
}

// 2-stage phase-alignment allpass [AP_L, AP_H] (exact magnitude 1.000000, matches LR4 S-band phase).
LIGHT_SIMD_ATTR inline void filterAllpass(const BiquadCoeffs& apL, const BiquadCoeffs& apH, float s1[2], float s2[2],
                                          const float* in, float* out, int n)
{
    float z10 = s1[0], z20 = s2[0], z11 = s1[1], z21 = s2[1];
    const float b00 = apL.b0, b10 = apL.b1, b20 = apL.b2, ma10 = apL.ma1, ma20 = apL.ma2;
    const float b01 = apH.b0, b11 = apH.b1, b21 = apH.b2, ma11 = apH.ma1, ma21 = apH.ma2;
    for (int t = 0; t < n; ++t)
    {
        float x = in[t];
        float y0 = b00 * x + z10;
        z10 = b10 * x + ma10 * y0 + z20;
        z20 = b20 * x + ma20 * y0;
        float y1 = b01 * y0 + z11;
        z11 = b11 * y0 + ma11 * y1 + z21;
        z21 = b21 * y0 + ma21 * y1;
        out[t] = y1;
    }
    s1[0] = z10;
    s2[0] = z20;
    s1[1] = z11;
    s2[1] = z21;
}

// Stereo-linked lookahead RMS + Hold + 2-stage boxcar (triangular) gain smoother.
// Produces gainDelta[t] = gain[t] - 1.0f (<= 0.f) and returns true if any sample is non-zero.
LIGHT_SIMD_ATTR inline bool detectGainDelta(Compressor& comp, const float* const sBand[2], int channels,
                                            float* gainDelta, int n)
{
    alignas(32) float energy[kBlockSize];
    alignas(32) float rawRed[kBlockSize];
    alignas(32) float smRed[kBlockSize];

    // 1. Stereo-linked instantaneous squared energy: max(sL^2, sR^2).
    if (channels == 1)
    {
        int i = 0;
        for (; i + W <= n; i += W)
        {
            F s = Vec::load(sBand[0] + i);
            Vec::store(energy + i, Vec::mul(s, s));
        }
        for (; i < n; ++i)
            energy[i] = sBand[0][i] * sBand[0][i];
    }
    else
    {
        int i = 0;
        for (; i + W <= n; i += W)
        {
            F sL = Vec::load(sBand[0] + i), sR = Vec::load(sBand[1] + i);
            Vec::store(energy + i, Vec::max(Vec::mul(sL, sL), Vec::mul(sR, sR)));
        }
        for (; i < n; ++i)
            energy[i] = std::max(sBand[0][i] * sBand[0][i], sBand[1][i] * sBand[1][i]);
    }

    // 2. Fast-rise (0.4 ms) / smooth-fall (2.5 ms) RMS energy (instant onset catch, zero cycle ripple).
    float rms = comp.rmsSq;
    const float rmsAtt = comp.rmsAtt, rmsRel = comp.rmsRel;
    float maxRms = 0.f;
    for (int t = 0; t < n; ++t)
    {
        float e = energy[t];
        rms = e + (rms - e) * (e > rms ? rmsAtt : rmsRel);
        energy[t] = rms;
        maxRms = std::max(maxRms, rms);
    }
    comp.rmsSq = rms;

    // 3. Soft-knee gain computer -> rawRed[0..n-1] (in dB).
    const bool ramping = comp.ramping();
    const float quietSq = ramping ? 1.e-12f : comp.quietSq;
    if (!ramping && maxRms <= quietSq)
    {
        if (comp.env == 0.f && comp.boxSum1 == 0.0 && comp.boxSum2 == 0.0)
        {
            std::memset(gainDelta, 0, size_t(n) * sizeof(float));
            return false;
        }
        std::memset(rawRed, 0, size_t(n) * sizeof(float));
    }
    else if (!ramping)
    {
        const float th = comp.threshold.value, k = comp.knee.value, slope = comp.slope;
        const float tMinusK = th - k, tPlusK = th + k;
        const float inv4K = k > 0.f ? slope * 0.25f / k : 0.f;
        const F vQuiet = Vec::set1(quietSq), vOne = Vec::set1(1.f), vHalf = Vec::set1(0.5f), vTwo = Vec::set1(2.f);
        const F vM120 = Vec::set1(-120.f), vT = Vec::set1(th), vK = Vec::set1(k);
        const F vTmK = Vec::set1(tMinusK), vTpK = Vec::set1(tPlusK);
        const F vSlope = Vec::set1(slope), vInv4K = Vec::set1(inv4K), vZero = Vec::zero();
        int i = 0;
        for (; i + W <= n; i += W)
        {
            F e = Vec::load(energy + i);
            auto act = Vec::gt(e, vQuiet);
            // 10 * log10(2 * rmsSq) = 0.5 * fastDb(2 * rmsSq); calibrated so full-scale sine reads 0 dBFS.
            F db = Vec::select(act, Vec::mul(vHalf, Vec::fastDb(Vec::select(act, Vec::mul(e, vTwo), vOne))), vM120);
            F over = Vec::sub(db, vT);
            F hard = Vec::mul(over, vSlope);
            F ok = Vec::add(over, vK);
            F soft = Vec::mul(Vec::mul(ok, ok), vInv4K);
            F red = Vec::select(Vec::ge(db, vTpK), hard, soft);
            red = Vec::select(Vec::gt(db, vTmK), red, vZero);
            Vec::store(rawRed + i, red);
        }
        for (; i < n; ++i)
        {
            float e = energy[i];
            float db = e > quietSq ? 0.5f * simd::fastDbScalar(2.f * e) : -120.f;
            float r = 0.f;
            if (db > tMinusK)
            {
                float over = db - th;
                r = db >= tPlusK ? over * slope : (over + k) * (over + k) * inv4K;
            }
            rawRed[i] = r;
        }
    }
    else
    {
        for (int t = 0; t < n; ++t)
        {
            if (comp.ratio.left)
            {
                comp.ratio.next(true);
                comp.update();
            }
            float th = comp.threshold.next(), k = comp.knee.next();
            float inv4K = k > 0.f ? comp.slope * 0.25f / k : 0.f;
            float e = energy[t];
            float db = e > quietSq ? 0.5f * simd::fastDbScalar(2.f * e) : -120.f;
            float r = 0.f;
            if (db > th - k)
            {
                float over = db - th;
                r = db >= th + k ? over * comp.slope : (over + k) * (over + k) * inv4K;
            }
            rawRed[t] = r;
        }
    }

    // 4. Fast attack (0.8 ms) + Hold (8 ms, prevents fricative chatter) + Smooth release (35 ms)
    //    followed by 2-stage boxcar (triangular) gain smoother aligned with the 3.0 ms lookahead.
    float env = comp.env;
    int hold = comp.holdLeft;
    const int holdSamples = comp.holdSamples;
    const float att = comp.attCoeff, rel = comp.relCoeff;
    const int M = comp.boxLen;
    const double invM = 1.0 / double(M);
    double s1 = comp.boxSum1, s2 = comp.boxSum2;
    int bi = comp.boxPos;
    float* b1 = comp.box1;
    float* b2 = comp.box2;
    float pk = comp.peak;
    float maxSm = 0.f;

    for (int t = 0; t < n; ++t)
    {
        float r = rawRed[t];
        if (r >= env)
        {
            env = r + (env - r) * att;
            hold = holdSamples;
        }
        else if (hold > 0)
        {
            --hold;
        }
        else
        {
            env = r + (env - r) * rel;
        }
        s1 += double(env) - double(b1[bi]);
        b1[bi] = env;
        float v1 = float(std::max(0.0, s1 * invM));
        s2 += double(v1) - double(b2[bi]);
        b2[bi] = v1;
        if (++bi == M)
            bi = 0;
        float sm = float(std::max(0.0, s2 * invM));
        smRed[t] = sm;
        pk = std::max(pk, sm);
        maxSm = std::max(maxSm, sm);
    }
    comp.env = env;
    comp.holdLeft = hold;
    comp.boxSum1 = s1;
    comp.boxSum2 = s2;
    comp.boxPos = bi;
    comp.peak = pk;

    if (maxSm == 0.f)
    {
        std::memset(gainDelta, 0, size_t(n) * sizeof(float));
        return false;
    }

    // 5. Convert smoothed reduction dB -> gainDelta = 10^(-smRed/20) - 1.0f.
    const F vOne = Vec::set1(1.f);
    int i = 0;
    for (; i + W <= n; i += W)
        Vec::store(gainDelta + i, Vec::sub(Vec::gainFromDb(Vec::load(smRed + i)), vOne));
    for (; i < n; ++i)
        gainDelta[i] = simd::gainFromDbScalar(smRed[i]) - 1.f;
    return true;
}

template <int Os>
LIGHT_SIMD_ATTR inline void interpGainAndMul(float* sOs, const float* gBase, float prevG, int n)
{
    constexpr float invOs = 1.f / float(Os);
    float prev = prevG;
    for (int t = 0; t < n; ++t)
    {
        float cur = gBase[t];
        float step = (cur - prev) * invOs;
        float g = prev;
        float* dst = sOs + t * Os;
        for (int k = 0; k < Os; ++k)
        {
            g += step;
            dst[k] *= g;
        }
        prev = cur;
    }
}

LIGHT_SIMD_ATTR inline void mixSplitSteady(const float* clean, const float* delta, const float* det, float* out, int n,
                                           float wC, float wDelta, float wDet)
{
    if (wC == 1.f && wDelta == 1.f && wDet == 0.f)
    {
        int i = 0;
        for (; i + W <= n; i += W)
            Vec::store(out + i, Vec::add(Vec::load(clean + i), Vec::load(delta + i)));
        for (; i < n; ++i)
            out[i] = clean[i] + delta[i];
        return;
    }
    if (wC == 1.f && wDelta == 0.f && wDet == 0.f)
    {
        if (out != clean)
            std::memcpy(out, clean, size_t(n) * sizeof(float));
        return;
    }
    int i = 0;
    F vc = Vec::set1(wC), vd = Vec::set1(wDelta), vf = Vec::set1(wDet);
    if (wDet == 0.f)
    {
        for (; i + W <= n; i += W)
            Vec::store(out + i, Vec::fma(Vec::load(delta + i), vd, Vec::mul(Vec::load(clean + i), vc)));
        for (; i < n; ++i)
            out[i] = clean[i] * wC + delta[i] * wDelta;
    }
    else
    {
        for (; i + W <= n; i += W)
        {
            F v = Vec::fma(Vec::load(delta + i), vd, Vec::mul(Vec::load(clean + i), vc));
            Vec::store(out + i, Vec::fma(Vec::load(det + i), vf, v));
        }
        for (; i < n; ++i)
            out[i] = clean[i] * wC + delta[i] * wDelta + det[i] * wDet;
    }
}

template <int Q, int C, class DspT>
LIGHT_SIMD_ATTR inline void renderBlock(DspT& dsp, float** in, float** out, int offset, int n)
{
    constexpr int osAlignDelay[] = {70, 21, 9, 5};
    constexpr int upGainDelay[] = {0, 29, 35, 38};
    constexpr int B = kBlockSize;
    const int la = dsp.lookahead;
    const int totLat = kOsDelay + la;

    const float* inPtr[2] = {in[0] + offset, C == 2 ? in[1] + offset : nullptr};
    float* outPtr[2] = {out[0] + offset, C == 2 ? out[1] + offset : nullptr};

    alignas(32) float cleanAp[C][B];
    alignas(32) float sBand[C][B];
    alignas(32) float sBandLa[C][B];
    alignas(32) float deltaBuf[C][B];
    alignas(32) float deltaAligned[C][B];
    alignas(32) float cleanTotal[C][B];
    alignas(32) float detTotal[C][B];
    alignas(32) float gainDelta[B];
    alignas(32) float gainAligned[B];

    // 1. 6-biquad exact phase-coherent LR4 crossover -> sBand & cleanAp (0.000 dB flat sum).
    if (!dsp.low.left && !dsp.high.left)
    {
        dsp.syncToBiquad();
        if constexpr (C == 1)
        {
            filterSBandMono(dsp.bqHp, dsp.bqLp, dsp.bqS1[0], dsp.bqS2[0], inPtr[0], sBand[0], n);
            filterAllpass(dsp.bqApL, dsp.bqApH, dsp.apS1[0], dsp.apS2[0], inPtr[0], cleanAp[0], n);
        }
        else
        {
            filterSBandStereo(dsp.bqHp, dsp.bqLp, dsp.bqS1, dsp.bqS2, inPtr[0], inPtr[1], sBand[0], sBand[1], n);
            filterAllpass(dsp.bqApL, dsp.bqApH, dsp.apS1[0], dsp.apS2[0], inPtr[0], cleanAp[0], n);
            filterAllpass(dsp.bqApL, dsp.bqApH, dsp.apS1[1], dsp.apS2[1], inPtr[1], cleanAp[1], n);
        }
    }
    else
    {
        dsp.syncToSvf();
        for (int t = 0; t < n; ++t)
        {
            if (dsp.low.left)
                dsp.hp.tune(dsp.low.next(), dsp.rate);
            if (dsp.high.left)
                dsp.lp.tune(dsp.high.next(), dsp.rate);
            Pair x{inPtr[0][t], C == 2 ? inPtr[1][t] : 0.f};
            Pair sb = dsp.svfSBand[0].tick(x, dsp.hp, Filter::Mode::HP);
            sb = dsp.svfSBand[1].tick(sb, dsp.hp, Filter::Mode::HP);
            sb = dsp.svfSBand[2].tick(sb, dsp.lp, Filter::Mode::LP);
            sb = dsp.svfSBand[3].tick(sb, dsp.lp, Filter::Mode::LP);
            Pair ap = dsp.svfAllpass[0].tick(x, dsp.hp, Filter::Mode::AP);
            ap = dsp.svfAllpass[1].tick(ap, dsp.lp, Filter::Mode::AP);
            sBand[0][t] = sb[0];
            cleanAp[0][t] = ap[0];
            if constexpr (C == 2)
            {
                sBand[1][t] = sb[1];
                cleanAp[1][t] = ap[1];
            }
        }
    }

    // 2. Stereo-linked lookahead RMS + hold + triangular-smooth detector (at 1x base rate).
    const float* sbPtrs[2] = {sBand[0], C == 2 ? sBand[1] : nullptr};
    bool gainActive = detectGainDelta(dsp.comp, sbPtrs, C, gainDelta, n);

    // 3. Delay cleanAp & detector by full latency (la + 70), and delay sBand by lookahead (la).
    for (int c = 0; c < C; ++c)
    {
        dsp.cleanDelay.process(cleanAp[c], cleanTotal[c], c, n, totLat);
        dsp.detectorDelay.process(sBand[c], detTotal[c], c, n, totLat);
        dsp.sBandLaDelay.process(sBand[c], sBandLa[c], c, n, la);
    }

    // 4. Compute split-band attenuation delta = sBand_la * (gain - 1), optionally oversampled.
    if constexpr (Q == 0)
    {
        if (!gainActive)
        {
            for (int c = 0; c < C; ++c)
                std::memset(deltaBuf[c], 0, size_t(n) * sizeof(float));
        }
        else
        {
            for (int c = 0; c < C; ++c)
            {
                int i = 0;
                for (; i + W <= n; i += W)
                    Vec::store(deltaBuf[c] + i, Vec::mul(Vec::load(sBandLa[c] + i), Vec::load(gainDelta + i)));
                for (; i < n; ++i)
                    deltaBuf[c][i] = sBandLa[c][i] * gainDelta[i];
            }
        }
    }
    else
    {
        // Delay gainDelta by upsampler group delay so gain lands on the exact same sBand sample.
        dsp.gainUpDelay.process(gainDelta, gainAligned, 0, n, upGainDelay[Q]);
        bool anyGain = gainActive;
        if (!anyGain)
        {
            for (int i = 0; i < n; ++i)
                if (gainAligned[i] != 0.f)
                {
                    anyGain = true;
                    break;
                }
        }
        if (anyGain)
            dsp.osActiveFrames = 256;

        if (dsp.osActiveFrames == 0)
        {
            // Exact fast-skip: keep upsampler history warm, skip FIR MACs while delta is identically 0.
            for (int c = 0; c < C; ++c)
            {
                upsampleHistoryOnly<std::size(up0), std::size(down0)>(sBandLa[c], dsp.first.audUp[c], n);
                std::memset(deltaBuf[c], 0, size_t(n) * sizeof(float));
            }
            dsp.lastGainDelta = 0.f;
        }
        else
        {
            const float prevG = dsp.lastGainDelta;
            dsp.lastGainDelta = gainAligned[n - 1];
            dsp.osActiveFrames = std::max(0, dsp.osActiveFrames - n);

            if constexpr (Q == 1)
            {
                alignas(32) float a1[B * 2];
                for (int c = 0; c < C; ++c)
                {
                    upsample<std::size(up0), std::size(down0)>(sBandLa[c], dsp.first.audUp[c], up0x2.data(), a1, n);
                    interpGainAndMul<2>(a1, gainAligned, prevG, n);
                    downsample<std::size(up0), std::size(down0)>(a1, dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                                 deltaBuf[c], n);
                }
            }
            else if constexpr (Q == 2)
            {
                alignas(32) float a1[B * 2], a2[B * 4];
                for (int c = 0; c < C; ++c)
                {
                    upsample<std::size(up0), std::size(down0)>(sBandLa[c], dsp.first.audUp[c], up0x2.data(), a1, n);
                    upsample<std::size(up1), std::size(down1)>(a1, dsp.second.audUp[c], up1x2.data(), a2, n * 2);
                    interpGainAndMul<4>(a2, gainAligned, prevG, n);
                    downsample<std::size(up1), std::size(down1)>(a2, dsp.second.evenDn[c], dsp.second.oddDn[c], down1,
                                                                 a1, n * 2);
                    downsample<std::size(up0), std::size(down0)>(a1, dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                                 deltaBuf[c], n);
                    float prev = dsp.previous[c], ap = dsp.allpass[c];
                    for (int t = 0; t < n; ++t)
                    {
                        float y = deltaBuf[c][t];
                        ap = prev + (y - ap) * -0.2f;
                        prev = y;
                        deltaBuf[c][t] = ap;
                    }
                    dsp.previous[c] = prev;
                    dsp.allpass[c] = ap;
                }
            }
            else
            {
                alignas(32) float a1[B * 2], a2[B * 4], a3[B * 8];
                for (int c = 0; c < C; ++c)
                {
                    upsample<std::size(up0), std::size(down0)>(sBandLa[c], dsp.first.audUp[c], up0x2.data(), a1, n);
                    upsample<std::size(up1), std::size(down1)>(a1, dsp.second.audUp[c], up1x2.data(), a2, n * 2);
                    upsample<std::size(up2), std::size(down2)>(a2, dsp.third.audUp[c], up2x2.data(), a3, n * 4);
                    interpGainAndMul<8>(a3, gainAligned, prevG, n);
                    downsample<std::size(up2), std::size(down2)>(a3, dsp.third.evenDn[c], dsp.third.oddDn[c], down2, a2,
                                                                 n * 4);
                    downsample<std::size(up1), std::size(down1)>(a2, dsp.second.evenDn[c], dsp.second.oddDn[c], down1,
                                                                 a1, n * 2);
                    downsample<std::size(up0), std::size(down0)>(a1, dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                                 deltaBuf[c], n);
                    constexpr float alpha = 1.f / 7.f;
                    float prev = dsp.previous[c], ap = dsp.allpass[c];
                    for (int t = 0; t < n; ++t)
                    {
                        float y = deltaBuf[c][t];
                        ap = prev + (y - ap) * alpha;
                        prev = y;
                        deltaBuf[c][t] = ap;
                    }
                    dsp.previous[c] = prev;
                    dsp.allpass[c] = ap;
                }
            }
        }
    }

    for (int c = 0; c < C; ++c)
        dsp.deltaDelay.process(deltaBuf[c], deltaAligned[c], c, n, osAlignDelay[Q]);

    // 5. Phase-coherent output blend (Normal / Diff / Filter / Mix / Make Up / On-Off).
    //    wetSig = cleanTotal + deltaAligned
    //    mixed  = cleanTotal + deltaAligned * wet
    //    diff   = cleanTotal - mixed = -deltaAligned * wet
    if (!dsp.outputRamping())
    {
        const float gn = dsp.gain.value * dsp.normal.value;
        const float efOn = dsp.effect.value * dsp.on.value;
        const float wC = gn * efOn + dsp.off.value;
        const float wDelta = (gn - dsp.diff.value) * dsp.wet.value * efOn;
        const float wDet = dsp.filtered.value * dsp.on.value;
        for (int c = 0; c < C; ++c)
            mixSplitSteady(cleanTotal[c], deltaAligned[c], detTotal[c], outPtr[c], n, wC, wDelta, wDet);
    }
    else
    {
        for (int t = 0; t < n; ++t)
        {
            float w = dsp.wet.next(), g = dsp.gain.next();
            dsp.dry.next();
            float nm = dsp.normal.next(), df = dsp.diff.next();
            float ef = dsp.effect.next(), fl = dsp.filtered.next();
            float ov = dsp.on.next(), fv = dsp.off.next();
            for (int c = 0; c < C; ++c)
            {
                float cl = cleanTotal[c][t];
                float dm = deltaAligned[c][t] * w;
                float y = (cl + dm) * g * nm - dm * df;
                y = y * ef + detTotal[c][t] * fl;
                outPtr[c][t] = y * ov + cl * fv;
            }
        }
    }
}

template <int Q, int C, class DspT>
LIGHT_SIMD_ATTR void renderLoop(DspT& dsp, float** in, float** out, int count)
{
    for (int pos = 0; pos < count; pos += kBlockSize)
    {
        int n = std::min(kBlockSize, count - pos);
        renderBlock<Q, C>(dsp, in, out, pos, n);
    }
}

} // namespace LIGHT_SIMD_NS
