#pragma once
// LP24: the four-pole low pass of the firmware synth strip, Core 2 stage 0x12566E, written as
// direct C++, with the opt-in firmware laws that feed it its cutoff and resonance.
//
// Ported from nd-matrix-1 crates/nord-core/src/synth/fw_filter.rs (FwFilter, FwCoefs and
// TablePos for the kind Lp4), fw_cutoff_env.rs (fw_stage_r_of_knob, non-ladder) and
// fw_filter_law.rs (resonance_position) (rev 88cceab, PolyForm Noncommercial 1.0.0), keeping the
// same operations in the same order on plain floats. Held to nd-matrix-1's output word for word
// (the cutoff law below fc = F, see the guard), and to its Python-model rows at its own tolerance,
// 2e-5 (tests/synth_stages_test.cpp). The other filter types build on it in filter.h. Not the
// AMP LP24 of the FX chip (fx/lp24.h, routine 0x124EFA), a different routine.
//
// Two identical resonant sections in series, trapezoidal integration, the band state a of each
// clipped to +-1 as the only non-linearity. Per call of 4 stage samples at 2F, the prologue
// (Lp24Coefs) is computed once from the cutoff coefficient R and the table position:
//
//   cin = A[idx] + (A[idx+1] - A[idx]) fr      P = B[idx] + (B[idx+1] - B[idx]) fr
//   N = 1 / sqrt(1 + R P + R^2)   g = 2 R N   k = P N
//   m = (u + b) / 2   c' = c + g a   v = m - c' - k a   a' = clip(a + g v)   b' = u   y = (c' + c) / 2
//
// - Cutoff law (fw_cutoff_env.rs, ticket 05's semitone law, not the engine's 2^(8 amount level)):
//   R = min(tan(pi fc / 2F), 1.99), fc = 13.75 Hz 2^(index / 12), index the cutoff index sum in
//   semitones (knob, envelope, LFO and key terms are the caller's). From fc = F (index 139.5) the
//   tangent of nd-matrix-1's law turns negative (the prologue would read R as 0, closed); the
//   firmware saturates there, so R is the clip 1.99 (the oracle row of cutoff knob 127, index 158,
//   reads 1.99, tests/synth_filters_test.cpp). Below F the law is nd-matrix-1's word for word.
// - Resonance law (fw_filter_law.rs): the settled table position 64 + 128 (res - 0.5), clipped
//   to 127.999, res = knob / 127.
//
// Provenance (nd-matrix-1's): the stage VERIFIED bit exact by its Python model against the
// oracle; the clip at 1.0 VERIFIED; the tables VERIFIED (lp24_tables.h); the cutoff law VERIFIED
// against the oracle tap within 0.6 % in R (17 base knobs, 8 envelope points), its stage rate 2F
// VERIFIED through 13.75 Hz = A0 / 2; the resonance position VERIFIED (128 knobs, settled value of
// the 0.995 pass smoother, whose glide is not ported here); the exact 1 / sqrt instead of the
// firmware's seed and two Newton steps is nd-matrix-1's choice (about 1e-7 relative).

#include "fx/sharc.h"
#include "synth/lanes.h"
#include "synth/lp24_tables.h"
#include "cr_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nordvst::synth {

// The stage rate, 2F: 4 samples per pass of 2 frames of F.
inline constexpr float kStageRateHz = float(2.0 * fx::sharc::kFirmwareRateHz);

// fw_cutoff_env.rs fw_stage_r_of_knob (non-ladder): R of a cutoff index in semitones.
inline float cutoffR(float index) {
    const float hz = 13.75f * crm::exp2(index / 12.0f);
    if (!(hz < 0.5f * kStageRateHz)) return 1.99f;
    return std::fmin(crm::tan(3.14159265f * hz / kStageRateHz), 1.99f);
}

// fw_filter_law.rs resonance_position: table position 0 .. 127.999 of a panel resonance 0..1.
inline float resonancePosition(float res) {
    const float w = std::clamp(res, 0.0f, 1.0f) - 0.5f;
    return std::fmin(64.0f + 128.0f * w, 127.999f);
}

// Table position: index 0..127 and the fraction toward index + 1.
struct TablePos {
    int idx = 0;
    float fr = 0.0f;

    // A continuous position, clipped to 0 .. 127.999; non-finite gives 0.
    static TablePos fromValue(float pos) {
        const float p = std::isfinite(pos) ? std::clamp(pos, 0.0f, 127.0f + 0.999f) : 0.0f;
        const int i = int(p);
        return {i, p - float(i)};
    }

    // The position word DM(I3 - 28): byte 3 the index (at most 127), the low 24 bits the fraction.
    static TablePos fromWord(std::uint32_t word) {
        return {std::min(int((word >> 24) & 0xFF), 127), float(word & 0x00FFFFFFu) / 16777216.0f};
    }
};

// The prologue of one call.
struct Lp24Coefs {
    float cin = 1.0f, g = 0.0f, k = 0.0f;

    static float interp(const std::uint32_t* table, TablePos pos) {
        const float a = fx::sharc::f(table[pos.idx]), b = fx::sharc::f(table[pos.idx + 1]);
        return a + (b - a) * pos.fr;
    }

    // LP24's prologue on its tables A and B (filter.h FilterRes reads C for BP and D for LP12).
    static Lp24Coefs make(float r, TablePos pos) {
        return make(r, interp(lp24_tables::kA, pos), interp(lp24_tables::kB, pos));
    }

    // The same from the gain and damping already read at the resonance position, which every
    // voice of a call shares (filter.h FilterRes).
    static Lp24Coefs make(float r, float cin, float p) {
        r = std::isfinite(r) ? std::fmax(r, 0.0f) : 0.0f;
        const float n = 1.0f / std::sqrt(1.0f + r * p + r * r);
        return {cin, 2.0f * r * n, p * n};
    }
};

// What a resonant section returns (fw_filter.rs FwFilter::section): the low state of LP12 and
// LP24, the band state of BP 0x125913, the high output of HP 0x125A50.
enum class SectionTap { Low, Band, High };

// One resonant section, state [a, b, c] (band state, previous input, low state), on the prologue
// g, k and, for the high pass, h = 1 - g^2 / 4 - g k / 2:
//   LP, BP: v = (u + b) / 2 - c' - k a     HP: v = u h - c' - k a (b is not written)
// T is float, or FV for eight voices (lanes.h). Values too small to matter go to zero (flushv),
// so the states never become denormal.
template <class T>
T resonantSection(T* st, T u, T g, T k, T h, SectionTap tap) {
    const T a = st[0], b = st[1], c = st[2];
    const T cNew = c + g * a;
    if (tap == SectionTap::High) {
        const T v = u * h - cNew - k * a;
        st[0] = flushv(clipv(a + g * v, 1.0f));
        st[2] = flushv(cNew);
        return v;
    }
    const T v = 0.5f * (u + b) - cNew - k * a;
    const T aNew = clipv(a + g * v, 1.0f);
    st[0] = flushv(aNew);
    st[1] = flushv(u);
    st[2] = flushv(cNew);
    return tap == SectionTap::Band ? aNew : 0.5f * (cNew + c);
}

// The stage state: [a, b, c] per section.
struct Lp24 {
    float s[2][3] = {};

    // Filters one call of 4 stage samples in place, as the stage writes its record.
    void process(float x[4], const Lp24Coefs& co) {
        for (int i = 0; i < 4; ++i) {
            const float in = std::isfinite(x[i]) ? x[i] : 0.0f;
            const float y1 = resonantSection(s[0], co.cin * in, co.g, co.k, 0.0f, SectionTap::Low);
            x[i] = resonantSection(s[1], y1, co.g, co.k, 0.0f, SectionTap::Low);
        }
    }
};

}  // namespace nordvst::synth
