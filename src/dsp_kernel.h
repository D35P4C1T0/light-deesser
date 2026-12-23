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

LIGHT_SIMD_ATTR inline float maxAbs(const float* p, int count)
{
    F vmax = Vec::zero();
    int t = 0;
    for (; t + W <= count; t += W)
        vmax = Vec::max(vmax, Vec::abs(Vec::load(p + t)));
    float m = Vec::hmax(vmax);
    for (; t < count; ++t)
        m = std::max(m, std::abs(p[t]));
    return m;
}

LIGHT_SIMD_ATTR inline void computeRawReduction(const Compressor& comp, const float* side, float* rawRed, int count)
{
    const float quietLimit = comp.quiet;
    const float th = comp.threshold.value, k = comp.knee.value, slope = comp.slope;
    const float tMinusK = th - k, tPlusK = th + k;
    const float inv4K = k > 0.f ? slope * 0.25f / k : 0.f;

    const F vQuiet = Vec::set1(quietLimit), vOne = Vec::set1(1.f), vM100 = Vec::set1(-100.f);
    const F vT = Vec::set1(th), vK = Vec::set1(k), vTmK = Vec::set1(tMinusK), vTpK = Vec::set1(tPlusK);
    const F vSlope = Vec::set1(slope), vInv4K = Vec::set1(inv4K), vZero = Vec::zero();
    int i = 0;
    for (; i + W <= count; i += W)
    {
        F v = Vec::abs(Vec::load(side + i));
        auto act = Vec::gt(v, vQuiet);
        F db = Vec::select(act, Vec::fastDb(Vec::select(act, v, vOne)), vM100);
        F over = Vec::sub(db, vT);
        F hard = Vec::mul(over, vSlope);
        F ok = Vec::add(over, vK);
        F soft = Vec::mul(Vec::mul(ok, ok), vInv4K);
        F red = Vec::select(Vec::ge(db, vTpK), hard, soft);
        red = Vec::select(Vec::gt(db, vTmK), red, vZero);
        Vec::store(rawRed + i, red);
    }
    for (; i < count; ++i)
    {
        float v = std::abs(side[i]);
        float db = v > quietLimit ? simd::fastDbScalar(v) : -100.f;
        float r = 0.f;
        if (db > tMinusK)
        {
            float over = db - th;
            if (db >= tPlusK)
                r = over * slope;
            else
            {
                over += k;
                r = over * over * inv4K;
            }
        }
        rawRed[i] = r;
    }
}

LIGHT_SIMD_ATTR inline void applyGain(const float* aud, const float* smRed, float* out, int count)
{
    int i = 0;
    for (; i + W <= count; i += W)
        Vec::store(out + i, Vec::mul(Vec::load(aud + i), Vec::gainFromDb(Vec::load(smRed + i))));
    for (; i < count; ++i)
        out[i] = aud[i] * simd::gainFromDbScalar(smRed[i]);
}

LIGHT_SIMD_ATTR inline void compressChannelSteady(Compressor& comp, const float* aud, const float* side, float* out,
                                                  int ch, int count)
{
    float e0 = comp.env[ch][0], e1 = comp.env[ch][1], e2 = comp.env[ch][2];
    const float rise = comp.rise, fall = comp.fall;

    if (maxAbs(side, count) <= comp.quiet)
    {
        if (e0 == 0.f && e1 == 0.f && e2 == 0.f)
        {
            if (out != aud)
                std::memcpy(out, aud, size_t(count) * sizeof(float));
            return;
        }
        alignas(32) float smRed[kBlockSize * 8];
        float pk = comp.peak;
        for (int i = 0; i < count; ++i)
        {
            e0 *= fall;
            e1 = e0 + (e1 - e0) * (e0 > e1 ? rise : fall);
            e2 = e1 + (e2 - e1) * (e1 > e2 ? rise : fall);
            pk = std::max(pk, e2);
            smRed[i] = e2;
        }
        comp.env[ch][0] = e0;
        comp.env[ch][1] = e1;
        comp.env[ch][2] = e2;
        comp.peak = pk;
        applyGain(aud, smRed, out, count);
        return;
    }

    alignas(32) float rawRed[kBlockSize * 8];
    alignas(32) float smRed[kBlockSize * 8];
    computeRawReduction(comp, side, rawRed, count);

    float pk = comp.peak;
    if (count >= 4)
    {
        auto stepScalar = [&](float in, float& st) {
            st = in + (st - in) * (in > st ? rise : fall);
            return st;
        };
        float o0 = stepScalar(rawRed[0], e0);
        float o1 = stepScalar(o0, e1);
        o0 = stepScalar(rawRed[1], e0);

        using V4 = simd::Vec4;
        typename V4::F ve = V4::set(e0, e1, e2, 0.f);
        typename V4::F vo = V4::set(o0, o1, e2, 0.f);
        const typename V4::F vRise = V4::set1(rise), vFall = V4::set1(fall);
        typename V4::F vPeak = V4::set1(pk);

        for (int i = 2; i < count; ++i)
        {
            typename V4::F inV = V4::shiftIn(rawRed[i], vo);
            typename V4::F c = V4::select(V4::gt(inV, ve), vRise, vFall);
            ve = V4::fma(V4::sub(ve, inV), c, inV);
            vo = ve;
            vPeak = V4::max(vPeak, ve);
            smRed[i - 2] = V4::lane2(ve);
        }
        alignas(16) float st[4], outv[4];
        V4::store(st, ve);
        V4::store(outv, vo);
        e0 = st[0];
        e1 = st[1];
        e2 = st[2];
        pk = std::max(pk, V4::lane2(vPeak));
        smRed[count - 2] = stepScalar(outv[1], e2);
        pk = std::max(pk, e2);
        o1 = stepScalar(outv[0], e1);
        smRed[count - 1] = stepScalar(o1, e2);
        pk = std::max(pk, e2);
    }
    else
    {
        for (int i = 0; i < count; ++i)
        {
            float r = rawRed[i];
            e0 = r + (e0 - r) * (r > e0 ? rise : fall);
            e1 = e0 + (e1 - e0) * (e0 > e1 ? rise : fall);
            e2 = e1 + (e2 - e1) * (e1 > e2 ? rise : fall);
            pk = std::max(pk, e2);
            smRed[i] = e2;
        }
    }
    comp.env[ch][0] = e0;
    comp.env[ch][1] = e1;
    comp.env[ch][2] = e2;
    comp.peak = pk;
    applyGain(aud, smRed, out, count);
}

// Stereo steady compressor: runs L and R 3-stage wavefront envelopes in parallel to hide latency.
LIGHT_SIMD_ATTR inline void compressStereoSteady(Compressor& comp, const float* const aud[2],
                                                 const float* const side[2], float* const out[2], int count)
{
    bool actL = maxAbs(side[0], count) > comp.quiet;
    bool actR = maxAbs(side[1], count) > comp.quiet;
    if (!actL || !actR || count < 4)
    {
        compressChannelSteady(comp, aud[0], side[0], out[0], 0, count);
        compressChannelSteady(comp, aud[1], side[1], out[1], 1, count);
        return;
    }

    alignas(32) float rawL[kBlockSize * 8], rawR[kBlockSize * 8];
    alignas(32) float smL[kBlockSize * 8], smR[kBlockSize * 8];
    computeRawReduction(comp, side[0], rawL, count);
    computeRawReduction(comp, side[1], rawR, count);

    const float rise = comp.rise, fall = comp.fall;
    auto stepScalar = [&](float in, float& st) {
        st = in + (st - in) * (in > st ? rise : fall);
        return st;
    };
    float eL0 = comp.env[0][0], eL1 = comp.env[0][1], eL2 = comp.env[0][2];
    float eR0 = comp.env[1][0], eR1 = comp.env[1][1], eR2 = comp.env[1][2];

    float oL0 = stepScalar(rawL[0], eL0), oL1 = stepScalar(oL0, eL1);
    oL0 = stepScalar(rawL[1], eL0);
    float oR0 = stepScalar(rawR[0], eR0), oR1 = stepScalar(oR0, eR1);
    oR0 = stepScalar(rawR[1], eR0);

    float pk = comp.peak;
#if LIGHT_SIMD_IS_AVX2
    // Single 256-bit register holds [eL0, eL1, eL2, 0 | eR0, eR1, eR2, 0] for both channels simultaneously.
    __m256 ve = _mm256_set_ps(0.f, eR2, eR1, eR0, 0.f, eL2, eL1, eL0);
    __m256 vo = _mm256_set_ps(0.f, eR2, oR1, oR0, 0.f, eL2, oL1, oL0);
    const __m256 vRise = _mm256_set1_ps(rise), vFall = _mm256_set1_ps(fall);
    __m256 vPeak = _mm256_set1_ps(pk);
    for (int i = 2; i < count; ++i)
    {
        __m256 inV = simd::Vec8::shiftInStereo(rawL[i], rawR[i], vo);
        __m256 c = _mm256_blendv_ps(vFall, vRise, _mm256_cmp_ps(inV, ve, _CMP_GT_OQ));
        ve = _mm256_fmadd_ps(_mm256_sub_ps(ve, inV), c, inV);
        vo = ve;
        vPeak = _mm256_max_ps(vPeak, ve);
        __m128 lo = _mm256_castps256_ps128(ve);
        __m128 hi = _mm256_extractf128_ps(ve, 1);
        smL[i - 2] = _mm_cvtss_f32(_mm_movehl_ps(lo, lo));
        smR[i - 2] = _mm_cvtss_f32(_mm_movehl_ps(hi, hi));
    }
    alignas(32) float st[8], outv[8], pkv[8];
    _mm256_store_ps(st, ve);
    _mm256_store_ps(outv, vo);
    _mm256_store_ps(pkv, vPeak);
    eL0 = st[0];
    eL1 = st[1];
    eL2 = st[2];
    eR0 = st[4];
    eR1 = st[5];
    eR2 = st[6];
    pk = std::max(pk, std::max(pkv[2], pkv[6]));
    smL[count - 2] = stepScalar(outv[1], eL2);
    smR[count - 2] = stepScalar(outv[5], eR2);
    pk = std::max(pk, std::max(eL2, eR2));
    oL1 = stepScalar(outv[0], eL1);
    oR1 = stepScalar(outv[4], eR1);
    smL[count - 1] = stepScalar(oL1, eL2);
    smR[count - 1] = stepScalar(oR1, eR2);
    pk = std::max(pk, std::max(eL2, eR2));
#else
    using V4 = simd::Vec4;
    using F4 = typename V4::F;
    F4 veL = V4::set(eL0, eL1, eL2, 0.f), voL = V4::set(oL0, oL1, eL2, 0.f);
    F4 veR = V4::set(eR0, eR1, eR2, 0.f), voR = V4::set(oR0, oR1, eR2, 0.f);
    const F4 vRise = V4::set1(rise), vFall = V4::set1(fall);
    F4 vPeak = V4::set1(pk);
    for (int i = 2; i < count; ++i)
    {
        F4 inL = V4::shiftIn(rawL[i], voL);
        F4 inR = V4::shiftIn(rawR[i], voR);
        F4 cL = V4::select(V4::gt(inL, veL), vRise, vFall);
        F4 cR = V4::select(V4::gt(inR, veR), vRise, vFall);
        veL = V4::fma(V4::sub(veL, inL), cL, inL);
        veR = V4::fma(V4::sub(veR, inR), cR, inR);
        voL = veL;
        voR = veR;
        vPeak = V4::max(vPeak, V4::max(veL, veR));
        smL[i - 2] = V4::lane2(veL);
        smR[i - 2] = V4::lane2(veR);
    }
    alignas(16) float stL[4], stR[4], outL[4], outR[4];
    V4::store(stL, veL);
    V4::store(stR, veR);
    V4::store(outL, voL);
    V4::store(outR, voR);
    eL0 = stL[0];
    eL1 = stL[1];
    eL2 = stL[2];
    eR0 = stR[0];
    eR1 = stR[1];
    eR2 = stR[2];
    pk = std::max(pk, V4::lane2(vPeak));
    smL[count - 2] = stepScalar(outL[1], eL2);
    smR[count - 2] = stepScalar(outR[1], eR2);
    pk = std::max(pk, std::max(eL2, eR2));
    oL1 = stepScalar(outL[0], eL1);
    oR1 = stepScalar(outR[0], eR1);
    smL[count - 1] = stepScalar(oL1, eL2);
    smR[count - 1] = stepScalar(oR1, eR2);
    pk = std::max(pk, std::max(eL2, eR2));
#endif

    comp.env[0][0] = eL0;
    comp.env[0][1] = eL1;
    comp.env[0][2] = eL2;
    comp.env[1][0] = eR0;
    comp.env[1][1] = eR1;
    comp.env[1][2] = eR2;
    comp.peak = pk;

    applyGain(aud[0], smL, out[0], count);
    applyGain(aud[1], smR, out[1], count);
}

LIGHT_SIMD_ATTR inline void filterDF2TMono(const BiquadCoeffs& hp, const BiquadCoeffs& lp, float s1[12], float s2[12],
                                           const float* in, float* out, int n)
{
    auto bqScalar = [&](int idx, float x) {
        const auto& c = (idx & 2) ? lp : hp;
        float y = c.b0 * x + s1[idx];
        s1[idx] = c.b1 * x + c.ma1 * y + s2[idx];
        s2[idx] = c.b0 * x + c.ma2 * y;
        return y;
    };
    if (n < 16)
    {
        for (int t = 0; t < n; ++t)
        {
            float x = in[t];
            for (int j = 0; j < 12; ++j)
                x = bqScalar(j, x);
            out[t] = x;
        }
        return;
    }
    alignas(16) float pipe[12]{};
    for (int k = 0; k < 11; ++k)
    {
        for (int j = k; j >= 1; --j)
            pipe[j] = bqScalar(j, pipe[j - 1]);
        pipe[0] = bqScalar(0, in[k]);
    }

    using V4 = simd::Vec4;
    using F4 = typename V4::F;
    F4 b0 = V4::set(hp.b0, hp.b0, lp.b0, lp.b0);
    F4 b1 = V4::set(hp.b1, hp.b1, lp.b1, lp.b1);
    F4 ma1 = V4::set(hp.ma1, hp.ma1, lp.ma1, lp.ma1);
    F4 ma2 = V4::set(hp.ma2, hp.ma2, lp.ma2, lp.ma2);

    F4 z1_0 = V4::load(s1), z1_1 = V4::load(s1 + 4), z1_2 = V4::load(s1 + 8);
    F4 z2_0 = V4::load(s2), z2_1 = V4::load(s2 + 4), z2_2 = V4::load(s2 + 8);
    F4 o0 = V4::load(pipe), o1 = V4::load(pipe + 4), o2 = V4::load(pipe + 8);

    for (int t = 11; t < n; ++t)
    {
        F4 x0 = V4::shiftIn(in[t], o0);
        F4 x1 = V4::shiftFrom(o0, o1);
        F4 x2 = V4::shiftFrom(o1, o2);
        F4 y0 = V4::fma(b0, x0, z1_0);
        z1_0 = V4::fma(ma1, y0, V4::fma(b1, x0, z2_0));
        z2_0 = V4::fma(ma2, y0, V4::mul(b0, x0));
        F4 y1 = V4::fma(b0, x1, z1_1);
        z1_1 = V4::fma(ma1, y1, V4::fma(b1, x1, z2_1));
        z2_1 = V4::fma(ma2, y1, V4::mul(b0, x1));
        F4 y2 = V4::fma(b0, x2, z1_2);
        z1_2 = V4::fma(ma1, y2, V4::fma(b1, x2, z2_2));
        z2_2 = V4::fma(ma2, y2, V4::mul(b0, x2));
        o0 = y0;
        o1 = y1;
        o2 = y2;
        out[t - 11] = V4::lane3(o2);
    }

    V4::store(s1, z1_0);
    V4::store(s1 + 4, z1_1);
    V4::store(s1 + 8, z1_2);
    V4::store(s2, z2_0);
    V4::store(s2 + 4, z2_1);
    V4::store(s2 + 8, z2_2);
    V4::store(pipe, o0);
    V4::store(pipe + 4, o1);
    V4::store(pipe + 8, o2);

    for (int k = 1; k <= 11; ++k)
    {
        out[n - 12 + k] = bqScalar(11, pipe[10]);
        for (int j = 10; j >= k; --j)
            pipe[j] = bqScalar(j, pipe[j - 1]);
    }
}

LIGHT_SIMD_ATTR inline void filterDF2TStereo(const BiquadCoeffs& hp, const BiquadCoeffs& lp, float s1[2][12],
                                             float s2[2][12], const float* inL, const float* inR, float* outL,
                                             float* outR, int n)
{
#if LIGHT_SIMD_IS_AVX2
    auto bqScalar = [&](int c, int idx, float x) {
        const auto& co = (idx & 2) ? lp : hp;
        float y = co.b0 * x + s1[c][idx];
        s1[c][idx] = co.b1 * x + co.ma1 * y + s2[c][idx];
        s2[c][idx] = co.b0 * x + co.ma2 * y;
        return y;
    };
    if (n < 16)
    {
        for (int t = 0; t < n; ++t)
        {
            float xL = inL[t], xR = inR[t];
            for (int j = 0; j < 12; ++j)
            {
                xL = bqScalar(0, j, xL);
                xR = bqScalar(1, j, xR);
            }
            outL[t] = xL;
            outR[t] = xR;
        }
        return;
    }
    alignas(16) float pipeL[12]{}, pipeR[12]{};
    for (int k = 0; k < 11; ++k)
    {
        for (int j = k; j >= 1; --j)
        {
            pipeL[j] = bqScalar(0, j, pipeL[j - 1]);
            pipeR[j] = bqScalar(1, j, pipeR[j - 1]);
        }
        pipeL[0] = bqScalar(0, 0, inL[k]);
        pipeR[0] = bqScalar(1, 0, inR[k]);
    }

    __m256 b0 = _mm256_set_ps(lp.b0, lp.b0, hp.b0, hp.b0, lp.b0, lp.b0, hp.b0, hp.b0);
    __m256 b1 = _mm256_set_ps(lp.b1, lp.b1, hp.b1, hp.b1, lp.b1, lp.b1, hp.b1, hp.b1);
    __m256 ma1 = _mm256_set_ps(lp.ma1, lp.ma1, hp.ma1, hp.ma1, lp.ma1, lp.ma1, hp.ma1, hp.ma1);
    __m256 ma2 = _mm256_set_ps(lp.ma2, lp.ma2, hp.ma2, hp.ma2, lp.ma2, lp.ma2, hp.ma2, hp.ma2);
    auto pack = [](const float* lo, const float* hi) LIGHT_SIMD_ATTR {
        return _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(lo)), _mm_loadu_ps(hi), 1);
    };
    auto unpack = [](__m256 v, float* lo, float* hi) LIGHT_SIMD_ATTR {
        _mm_storeu_ps(lo, _mm256_castps256_ps128(v));
        _mm_storeu_ps(hi, _mm256_extractf128_ps(v, 1));
    };
    __m256 z1_0 = pack(s1[0], s1[1]), z1_1 = pack(s1[0] + 4, s1[1] + 4), z1_2 = pack(s1[0] + 8, s1[1] + 8);
    __m256 z2_0 = pack(s2[0], s2[1]), z2_1 = pack(s2[0] + 4, s2[1] + 4), z2_2 = pack(s2[0] + 8, s2[1] + 8);
    __m256 o0 = pack(pipeL, pipeR), o1 = pack(pipeL + 4, pipeR + 4), o2 = pack(pipeL + 8, pipeR + 8);
    for (int t = 11; t < n; ++t)
    {
        __m256 x0 = simd::Vec8::shiftInStereo(inL[t], inR[t], o0);
        __m256 x1 = simd::Vec8::shiftFromStereo(o0, o1);
        __m256 x2 = simd::Vec8::shiftFromStereo(o1, o2);
        __m256 y0 = _mm256_fmadd_ps(b0, x0, z1_0);
        z1_0 = _mm256_fmadd_ps(ma1, y0, _mm256_fmadd_ps(b1, x0, z2_0));
        z2_0 = _mm256_fmadd_ps(ma2, y0, _mm256_mul_ps(b0, x0));
        __m256 y1 = _mm256_fmadd_ps(b0, x1, z1_1);
        z1_1 = _mm256_fmadd_ps(ma1, y1, _mm256_fmadd_ps(b1, x1, z2_1));
        z2_1 = _mm256_fmadd_ps(ma2, y1, _mm256_mul_ps(b0, x1));
        __m256 y2 = _mm256_fmadd_ps(b0, x2, z1_2);
        z1_2 = _mm256_fmadd_ps(ma1, y2, _mm256_fmadd_ps(b1, x2, z2_2));
        z2_2 = _mm256_fmadd_ps(ma2, y2, _mm256_mul_ps(b0, x2));
        o0 = y0;
        o1 = y1;
        o2 = y2;
        __m128 lo = _mm256_castps256_ps128(o2);
        __m128 hi = _mm256_extractf128_ps(o2, 1);
        outL[t - 11] = _mm_cvtss_f32(_mm_shuffle_ps(lo, lo, 3));
        outR[t - 11] = _mm_cvtss_f32(_mm_shuffle_ps(hi, hi, 3));
    }
    unpack(z1_0, s1[0], s1[1]);
    unpack(z1_1, s1[0] + 4, s1[1] + 4);
    unpack(z1_2, s1[0] + 8, s1[1] + 8);
    unpack(z2_0, s2[0], s2[1]);
    unpack(z2_1, s2[0] + 4, s2[1] + 4);
    unpack(z2_2, s2[0] + 8, s2[1] + 8);
    unpack(o0, pipeL, pipeR);
    unpack(o1, pipeL + 4, pipeR + 4);
    unpack(o2, pipeL + 8, pipeR + 8);

    for (int k = 1; k <= 11; ++k)
    {
        outL[n - 12 + k] = bqScalar(0, 11, pipeL[10]);
        outR[n - 12 + k] = bqScalar(1, 11, pipeR[10]);
        for (int j = 10; j >= k; --j)
        {
            pipeL[j] = bqScalar(0, j, pipeL[j - 1]);
            pipeR[j] = bqScalar(1, j, pipeR[j - 1]);
        }
    }
#else
    // Keep live vector registers <= 13 on 128-bit NEON/SSE2 so nothing spills to stack.
    filterDF2TMono(hp, lp, s1[0], s2[0], inL, outL, n);
    filterDF2TMono(hp, lp, s1[1], s2[1], inR, outR, n);
#endif
}

LIGHT_SIMD_ATTR inline void mixSteady(const float* proc, const float* clean, const float* det, float* out, int n,
                                      float wP, float wC, float wD)
{
    if (wP == 1.f && wC == 0.f && wD == 0.f)
    {
        if (out != proc)
            std::memcpy(out, proc, size_t(n) * sizeof(float));
        return;
    }
    int i = 0;
    F vp = Vec::set1(wP), vc = Vec::set1(wC), vd = Vec::set1(wD);
    if (wD == 0.f)
    {
        for (; i + W <= n; i += W)
            Vec::store(out + i, Vec::fma(Vec::load(proc + i), vp, Vec::mul(Vec::load(clean + i), vc)));
        for (; i < n; ++i)
            out[i] = proc[i] * wP + clean[i] * wC;
    }
    else
    {
        for (; i + W <= n; i += W)
        {
            F v = Vec::fma(Vec::load(proc + i), vp, Vec::mul(Vec::load(clean + i), vc));
            Vec::store(out + i, Vec::fma(Vec::load(det + i), vd, v));
        }
        for (; i < n; ++i)
            out[i] = proc[i] * wP + clean[i] * wC + det[i] * wD;
    }
}

template <int Q, int C, class DspT>
LIGHT_SIMD_ATTR inline void renderBlock(DspT& dsp, float** in, float** out, int offset, int n)
{
    constexpr int delay[] = {70, 21, 9, 5};
    constexpr int B = kBlockSize;

    const float* inPtr[2] = {in[0] + offset, C == 2 ? in[1] + offset : nullptr};
    float* outPtr[2] = {out[0] + offset, C == 2 ? out[1] + offset : nullptr};

    alignas(32) float cleanBuf[C][B];
    alignas(32) float sideBuf[C][B];
    alignas(32) float procBuf[C][B];
    alignas(32) float procDelayed[C][B];
    alignas(32) float detDelayed[C][B];

    for (int c = 0; c < C; ++c)
        dsp.dryDelay.process(inPtr[c], cleanBuf[c], c, n, 70);

    if (!dsp.low.left && !dsp.high.left)
    {
        dsp.syncToBiquad();
        if constexpr (C == 1)
            filterDF2TMono(dsp.bqHp, dsp.bqLp, dsp.bqS1[0], dsp.bqS2[0], inPtr[0], sideBuf[0], n);
        else
            filterDF2TStereo(dsp.bqHp, dsp.bqLp, dsp.bqS1, dsp.bqS2, inPtr[0], inPtr[1], sideBuf[0], sideBuf[1], n);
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
            Pair side{inPtr[0][t], C == 2 ? inPtr[1][t] : 0.f};
            for (auto& f : dsp.filters)
            {
                side = f[0].tick(side, dsp.hp, true);
                side = f[1].tick(side, dsp.hp, true);
                side = f[2].tick(side, dsp.lp, false);
                side = f[3].tick(side, dsp.lp, false);
            }
            sideBuf[0][t] = side[0];
            if constexpr (C == 2)
                sideBuf[1][t] = side[1];
        }
    }

    auto runComp = [&](const float* const aud[2], const float* const sid[2], float* const dst[2], int m) LIGHT_SIMD_ATTR {
        if (!dsp.comp.ramping())
        {
            if constexpr (C == 1)
                compressChannelSteady(dsp.comp, aud[0], sid[0], dst[0], 0, m);
            else
                compressStereoSteady(dsp.comp, aud, sid, dst, m);
        }
        else
        {
            dsp.comp.processRamping(aud, sid, dst, C, m);
        }
    };

    if constexpr (Q == 0)
    {
        const float* aud[2] = {inPtr[0], C == 2 ? inPtr[1] : nullptr};
        const float* sid[2] = {sideBuf[0], C == 2 ? sideBuf[1] : nullptr};
        float* dst[2] = {procBuf[0], C == 2 ? procBuf[1] : nullptr};
        runComp(aud, sid, dst, n);
    }
    else if constexpr (Q == 1)
    {
        alignas(32) float a1[C][B * 2], s1[C][B * 2];
        for (int c = 0; c < C; ++c)
        {
            upsample<std::size(up0), std::size(down0)>(inPtr[c], dsp.first.audUp[c], up0x2.data(), a1[c], n);
            upsample<std::size(up0), std::size(down0)>(sideBuf[c], dsp.first.sideUp[c], up0x2.data(), s1[c], n);
        }
        const float* aud[2] = {a1[0], C == 2 ? a1[1] : nullptr};
        const float* sid[2] = {s1[0], C == 2 ? s1[1] : nullptr};
        float* dst[2] = {a1[0], C == 2 ? a1[1] : nullptr};
        runComp(aud, sid, dst, n * 2);
        for (int c = 0; c < C; ++c)
            downsample<std::size(up0), std::size(down0)>(a1[c], dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                         procBuf[c], n);
    }
    else if constexpr (Q == 2)
    {
        alignas(32) float a1[C][B * 2], s1[C][B * 2];
        alignas(32) float a2[C][B * 4], s2[C][B * 4];
        for (int c = 0; c < C; ++c)
        {
            upsample<std::size(up0), std::size(down0)>(inPtr[c], dsp.first.audUp[c], up0x2.data(), a1[c], n);
            upsample<std::size(up0), std::size(down0)>(sideBuf[c], dsp.first.sideUp[c], up0x2.data(), s1[c], n);
            upsample<std::size(up1), std::size(down1)>(a1[c], dsp.second.audUp[c], up1x2.data(), a2[c], n * 2);
            upsample<std::size(up1), std::size(down1)>(s1[c], dsp.second.sideUp[c], up1x2.data(), s2[c], n * 2);
        }
        const float* aud[2] = {a2[0], C == 2 ? a2[1] : nullptr};
        const float* sid[2] = {s2[0], C == 2 ? s2[1] : nullptr};
        float* dst[2] = {a2[0], C == 2 ? a2[1] : nullptr};
        runComp(aud, sid, dst, n * 4);
        for (int c = 0; c < C; ++c)
        {
            downsample<std::size(up1), std::size(down1)>(a2[c], dsp.second.evenDn[c], dsp.second.oddDn[c], down1,
                                                         a1[c], n * 2);
            downsample<std::size(up0), std::size(down0)>(a1[c], dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                         procBuf[c], n);
            float prev = dsp.previous[c], ap = dsp.allpass[c];
            for (int t = 0; t < n; ++t)
            {
                float y = procBuf[c][t];
                ap = prev + (y - ap) * -0.2f;
                prev = y;
                procBuf[c][t] = ap;
            }
            dsp.previous[c] = prev;
            dsp.allpass[c] = ap;
        }
    }
    else
    {
        alignas(32) float a1[C][B * 2], s1[C][B * 2];
        alignas(32) float a2[C][B * 4], s2[C][B * 4];
        alignas(32) float a3[C][B * 8], s3[C][B * 8];
        for (int c = 0; c < C; ++c)
        {
            upsample<std::size(up0), std::size(down0)>(inPtr[c], dsp.first.audUp[c], up0x2.data(), a1[c], n);
            upsample<std::size(up0), std::size(down0)>(sideBuf[c], dsp.first.sideUp[c], up0x2.data(), s1[c], n);
            upsample<std::size(up1), std::size(down1)>(a1[c], dsp.second.audUp[c], up1x2.data(), a2[c], n * 2);
            upsample<std::size(up1), std::size(down1)>(s1[c], dsp.second.sideUp[c], up1x2.data(), s2[c], n * 2);
            upsample<std::size(up2), std::size(down2)>(a2[c], dsp.third.audUp[c], up2x2.data(), a3[c], n * 4);
            upsample<std::size(up2), std::size(down2)>(s2[c], dsp.third.sideUp[c], up2x2.data(), s3[c], n * 4);
        }
        const float* aud[2] = {a3[0], C == 2 ? a3[1] : nullptr};
        const float* sid[2] = {s3[0], C == 2 ? s3[1] : nullptr};
        float* dst[2] = {a3[0], C == 2 ? a3[1] : nullptr};
        runComp(aud, sid, dst, n * 8);
        for (int c = 0; c < C; ++c)
        {
            downsample<std::size(up2), std::size(down2)>(a3[c], dsp.third.evenDn[c], dsp.third.oddDn[c], down2, a2[c],
                                                         n * 4);
            downsample<std::size(up1), std::size(down1)>(a2[c], dsp.second.evenDn[c], dsp.second.oddDn[c], down1,
                                                         a1[c], n * 2);
            downsample<std::size(up0), std::size(down0)>(a1[c], dsp.first.evenDn[c], dsp.first.oddDn[c], down0,
                                                         procBuf[c], n);
            constexpr float alpha = 1.f / 7.f;
            float prev = dsp.previous[c], ap = dsp.allpass[c];
            for (int t = 0; t < n; ++t)
            {
                float y = procBuf[c][t];
                ap = prev + (y - ap) * alpha;
                prev = y;
                procBuf[c][t] = ap;
            }
            dsp.previous[c] = prev;
            dsp.allpass[c] = ap;
        }
    }

    for (int c = 0; c < C; ++c)
    {
        dsp.processed.process(procBuf[c], procDelayed[c], c, n, delay[Q]);
        dsp.detector.process(sideBuf[c], detDelayed[c], c, n, 70);
    }

    if (!dsp.outputRamping())
    {
        const float gn = dsp.gain.value * dsp.normal.value;
        const float m1 = (gn - dsp.diff.value) * dsp.effect.value * dsp.on.value;
        const float wP = m1 * dsp.wet.value;
        const float wC = (m1 * dsp.dry.value + dsp.diff.value * dsp.effect.value * dsp.on.value) + dsp.off.value;
        const float wD = dsp.filtered.value * dsp.on.value;
        for (int c = 0; c < C; ++c)
            mixSteady(procDelayed[c], cleanBuf[c], detDelayed[c], outPtr[c], n, wP, wC, wD);
    }
    else
    {
        for (int t = 0; t < n; ++t)
        {
            float w = dsp.wet.next(), d = dsp.dry.next(), g = dsp.gain.next();
            float nm = dsp.normal.next(), df = dsp.diff.next();
            float ef = dsp.effect.next(), fl = dsp.filtered.next();
            float ov = dsp.on.next(), fv = dsp.off.next();
            for (int c = 0; c < C; ++c)
            {
                float cl = cleanBuf[c][t];
                float y = procDelayed[c][t] * w + cl * d;
                y = y * g * nm + (cl - y) * df;
                y = y * ef + detDelayed[c][t] * fl;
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
