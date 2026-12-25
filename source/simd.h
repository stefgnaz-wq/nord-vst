#pragma once
// The x86 intrinsics the ports are written in (SSE to AVX2 and FMA), on every target the plugin
// builds for. On x86-64 they are the compiler's own. On arm64 (Apple silicon) SIMDe gives the same
// names their x86 meaning, its NEON forms where one exists, its scalar ones where not. Four families
// are not x86's word for word on a Mac, and are redefined below: the fused multiply-adds (SIMDe
// multiplies then adds, two roundings), the conversions of a value out of int range, min / max, and a
// double's rounding to nearest.
// sse2neon would not do: it stops at SSE4.2, and the voices are AVX2 (synth/lanes.h).

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#elif defined(__aarch64__)
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/x86/avx2.h>
#include <simde/x86/fma.h>

#include <arm_neon.h>

#include <cstdint>

// SIMDe 0.8.2 aliases the other _MM_FROUND_* names but not this one (synth/lanes.h truncv).
#ifndef _MM_FROUND_NO_EXC
#define _MM_FROUND_NO_EXC SIMDE_MM_FROUND_NO_EXC
#endif

// MXCSR on FPCR. The plugin and the tests use two bits of the x86 control word, FTZ and DAZ, and
// always together (0x8040: juce::ScopedNoDenormals, the tests, the GroupPool workers copying the
// caller's). AArch64 has one bit for both, FPCR.FZ, which JUCE's ScopedNoDenormals sets on arm64:
// either x86 bit set sets it, and the word read back holds both or neither. Rounding is never
// changed here, so it is not mapped.
namespace nordvst::simd_detail {
inline constexpr std::uint64_t kFz = std::uint64_t(1) << 24;   // FPCR.FZ
inline constexpr unsigned kFlush = 0x8040u;                    // MXCSR FTZ | DAZ
inline std::uint64_t fpcr() {
    std::uint64_t r;
    __asm__ volatile("mrs %0, fpcr" : "=r"(r));
    return r;
}
inline void setFpcr(std::uint64_t r) { __asm__ volatile("msr fpcr, %0" : : "r"(r)); }
inline unsigned getcsr() { return (fpcr() & kFz) != 0 ? kFlush : 0u; }
inline void setcsr(unsigned csr) {
    const std::uint64_t r = fpcr();
    setFpcr((csr & kFlush) != 0 ? r | kFz : r & ~kFz);
}

inline simde__m128d fmsub_sd(simde__m128d a, simde__m128d b, simde__m128d c) {
    alignas(16) double x[2], y[2], z[2];
    simde_mm_store_pd(x, a);
    simde_mm_store_pd(y, b);
    simde_mm_store_pd(z, c);
    x[0] = __builtin_fma(x[0], y[0], -z[0]);
    return simde_mm_load_pd(x);
}
inline simde__m256d fmadd_pd(simde__m256d a, simde__m256d b, simde__m256d c) {
    alignas(32) double x[4], y[4], z[4];
    simde_mm256_store_pd(x, a);
    simde_mm256_store_pd(y, b);
    simde_mm256_store_pd(z, c);
    for (int i = 0; i < 4; ++i) x[i] = __builtin_fma(x[i], y[i], z[i]);
    return simde_mm256_load_pd(x);
}

// x86's float -> int32 conversions: a value whose rounding is outside int32, and NaN, convert to
// the "integer indefinite" word 0x80000000 (drive.h's FIX relies on it past the bottom). SIMDe
// converts with a C cast there, undefined, and arm64 code gives a saturated or wrapped word.
inline simde__m256i cvtps_epi32(simde__m256 a, bool truncate) {
    alignas(32) float x[8];
    alignas(32) std::int32_t r[8];
    simde_mm256_store_ps(x, a);
    for (int h = 0; h < 2; ++h) {
        const float32x4_t v = vld1q_f32(x + 4 * h);
        const float32x4_t t = truncate ? vrndq_f32(v) : vrndiq_f32(v);   // toward zero, or the FPCR's mode
        const uint32x4_t in = vandq_u32(vcgeq_f32(t, vdupq_n_f32(-0x1p31f)), vcltq_f32(t, vdupq_n_f32(0x1p31f)));
        vst1q_s32(r + 4 * h, vbslq_s32(in, vcvtq_s32_f32(t), vdupq_n_s32(INT32_MIN)));
    }
    return simde_mm256_load_si256(reinterpret_cast<const simde__m256i*>(r));
}
inline simde__m128i cvtpd_epi32(simde__m256d a) {
    alignas(32) double x[4];
    alignas(16) std::int32_t r[4];
    simde_mm256_store_pd(x, a);
    for (int h = 0; h < 2; ++h) {
        const float64x2_t t = vrndiq_f64(vld1q_f64(x + 2 * h));
        const uint64x2_t in = vandq_u64(vcgeq_f64(t, vdupq_n_f64(-0x1p31)), vcltq_f64(t, vdupq_n_f64(0x1p31)));
        const int64x2_t w = vbslq_s64(in, vcvtq_s64_f64(t), vdupq_n_s64(INT32_MIN));
        vst1_s32(r + 2 * h, vmovn_s64(w));
    }
    return simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(r));
}
// x86's min and max: a < b ? a : b and a > b ? a : b, so the second operand on a NaN and between
// two zeros. NEON's own give the NaN and order the zeros; the Wave 2 oscillator's lanes feed both. A
// denormal operand comes back as it is, where x86 under DAZ gives 0: the next operation flushes it.
inline simde__m128 min_ps(simde__m128 a, simde__m128 b) {
    const float32x4_t x = simde__m128_to_neon_f32(a), y = simde__m128_to_neon_f32(b);
    return simde__m128_from_neon_f32(vbslq_f32(vcltq_f32(x, y), x, y));
}
inline simde__m128 max_ps(simde__m128 a, simde__m128 b) {
    const float32x4_t x = simde__m128_to_neon_f32(a), y = simde__m128_to_neon_f32(b);
    return simde__m128_from_neon_f32(vbslq_f32(vcgtq_f32(x, y), x, y));
}
inline simde__m128d min_pd(simde__m128d a, simde__m128d b) {
    const float64x2_t x = simde__m128d_to_neon_f64(a), y = simde__m128d_to_neon_f64(b);
    return simde__m128d_from_neon_f64(vbslq_f64(vcltq_f64(x, y), x, y));
}
inline simde__m128d max_pd(simde__m128d a, simde__m128d b) {
    const float64x2_t x = simde__m128d_to_neon_f64(a), y = simde__m128d_to_neon_f64(b);
    return simde__m128d_from_neon_f64(vbslq_f64(vcgtq_f64(x, y), x, y));
}
inline simde__m256 min256_ps(simde__m256 a, simde__m256 b) {
    return simde_mm256_set_m128(min_ps(simde_mm256_extractf128_ps(a, 1), simde_mm256_extractf128_ps(b, 1)),
                                min_ps(simde_mm256_castps256_ps128(a), simde_mm256_castps256_ps128(b)));
}
inline simde__m256d min256_pd(simde__m256d a, simde__m256d b) {
    return simde_mm256_set_m128d(min_pd(simde_mm256_extractf128_pd(a, 1), simde_mm256_extractf128_pd(b, 1)),
                                 min_pd(simde_mm256_castpd256_pd128(a), simde_mm256_castpd256_pd128(b)));
}
inline simde__m256 max256_ps(simde__m256 a, simde__m256 b) {
    return simde_mm256_set_m128(max_ps(simde_mm256_extractf128_ps(a, 1), simde_mm256_extractf128_ps(b, 1)),
                                max_ps(simde_mm256_castps256_ps128(a), simde_mm256_castps256_ps128(b)));
}
inline simde__m256d max256_pd(simde__m256d a, simde__m256d b) {
    return simde_mm256_set_m128d(max_pd(simde_mm256_extractf128_pd(a, 1), simde_mm256_extractf128_pd(b, 1)),
                                 max_pd(simde_mm256_castpd256_pd128(a), simde_mm256_castpd256_pd128(b)));
}

// Rounding to nearest: SIMDe 0.8.2 rounds a double's halves away from zero, x86 to even.
template <int kMode>
inline simde__m256d round256_pd(simde__m256d a) {
    if constexpr ((kMode & 7) == SIMDE_MM_FROUND_TO_NEAREST_INT) {
        const auto half = [](simde__m128d v) { return simde__m128d_from_neon_f64(vrndnq_f64(simde__m128d_to_neon_f64(v))); };
        return simde_mm256_set_m128d(half(simde_mm256_extractf128_pd(a, 1)), half(simde_mm256_castpd256_pd128(a)));
    } else {
        return simde_mm256_round_pd(a, kMode);
    }
}

}  // namespace nordvst::simd_detail

#undef _mm_getcsr
#undef _mm_setcsr
#define _mm_getcsr() nordvst::simd_detail::getcsr()
#define _mm_setcsr(csr) nordvst::simd_detail::setcsr(csr)

#undef _mm_min_ps
#define _mm_min_ps(a, b) ::nordvst::simd_detail::min_ps(a, b)
#undef _mm_min_pd
#define _mm_min_pd(a, b) ::nordvst::simd_detail::min_pd(a, b)
#undef _mm_max_ps
#define _mm_max_ps(a, b) ::nordvst::simd_detail::max_ps(a, b)
#undef _mm_max_pd
#define _mm_max_pd(a, b) ::nordvst::simd_detail::max_pd(a, b)
#undef _mm256_min_ps
#define _mm256_min_ps(a, b) ::nordvst::simd_detail::min256_ps(a, b)
#undef _mm256_min_pd
#define _mm256_min_pd(a, b) ::nordvst::simd_detail::min256_pd(a, b)
#undef _mm256_max_ps
#define _mm256_max_ps(a, b) ::nordvst::simd_detail::max256_ps(a, b)
#undef _mm256_max_pd
#define _mm256_max_pd(a, b) ::nordvst::simd_detail::max256_pd(a, b)

#undef _mm256_round_pd
#define _mm256_round_pd(a, mode) ::nordvst::simd_detail::round256_pd<(mode)>(a)

#undef _mm256_cvtps_epi32
#undef _mm256_cvttps_epi32
#undef _mm256_cvtpd_epi32
#define _mm256_cvtps_epi32(a) ::nordvst::simd_detail::cvtps_epi32(a, false)
#define _mm256_cvttps_epi32(a) ::nordvst::simd_detail::cvtps_epi32(a, true)
#define _mm256_cvtpd_epi32(a) ::nordvst::simd_detail::cvtpd_epi32(a)

#undef _mm_fmsub_sd
#undef _mm256_fmadd_pd
#define _mm_fmsub_sd(a, b, c) ::nordvst::simd_detail::fmsub_sd(a, b, c)
#define _mm256_fmadd_pd(a, b, c) ::nordvst::simd_detail::fmadd_pd(a, b, c)
#else
#error "nord-vst builds for x86-64 and arm64 only"
#endif
