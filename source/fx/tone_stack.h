#pragma once
// AMP EQ: the tone stack of the Nord Stage 4 amp section, written as direct
// C++ from the firmware routine 0x1243F4, with the words the ARM sends for
// kAmpBass, kAmpMid, kAmpTreble and kAmpMidFreq.
//
// Ported from nd-matrix-1 crates/nord-core/src/fx/fw_tone_stack.rs
// (FwToneStack2), fw_eq.rs, fw_eq_tables.rs and the tone_* laws of fw_map.rs
// (PolyForm Noncommercial 1.0.0), keeping the same operations in the same
// order on plain floats. Its golden vectors (tests/golden/amp_golden.h) hold
// the routine to 5e-6 per word.
//
// Per call of two frames: the six parameters are smoothed toward their
// targets, then per frame and channel a state-variable section whose band
// integrator is clipped to +-L, one-pole shelves around it:
//   u += a (x - u); s = x + A u; z += B w; w = clip(w + B ((s + x') / 2 - z - C w), L);
//   y = s + D w; r = G y; d = r - q; out = y + F d; q = r + E d.
//
// Provenance (nd-matrix-1's): the routine VERIFIED on the oracle; every word at
// the captured counts and indices VERIFIED (amp_tables.h); linear between the
// 13 captured counts and the 11 captured mid frequency indices (the mid step B
// linear in ln), and the product form of a joint mid gain and frequency,
// ASSUMED; the smoother k = 0.99078 and the bound L = 1 ASSUMED.

#include "fx/amp_tables.h"
#include "fx/sharc.h"
#include "cr_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nordvst::fx {

namespace tone_stack {

// The words a float context word reads as: a zero exponent field is zero.

inline constexpr int kSmooth = -0x11, kLimit = -0xE, kPole = -0x14;
// Per channel states, left word (the right one is + 1).
inline constexpr int kSmoother = -0xD, kPrevious = -0x9, kBand = -0x7, kLow = -0x5, kShelf = -0xB;

// fw_map.rs tone_table: linear between the 13 counts, clamped to -60..60.
inline float table(const std::uint32_t (&t)[13], float counts) {
    const auto& n = amp_tables::kToneCounts;
    const float x = std::clamp(counts, -60.0f, 60.0f);
    int hi = 12;
    for (int i = 0; i < 13; ++i)
        if (float(n[i]) >= x) {
            hi = i;
            break;
        }
    hi = std::max(hi, 1);
    const float x0 = float(n[hi - 1]), x1 = float(n[hi]);
    const float s = (x - x0) / (x1 - x0);
    return sharc::f(t[hi - 1]) + s * (sharc::f(t[hi]) - sharc::f(t[hi - 1]));
}

inline float shelfGain(float counts) { return table(amp_tables::kToneShelfGain, counts); }
inline float shelfPole(float counts) { return table(amp_tables::kToneShelfPole, counts); }
inline float bassSmoother(float counts) { return table(amp_tables::kToneBassSmoother, counts); }

struct Mid { float b, c, d; };

// fw_eq_tables.rs words: the mid band (B, C, D) of gain `counts` at frequency
// index `index`, B = Bf(f) Bg(g) / Bg(0), C = Cf(f) Cg(g) / Cg(0), D = Dg(g).
inline Mid midWords(float counts, float index) {
    namespace t = amp_tables;
    const float x = std::clamp(index, 0.0f, 127.0f);
    int hi = 10;
    for (int i = 0; i < 11; ++i)
        if (float(t::kFreqIndices[i]) >= x) {
            hi = i;
            break;
        }
    hi = std::max(hi, 1);
    const float x0 = float(t::kFreqIndices[hi - 1]), x1 = float(t::kFreqIndices[hi]);
    const float s = (x - x0) / (x1 - x0);
    const float bf = crm::exp(crm::log(sharc::f(t::kMidBFreq[hi - 1])) * (1.0f - s) +
                              crm::log(sharc::f(t::kMidBFreq[hi])) * s);
    const float cf = sharc::f(t::kMidCFreq[hi - 1]) + s * (sharc::f(t::kMidCFreq[hi]) - sharc::f(t::kMidCFreq[hi - 1]));
    const float bg = table(t::kMidBGain, counts), cg = table(t::kMidCGain, counts), dg = table(t::kMidDGain, counts);
    const float b0 = table(t::kMidBGain, 0.0f), c0 = table(t::kMidCGain, 0.0f);
    return {bf * bg / b0, cf * cg / c0, dg};
}

// fw_eq.rs FwEqStage::set: the target words of a setting (counts -60..60,
// index 0..127); with `settle`, the smoothed copies (+ 2) start on them.
inline void setTargets(std::uint32_t* c, float bass, float mid, float treble, float freq, bool settle) {
    const Mid m = midWords(mid, freq);
    const struct { int offset; float value; bool smoothed; } words[] = {
        {-0x20, shelfGain(bass), true},
        {-0x1F, m.b, true},
        {-0x1C, shelfPole(treble), true},
        {-0x1B, shelfGain(treble), true},
        {-0x17, m.c, true},
        {-0x18, m.d, true},
        {kPole, bassSmoother(bass), false},
        {kSmooth, sharc::f(amp_tables::kEqSmooth), false},
    };
    for (const auto& x : words) {
        c[x.offset] = sharc::w(x.value);
        if (settle && x.smoothed) c[x.offset + 2] = sharc::w(x.value);
    }
}

// FwEqStage::new: c[0] of a zeroed context; L = 1, the targets settled.
inline void build(std::uint32_t* c, float bass, float mid, float treble, float freq) {
    c[kLimit] = sharc::w(1.0f);
    setTargets(c, bass, mid, treble, freq, true);
}


} // namespace tone_stack

// One call on two stereo frames, in place: [l0, r0, l1, r1].
inline void toneStack(std::uint32_t* c, float* frames) {
    using namespace tone_stack;
    const float k = sharc::value(c[kSmooth]), lim = sharc::value(c[kLimit]), pole = sharc::value(c[kPole]);
    const float feed = sharc::smooth(sharc::value(c[-0x1E]), sharc::value(c[-0x20]), k);        // A
    const float step = sharc::smooth(sharc::value(c[-0x1D]), sharc::value(c[-0x1F]), k);        // B
    const float damp = sharc::smooth(sharc::value(c[-0x15]), sharc::value(c[-0x17]), k);        // C
    const float mix = sharc::smooth(sharc::value(c[-0x16]), sharc::value(c[-0x18]), k);         // D
    const float shelfPole = sharc::smooth(sharc::value(c[-0x1A]), sharc::value(c[-0x1C]), k);   // E
    const float shelfGain = sharc::smooth(sharc::value(c[-0x19]), sharc::value(c[-0x1B]), k);   // F
    const float level = (lim - shelfPole) / 2.0f;                      // G
    c[-0x1E] = sharc::w(feed);
    c[-0x1D] = sharc::w(step);
    c[-0x15] = sharc::w(damp);
    c[-0x16] = sharc::w(mix);
    c[-0x1A] = sharc::w(shelfPole);
    c[-0x19] = sharc::w(shelfGain);
    c[-0x13] = sharc::w(level);
    c[-0x12] = sharc::w((lim - shelfGain) / 2.0f);
    for (int ch = 0; ch < 2; ++ch) {
        float u = sharc::value(c[kSmoother + ch]);
        float prev = sharc::value(c[kPrevious + ch]);
        float w = sharc::value(c[kBand + ch]);
        float z = sharc::value(c[kLow + ch]);
        float q = sharc::value(c[kShelf + ch]);
        for (int n = 0; n < 2; ++n) {
            const float x = frames[2 * n + ch];
            u += pole * (x - u);
            const float s = x + feed * u;
            z += step * w;
            w = sharc::clip(w + step * ((s + prev) / 2.0f - z - damp * w), lim);
            const float y = s + mix * w;
            const float r = level * y;
            const float d = r - q;
            frames[2 * n + ch] = y + shelfGain * d;
            q = r + shelfPole * d;
            prev = x;
        }
        c[kSmoother + ch] = sharc::w(u);
        c[kPrevious + ch] = sharc::w(prev);
        c[kBand + ch] = sharc::w(w);
        c[kLow + ch] = sharc::w(z);
        c[kShelf + ch] = sharc::w(q);
    }
}

} // namespace nordvst::fx
