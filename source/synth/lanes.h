#pragma once
// Eight voices in one AVX register (analog-port ticket 04, performance).
//
// The section runs its voices eight at a time: each lane of an FV is one
// voice, and every operation here is the IEEE single-precision operation the
// scalar code performs, lane by lane (add, subtract, multiply, divide, compare,
// select, sign and magnitude bits). So a stage written once as a template on
// its sample type gives, for FV, the words its float instantiation gives for
// each voice: the float instantiation is the one held to nd-matrix-1's goldens,
// and synth_filters_test / analog_section_test hold the FV one to it.
//
// The scalar overloads here are the std functions the ported code already
// called, so the float instantiation is unchanged. The FV ones match them on
// finite operands, which is what the stages feed them (the stages zero a
// non-finite sample on entry); where they would differ it is said.
//
// AVX2: the build sets /arch:AVX2 for every target (CMakeLists.txt).

#include "fx/sharc.h"

#include "simd.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#if !defined(__AVX2__) && !defined(__aarch64__)
#error "source/synth/lanes.h needs an AVX2 build (/arch:AVX2), or arm64 through SIMDe"
#endif

namespace nordvst::synth {

struct MV {
    __m256 m;
};

struct FV {
    static constexpr int kWidth = 8;

    __m256 v;
    FV() : v(_mm256_setzero_ps()) {}
    FV(float x) : v(_mm256_set1_ps(x)) {}  // implicit: a constant in a template reads as every lane
    explicit FV(__m256 x) : v(x) {}

    static FV load(const float* p) { return FV(_mm256_loadu_ps(p)); }

    // Lane k is value(k): a register from per-voice values.
    template <class F>
    static FV from(F value) {
        alignas(32) float l[kWidth];
        for (int k = 0; k < kWidth; ++k) l[k] = value(k);
        return FV(_mm256_load_ps(l));
    }
    void store(float* p) const { _mm256_storeu_ps(p, v); }

    float lane(int k) const {
        alignas(32) float l[kWidth];
        _mm256_store_ps(l, v);
        return l[k];
    }
    void setLane(int k, float x) {
        alignas(32) float l[kWidth];
        _mm256_store_ps(l, v);
        l[k] = x;
        v = _mm256_load_ps(l);
    }
};

inline FV operator+(FV a, FV b) { return FV(_mm256_add_ps(a.v, b.v)); }
inline FV operator-(FV a, FV b) { return FV(_mm256_sub_ps(a.v, b.v)); }
inline FV operator*(FV a, FV b) { return FV(_mm256_mul_ps(a.v, b.v)); }
inline FV operator/(FV a, FV b) { return FV(_mm256_div_ps(a.v, b.v)); }
inline FV operator-(FV a) { return FV(_mm256_xor_ps(a.v, _mm256_set1_ps(-0.0f))); }

// Ordered comparisons, false on NaN as the scalar's are.
inline MV operator<(FV a, FV b) { return {_mm256_cmp_ps(a.v, b.v, _CMP_LT_OQ)}; }
inline MV operator>(FV a, FV b) { return {_mm256_cmp_ps(a.v, b.v, _CMP_GT_OQ)}; }
inline MV operator<=(FV a, FV b) { return {_mm256_cmp_ps(a.v, b.v, _CMP_LE_OQ)}; }
inline MV operator>=(FV a, FV b) { return {_mm256_cmp_ps(a.v, b.v, _CMP_GE_OQ)}; }
inline MV operator&&(MV a, MV b) { return {_mm256_and_ps(a.m, b.m)}; }

// c ? a : b, per lane.
inline float select(bool c, float a, float b) { return c ? a : b; }
inline FV select(MV c, FV a, FV b) { return FV(_mm256_blendv_ps(b.v, a.v, c.m)); }

inline float absv(float a) { return std::fabs(a); }
inline FV absv(FV a) { return FV(_mm256_andnot_ps(_mm256_set1_ps(-0.0f), a.v)); }

// std::fmin / std::fmax. The FV forms return the first operand when the two
// compare equal, so they could differ from MSVC's on +0 against -0.
inline float minv(float a, float b) { return std::fmin(a, b); }
inline float maxv(float a, float b) { return std::fmax(a, b); }
inline FV minv(FV a, FV b) { return select(b < a, b, a); }
inline FV maxv(FV a, FV b) { return select(b > a, b, a); }

inline float copysignv(float mag, float sgn) { return std::copysign(mag, sgn); }
inline FV copysignv(FV mag, FV sgn) {
    const __m256 s = _mm256_set1_ps(-0.0f);
    return FV(_mm256_or_ps(_mm256_andnot_ps(s, mag.v), _mm256_and_ps(s, sgn.v)));
}

// std::isfinite: true unless the exponent field is all ones.
inline bool finite(float a) { return std::isfinite(a); }
inline MV finite(FV a) {
    const __m256i e = _mm256_set1_epi32(0x7F800000);
    const __m256i bits = _mm256_and_si256(_mm256_castps_si256(a.v), e);
    return {_mm256_castsi256_ps(_mm256_xor_si256(_mm256_cmpeq_epi32(bits, e), _mm256_set1_epi32(-1)))};
}

// floor(p) for |p| < 2^31, exactly; a phase is never -0, where this gives +0.
inline float floorPhase(float p) {
    const float t = float(int(p));
    return t > p ? t - 1.0f : t;
}
inline FV floorPhase(FV p) {
    const FV t(_mm256_cvtepi32_ps(_mm256_cvttps_epi32(p.v)));
    return select(t > p, t - 1.0f, t);
}

// std::trunc (Rust's f32::trunc).
inline float truncv(float x) { return std::trunc(x); }
inline FV truncv(FV x) { return FV(_mm256_round_ps(x.v, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC)); }

// fx::sharc::clip, the SHARC's CLIP: x held to +-|bound|.
inline float clipv(float x, float bound) { return fx::sharc::clip(x, bound); }
inline FV clipv(FV x, float bound) {
    const float b = bound < 0.0f ? -bound : bound;
    return select(x < -b, FV(-b), select(x > b, FV(b), x));
}

// Rust's f32::clamp(lo, hi), lo <= hi: below lo reads lo, above hi reads hi.
template <class T>
T clampv(T x, T lo, T hi) {
    return select(x < lo, lo, select(x > hi, hi, x));
}

// The stages' denormal flush: below 1e-24 in magnitude reads 0.
inline float flushv(float v) { return std::fabs(v) < 1e-24f ? 0.0f : v; }
inline FV flushv(FV v) { return select(absv(v) < 1e-24f, FV(0.0f), v); }

// True when every lane of `c` is set.
inline bool all(MV c) { return _mm256_movemask_ps(c.m) == 0xFF; }

// Voices a sample type carries: one on float, kWidth on FV.
template <class T>
inline constexpr int kLanesOf = 1;
template <>
inline constexpr int kLanesOf<FV> = FV::kWidth;

// Eight u32 words, one a lane (an integer phase, 2^32 = one cycle).
struct IV {
    __m256i v = _mm256_setzero_si256();
};

// The integer word of a sample type: u32 on float, IV on FV (phases, accumulators).
template <class T> struct PhaseWordOf { using type = std::uint32_t; };
template <> struct PhaseWordOf<FV> { using type = IV; };

// The SHARC's FIX and FLOAT between a sample and its integer word (nd-matrix-1 fm mod.rs fix, flt).
constexpr double pow2(int n) {
    double v = 1.0;
    for (; n > 0; --n) v *= 2.0;
    for (; n < 0; ++n) v *= 0.5;
    return v;
}

// `FIX Fx BY shift`: x 2^shift rounded to nearest even, saturating (NaN: 0). On FV
// the product is formed in float, exactly (a power of two, scaling up), and rounded by the
// conversion in the default rounding mode.
template <int Shift>
std::uint32_t fix(float x) {
    constexpr double k = pow2(Shift);
    const double v = std::nearbyint(double(x) * k);
    if (std::isnan(v)) return 0u;
    return std::uint32_t(std::int32_t(std::clamp(v, -2147483648.0, 2147483647.0)));
}
template <int Shift>
IV fix(FV x) {
    constexpr float k = float(pow2(Shift));
    const __m256 v = _mm256_mul_ps(x.v, _mm256_set1_ps(k));
    __m256i i = _mm256_cvtps_epi32(v);  // out of range and NaN: 0x80000000
    const __m256 hi = _mm256_cmp_ps(v, _mm256_set1_ps(2147483648.0f), _CMP_GE_OQ);
    i = _mm256_blendv_epi8(i, _mm256_set1_epi32(0x7FFFFFFF), _mm256_castps_si256(hi));
    const __m256 ord = _mm256_cmp_ps(v, v, _CMP_ORD_Q);
    return {_mm256_and_si256(i, _mm256_castps_si256(ord))};
}

// `FLOAT Rx BY shift`: the signed word times 2^shift. On FV the conversion rounds
// once and the scale is exact (|result| >= 2^-31), the one rounding of the scalar's double.
template <int Shift>
float flt(std::uint32_t w) {
    constexpr double k = pow2(Shift);
    return float(double(std::int32_t(w)) * k);
}
template <int Shift>
FV flt(IV w) {
    constexpr float k = float(pow2(Shift));
    return FV(_mm256_cvtepi32_ps(w.v)) * k;
}

inline std::uint32_t add(std::uint32_t a, std::uint32_t b) { return a + b; }
inline IV add(IV a, IV b) { return {_mm256_add_epi32(a.v, b.v)}; }

// Lane `lane` of a state word: the word itself on float and u32.
inline void setWord(float& v, int, float x) { v = x; }
inline void setWord(FV& v, int lane, float x) { v.setLane(lane, x); }
inline void setWord(std::uint32_t& v, int, std::uint32_t x) { v = x; }
inline void setWord(IV& v, int lane, std::uint32_t x) {
    alignas(32) std::uint32_t l[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(l), v.v);
    l[lane] = x;
    v.v = _mm256_load_si256(reinterpret_cast<const __m256i*>(l));
}

}  // namespace nordvst::synth
