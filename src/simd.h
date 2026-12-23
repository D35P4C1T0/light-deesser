#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace light
{

struct ScopedFlushSubnormals
{
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int saved;
    ScopedFlushSubnormals() : saved(_mm_getcsr()) { _mm_setcsr(saved | 0x8040u); }
    ~ScopedFlushSubnormals() { _mm_setcsr(saved); }
#elif defined(__aarch64__)
    uint64_t saved;
    ScopedFlushSubnormals()
    {
        asm volatile("mrs %0, fpcr" : "=r"(saved));
        uint64_t next = saved | (1ull << 24);
        asm volatile("msr fpcr, %0" : : "r"(next));
    }
    ~ScopedFlushSubnormals() { asm volatile("msr fpcr, %0" : : "r"(saved)); }
#else
    ScopedFlushSubnormals() = default;
#endif
    ScopedFlushSubnormals(const ScopedFlushSubnormals&) = delete;
    ScopedFlushSubnormals& operator=(const ScopedFlushSubnormals&) = delete;
};

namespace simd
{

inline bool hasAvx2Fma()
{
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    static const bool ok = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    return ok;
#else
    return false;
#endif
}

// 4-wide float SIMD: NEON on ARM64, SSE2 on x86-64, portable scalar fallback otherwise.
struct Vec4
{
    static constexpr int width = 4;

#if defined(__aarch64__)
    using F = float32x4_t;
    using M = uint32x4_t;

    static inline F zero() { return vdupq_n_f32(0.f); }
    static inline F set1(float x) { return vdupq_n_f32(x); }
    static inline F set(float a, float b, float c, float d)
    {
        alignas(16) const float v[4] = {a, b, c, d};
        return vld1q_f32(v);
    }
    static inline F load(const float* p) { return vld1q_f32(p); }
    static inline void store(float* p, F v) { vst1q_f32(p, v); }
    static inline F add(F a, F b) { return vaddq_f32(a, b); }
    static inline F sub(F a, F b) { return vsubq_f32(a, b); }
    static inline F mul(F a, F b) { return vmulq_f32(a, b); }
    static inline F fma(F a, F b, F c) { return vfmaq_f32(c, a, b); }
    static inline F abs(F a) { return vabsq_f32(a); }
    static inline F max(F a, F b) { return vmaxq_f32(a, b); }
    static inline M gt(F a, F b) { return vcgtq_f32(a, b); }
    static inline M ge(F a, F b) { return vcgeq_f32(a, b); }
    static inline M lt(F a, F b) { return vcltq_f32(a, b); }
    static inline F select(M m, F a, F b) { return vbslq_f32(m, a, b); }
    static inline F maskAnd(F a, M m) { return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a), m)); }
    static inline F round(F a) { return vrndnq_f32(a); }
    static inline float hmax(F a) { return vmaxvq_f32(a); }
    static inline F shiftIn(float x, F prev) { return vextq_f32(vdupq_n_f32(x), prev, 3); }
    static inline F shiftFrom(F src, F prev) { return vextq_f32(src, prev, 3); }
    static inline float lane2(F a) { return vgetq_lane_f32(a, 2); }
    static inline float lane3(F a) { return vgetq_lane_f32(a, 3); }

    static inline void interleaveStore(float* dst, F even, F odd)
    {
        float32x4x2_t pair{{even, odd}};
        vst2q_f32(dst, pair);
    }
    static inline void deinterleaveLoad(const float* src, F& even, F& odd)
    {
        float32x4x2_t pair = vld2q_f32(src);
        even = pair.val[0];
        odd = pair.val[1];
    }

    // 20 * log10(x) for positive normal x, max error < 6e-7 dB.
    static inline F fastDb(F x)
    {
        uint32x4_t bits = vaddq_u32(vreinterpretq_u32_f32(x), vdupq_n_u32(0x3f800000u - 0x3f3504f3u));
        F e = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(bits, 23)), vdupq_n_s32(127)));
        F u = vsubq_f32(vreinterpretq_f32_u32(vaddq_u32(vandq_u32(bits, vdupq_n_u32(0x007fffffu)),
                                                        vdupq_n_u32(0x3f3504f3u))),
                        vdupq_n_f32(1.f));
        F u2 = mul(u, u), u4 = mul(u2, u2);
        F p01 = fma(u, set1(-4.342977396e+00f), set1(8.685889361e+00f));
        F p23 = fma(u, set1(-2.168771702e+00f), set1(2.895407090e+00f));
        F p45 = fma(u, set1(-1.500765910e+00f), set1(1.729651420e+00f));
        F p67 = fma(u, set1(-8.594992441e-01f), set1(1.400708096e+00f));
        F poly = fma(u4, fma(u2, p67, p45), fma(u2, p23, p01));
        return fma(u, poly, mul(e, set1(6.020599913279624f)));
    }

    // 10^(-r * 0.05) for r >= 0, returning 0 for r >= 100; max error ~1e-7 (-140 dB).
    static inline F gainFromDb(F r)
    {
        F xHi = mul(r, set1(-0.16607666015625f));
        F nF = round(xHi);
        F f = fma(r, set1(-1.974458811811739e-5f), sub(xHi, nF));
        F f2 = mul(f, f), f4 = mul(f2, f2);
        F p01 = fma(f, set1(6.931471880e-01f), set1(1.0f));
        F p23 = fma(f, set1(5.550357114e-02f), set1(2.402265076e-01f));
        F p45 = fma(f, set1(1.339086336e-03f), set1(9.618082557e-03f));
        F p = fma(f4, fma(f2, set1(1.545316294e-04f), p45), fma(f2, p23, p01));
        int32x4_t ni = vaddq_s32(vcvtq_s32_f32(nF), vdupq_n_s32(127));
        F g = mul(p, vreinterpretq_f32_s32(vshlq_n_s32(ni, 23)));
        return maskAnd(g, lt(r, set1(100.f)));
    }

#elif defined(__x86_64__) || defined(_M_X64)
    using F = __m128;
    using M = __m128;

    static inline F zero() { return _mm_setzero_ps(); }
    static inline F set1(float x) { return _mm_set1_ps(x); }
    static inline F set(float a, float b, float c, float d) { return _mm_set_ps(d, c, b, a); }
    static inline F load(const float* p) { return _mm_loadu_ps(p); }
    static inline void store(float* p, F v) { _mm_storeu_ps(p, v); }
    static inline F add(F a, F b) { return _mm_add_ps(a, b); }
    static inline F sub(F a, F b) { return _mm_sub_ps(a, b); }
    static inline F mul(F a, F b) { return _mm_mul_ps(a, b); }
    static inline F fma(F a, F b, F c)
    {
#if defined(__FMA__)
        return _mm_fmadd_ps(a, b, c);
#else
        return _mm_add_ps(_mm_mul_ps(a, b), c);
#endif
    }
    static inline F abs(F a) { return _mm_andnot_ps(_mm_set1_ps(-0.f), a); }
    static inline F max(F a, F b) { return _mm_max_ps(a, b); }
    static inline M gt(F a, F b) { return _mm_cmpgt_ps(a, b); }
    static inline M ge(F a, F b) { return _mm_cmpge_ps(a, b); }
    static inline M lt(F a, F b) { return _mm_cmplt_ps(a, b); }
    static inline F select(M m, F a, F b) { return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b)); }
    static inline F maskAnd(F a, M m) { return _mm_and_ps(a, m); }
    static inline F round(F a) { return _mm_cvtepi32_ps(_mm_cvtps_epi32(a)); }
    static inline float hmax(F a)
    {
        F t = _mm_max_ps(a, _mm_movehl_ps(a, a));
        t = _mm_max_ss(t, _mm_shuffle_ps(t, t, 1));
        return _mm_cvtss_f32(t);
    }
    static inline F shiftIn(float x, F prev)
    {
        F s = _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(prev), 4));
        return _mm_move_ss(s, _mm_set_ss(x));
    }
    static inline F shiftFrom(F src, F prev)
    {
        F s = _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(prev), 4));
        F hi = _mm_castsi128_ps(_mm_srli_si128(_mm_castps_si128(src), 12));
        return _mm_or_ps(s, hi);
    }
    static inline float lane2(F a) { return _mm_cvtss_f32(_mm_movehl_ps(a, a)); }
    static inline float lane3(F a) { return _mm_cvtss_f32(_mm_shuffle_ps(a, a, 3)); }

    static inline void interleaveStore(float* dst, F even, F odd)
    {
        _mm_storeu_ps(dst, _mm_unpacklo_ps(even, odd));
        _mm_storeu_ps(dst + 4, _mm_unpackhi_ps(even, odd));
    }
    static inline void deinterleaveLoad(const float* src, F& even, F& odd)
    {
        F a = _mm_loadu_ps(src);
        F b = _mm_loadu_ps(src + 4);
        even = _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0));
        odd = _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1));
    }

    static inline F fastDb(F x)
    {
        __m128i bits = _mm_add_epi32(_mm_castps_si128(x), _mm_set1_epi32(int(0x3f800000u - 0x3f3504f3u)));
        F e = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(bits, 23), _mm_set1_epi32(127)));
        __m128i mant = _mm_add_epi32(_mm_and_si128(bits, _mm_set1_epi32(0x007fffff)), _mm_set1_epi32(0x3f3504f3));
        F u = sub(_mm_castsi128_ps(mant), set1(1.f));
        F u2 = mul(u, u), u4 = mul(u2, u2);
        F p01 = fma(u, set1(-4.342977396e+00f), set1(8.685889361e+00f));
        F p23 = fma(u, set1(-2.168771702e+00f), set1(2.895407090e+00f));
        F p45 = fma(u, set1(-1.500765910e+00f), set1(1.729651420e+00f));
        F p67 = fma(u, set1(-8.594992441e-01f), set1(1.400708096e+00f));
        F poly = fma(u4, fma(u2, p67, p45), fma(u2, p23, p01));
        return fma(u, poly, mul(e, set1(6.020599913279624f)));
    }

    static inline F gainFromDb(F r)
    {
        F xHi = mul(r, set1(-0.16607666015625f));
        __m128i ni0 = _mm_cvtps_epi32(xHi);
        F nF = _mm_cvtepi32_ps(ni0);
        F f = fma(r, set1(-1.974458811811739e-5f), sub(xHi, nF));
        F f2 = mul(f, f), f4 = mul(f2, f2);
        F p01 = fma(f, set1(6.931471880e-01f), set1(1.0f));
        F p23 = fma(f, set1(5.550357114e-02f), set1(2.402265076e-01f));
        F p45 = fma(f, set1(1.339086336e-03f), set1(9.618082557e-03f));
        F p = fma(f4, fma(f2, set1(1.545316294e-04f), p45), fma(f2, p23, p01));
        __m128i ni = _mm_add_epi32(ni0, _mm_set1_epi32(127));
        F g = mul(p, _mm_castsi128_ps(_mm_slli_epi32(ni, 23)));
        return maskAnd(g, lt(r, set1(100.f)));
    }

#else
    struct F { float v[4]; };
    struct M { bool v[4]; };

    static inline F zero() { return {{0, 0, 0, 0}}; }
    static inline F set1(float x) { return {{x, x, x, x}}; }
    static inline F set(float a, float b, float c, float d) { return {{a, b, c, d}}; }
    static inline F load(const float* p) { return {{p[0], p[1], p[2], p[3]}}; }
    static inline void store(float* p, F a) { for (int i = 0; i < 4; ++i) p[i] = a.v[i]; }
    static inline F add(F a, F b) { return {{a.v[0]+b.v[0], a.v[1]+b.v[1], a.v[2]+b.v[2], a.v[3]+b.v[3]}}; }
    static inline F sub(F a, F b) { return {{a.v[0]-b.v[0], a.v[1]-b.v[1], a.v[2]-b.v[2], a.v[3]-b.v[3]}}; }
    static inline F mul(F a, F b) { return {{a.v[0]*b.v[0], a.v[1]*b.v[1], a.v[2]*b.v[2], a.v[3]*b.v[3]}}; }
    static inline F fma(F a, F b, F c) { return add(mul(a, b), c); }
    static inline F abs(F a) { return {{std::abs(a.v[0]), std::abs(a.v[1]), std::abs(a.v[2]), std::abs(a.v[3])}}; }
    static inline F max(F a, F b) { return {{std::max(a.v[0],b.v[0]), std::max(a.v[1],b.v[1]), std::max(a.v[2],b.v[2]), std::max(a.v[3],b.v[3])}}; }
    static inline M gt(F a, F b) { return {{a.v[0]>b.v[0], a.v[1]>b.v[1], a.v[2]>b.v[2], a.v[3]>b.v[3]}}; }
    static inline M ge(F a, F b) { return {{a.v[0]>=b.v[0], a.v[1]>=b.v[1], a.v[2]>=b.v[2], a.v[3]>=b.v[3]}}; }
    static inline M lt(F a, F b) { return {{a.v[0]<b.v[0], a.v[1]<b.v[1], a.v[2]<b.v[2], a.v[3]<b.v[3]}}; }
    static inline F select(M m, F a, F b) { return {{m.v[0]?a.v[0]:b.v[0], m.v[1]?a.v[1]:b.v[1], m.v[2]?a.v[2]:b.v[2], m.v[3]?a.v[3]:b.v[3]}}; }
    static inline F maskAnd(F a, M m) { return select(m, a, zero()); }
    static inline F round(F a) { return {{std::nearbyint(a.v[0]), std::nearbyint(a.v[1]), std::nearbyint(a.v[2]), std::nearbyint(a.v[3])}}; }
    static inline float hmax(F a) { return std::max(std::max(a.v[0], a.v[1]), std::max(a.v[2], a.v[3])); }
    static inline F shiftIn(float x, F prev) { return {{x, prev.v[0], prev.v[1], prev.v[2]}}; }
    static inline F shiftFrom(F src, F prev) { return {{src.v[3], prev.v[0], prev.v[1], prev.v[2]}}; }
    static inline float lane2(F a) { return a.v[2]; }
    static inline float lane3(F a) { return a.v[3]; }
    static inline void interleaveStore(float* dst, F even, F odd)
    {
        for (int i = 0; i < 4; ++i) { dst[2*i] = even.v[i]; dst[2*i+1] = odd.v[i]; }
    }
    static inline void deinterleaveLoad(const float* src, F& even, F& odd)
    {
        for (int i = 0; i < 4; ++i) { even.v[i] = src[2*i]; odd.v[i] = src[2*i+1]; }
    }
    static inline F fastDb(F x)
    {
        F out;
        for (int i = 0; i < 4; ++i) out.v[i] = 20.f * std::log10(x.v[i]);
        return out;
    }
    static inline F gainFromDb(F r)
    {
        F out;
        for (int i = 0; i < 4; ++i) out.v[i] = r.v[i] < 100.f ? std::pow(10.f, -r.v[i] * 0.05f) : 0.f;
        return out;
    }
#endif
};

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define LIGHT_AVX2_TARGET __attribute__((target("avx2,fma")))

// 8-wide float SIMD for x86-64 AVX2 + FMA, runtime-dispatched.
struct Vec8
{
    static constexpr int width = 8;
    using F = __m256;
    using M = __m256;

    LIGHT_AVX2_TARGET static inline F zero() { return _mm256_setzero_ps(); }
    LIGHT_AVX2_TARGET static inline F set1(float x) { return _mm256_set1_ps(x); }
    LIGHT_AVX2_TARGET static inline F load(const float* p) { return _mm256_loadu_ps(p); }
    LIGHT_AVX2_TARGET static inline void store(float* p, F v) { _mm256_storeu_ps(p, v); }
    LIGHT_AVX2_TARGET static inline F add(F a, F b) { return _mm256_add_ps(a, b); }
    LIGHT_AVX2_TARGET static inline F sub(F a, F b) { return _mm256_sub_ps(a, b); }
    LIGHT_AVX2_TARGET static inline F mul(F a, F b) { return _mm256_mul_ps(a, b); }
    LIGHT_AVX2_TARGET static inline F fma(F a, F b, F c) { return _mm256_fmadd_ps(a, b, c); }
    LIGHT_AVX2_TARGET static inline F abs(F a) { return _mm256_andnot_ps(_mm256_set1_ps(-0.f), a); }
    LIGHT_AVX2_TARGET static inline F max(F a, F b) { return _mm256_max_ps(a, b); }
    LIGHT_AVX2_TARGET static inline M gt(F a, F b) { return _mm256_cmp_ps(a, b, _CMP_GT_OQ); }
    LIGHT_AVX2_TARGET static inline M ge(F a, F b) { return _mm256_cmp_ps(a, b, _CMP_GE_OQ); }
    LIGHT_AVX2_TARGET static inline M lt(F a, F b) { return _mm256_cmp_ps(a, b, _CMP_LT_OQ); }
    LIGHT_AVX2_TARGET static inline F select(M m, F a, F b) { return _mm256_blendv_ps(b, a, m); }
    LIGHT_AVX2_TARGET static inline F maskAnd(F a, M m) { return _mm256_and_ps(a, m); }
    LIGHT_AVX2_TARGET static inline float hmax(F a)
    {
        __m128 hi = _mm256_extractf128_ps(a, 1);
        __m128 lo = _mm256_castps256_ps128(a);
        __m128 m = _mm_max_ps(lo, hi);
        m = _mm_max_ps(m, _mm_movehl_ps(m, m));
        m = _mm_max_ss(m, _mm_shuffle_ps(m, m, 1));
        return _mm_cvtss_f32(m);
    }

    LIGHT_AVX2_TARGET static inline void interleaveStore(float* dst, F even, F odd)
    {
        F lo = _mm256_unpacklo_ps(even, odd);
        F hi = _mm256_unpackhi_ps(even, odd);
        _mm256_storeu_ps(dst, _mm256_permute2f128_ps(lo, hi, 0x20));
        _mm256_storeu_ps(dst + 8, _mm256_permute2f128_ps(lo, hi, 0x31));
    }
    LIGHT_AVX2_TARGET static inline void deinterleaveLoad(const float* src, F& even, F& odd)
    {
        F a = _mm256_loadu_ps(src);
        F b = _mm256_loadu_ps(src + 8);
        F t0 = _mm256_permute2f128_ps(a, b, 0x20);
        F t1 = _mm256_permute2f128_ps(a, b, 0x31);
        even = _mm256_shuffle_ps(t0, t1, _MM_SHUFFLE(2, 0, 2, 0));
        odd = _mm256_shuffle_ps(t0, t1, _MM_SHUFFLE(3, 1, 3, 1));
    }

    LIGHT_AVX2_TARGET static inline F fastDb(F x)
    {
        __m256i bits = _mm256_add_epi32(_mm256_castps_si256(x), _mm256_set1_epi32(int(0x3f800000u - 0x3f3504f3u)));
        F e = _mm256_cvtepi32_ps(_mm256_sub_epi32(_mm256_srli_epi32(bits, 23), _mm256_set1_epi32(127)));
        __m256i mant =
            _mm256_add_epi32(_mm256_and_si256(bits, _mm256_set1_epi32(0x007fffff)), _mm256_set1_epi32(0x3f3504f3));
        F u = sub(_mm256_castsi256_ps(mant), set1(1.f));
        F u2 = mul(u, u), u4 = mul(u2, u2);
        F p01 = fma(u, set1(-4.342977396e+00f), set1(8.685889361e+00f));
        F p23 = fma(u, set1(-2.168771702e+00f), set1(2.895407090e+00f));
        F p45 = fma(u, set1(-1.500765910e+00f), set1(1.729651420e+00f));
        F p67 = fma(u, set1(-8.594992441e-01f), set1(1.400708096e+00f));
        F poly = fma(u4, fma(u2, p67, p45), fma(u2, p23, p01));
        return fma(u, poly, mul(e, set1(6.020599913279624f)));
    }

    LIGHT_AVX2_TARGET static inline F gainFromDb(F r)
    {
        F xHi = mul(r, set1(-0.16607666015625f));
        __m256i ni0 = _mm256_cvtps_epi32(xHi);
        F nF = _mm256_cvtepi32_ps(ni0);
        F f = fma(r, set1(-1.974458811811739e-5f), sub(xHi, nF));
        F f2 = mul(f, f), f4 = mul(f2, f2);
        F p01 = fma(f, set1(6.931471880e-01f), set1(1.0f));
        F p23 = fma(f, set1(5.550357114e-02f), set1(2.402265076e-01f));
        F p45 = fma(f, set1(1.339086336e-03f), set1(9.618082557e-03f));
        F p = fma(f4, fma(f2, set1(1.545316294e-04f), p45), fma(f2, p23, p01));
        __m256i ni = _mm256_add_epi32(ni0, _mm256_set1_epi32(127));
        F g = mul(p, _mm256_castsi256_ps(_mm256_slli_epi32(ni, 23)));
        return maskAnd(g, lt(r, set1(100.f)));
    }

    // Two independent 128-bit lanes (L in low 128, R in high 128) for stereo wavefront DF2T & envelope.
    LIGHT_AVX2_TARGET static inline F shiftInStereo(float xL, float xR, F prev)
    {
        F s = _mm256_castsi256_ps(_mm256_slli_si256(_mm256_castps_si256(prev), 4));
        F x = _mm256_set_ps(0.f, 0.f, 0.f, xR, 0.f, 0.f, 0.f, xL);
        return _mm256_blend_ps(s, x, 0x11);
    }
    LIGHT_AVX2_TARGET static inline F shiftFromStereo(F src, F prev)
    {
        F s = _mm256_castsi256_ps(_mm256_slli_si256(_mm256_castps_si256(prev), 4));
        F hi = _mm256_castsi256_ps(_mm256_srli_si256(_mm256_castps_si256(src), 12));
        return _mm256_or_ps(s, hi);
    }
};
#endif

// Scalar versions of fastDb / gainFromDb for short tails (< width) with identical accuracy.
inline float fastDbScalar(float x)
{
    uint32_t bits = std::bit_cast<uint32_t>(x) + (0x3f800000u - 0x3f3504f3u);
    float e = float(int(bits >> 23) - 127);
    float u = std::bit_cast<float>((bits & 0x007fffffu) + 0x3f3504f3u) - 1.f;
    float u2 = u * u, u4 = u2 * u2;
    float p01 = 8.685889361e+00f + u * -4.342977396e+00f;
    float p23 = 2.895407090e+00f + u * -2.168771702e+00f;
    float p45 = 1.729651420e+00f + u * -1.500765910e+00f;
    float p67 = 1.400708096e+00f + u * -8.594992441e-01f;
    float poly = (p01 + u2 * p23) + u4 * (p45 + u2 * p67);
    return e * 6.020599913279624f + u * poly;
}

inline float gainFromDbScalar(float r)
{
    if (r >= 100.f)
        return 0.f;
    float xHi = r * -0.16607666015625f;
    int ni0 = int(std::nearbyint(xHi));
    float f = (xHi - float(ni0)) + r * -1.974458811811739e-5f;
    float f2 = f * f, f4 = f2 * f2;
    float p01 = 1.0f + f * 6.931471880e-01f;
    float p23 = 2.402265076e-01f + f * 5.550357114e-02f;
    float p45 = 9.618082557e-03f + f * 1.339086336e-03f;
    float p = (p01 + f2 * p23) + f4 * (p45 + f2 * 1.545316294e-04f);
    return p * std::bit_cast<float>(uint32_t(ni0 + 127) << 23);
}

} // namespace simd
} // namespace light
