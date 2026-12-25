// The six ANALOG filter types of source/synth/filter.h, their cutoff laws and the filter envelope,
// against nd-matrix-1:
//
// - word for word against nd-matrix-1's own Rust output (golden/synth_filters_rust.h, dumped by
//   tools/ndm1_synth_filters_dump.rs): the tables, every stage on its goldens and on the opt-in
//   laws, the knob laws, the filter chain;
// - at nd-matrix-1's own tolerances against the goldens it holds itself to: the Python models of
//   the stages (coefficients 5e-6 or 2e-6 relative, outputs 2e-5, LP12 1e-6) and the oracle rows of
//   the laws (R within 0.6 % or 0.5 %, the clip within 1e-3, semitones within 0.05 or 0.01, the
//   velocity factor within 1 ulp).
//
// Every check is calibrated: rerun on a known-bad input (a word nudged, a table read one index
// off, the wrong type, the wrong law), it must fail.

#include "golden/compare.h"
#include "golden/synth_filters_rust.h"
#include "golden/synth_velocity_rust.h"
#include "synth/adr.h"
#include "synth/adr_lanes.h"
#include "synth/filter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

namespace sy = nordvst::synth;
namespace g = nordvst::golden::synth_filters;
using nordvst::fx::sharc::f;
using nordvst::fx::sharc::w;
using sy::FilterType;
using Words = std::vector<std::uint32_t>;

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

int differing(const Words& got, const std::uint32_t* want) {
    int n = 0;
    for (std::size_t i = 0; i < got.size(); ++i) n += got[i] != want[i];
    return n;
}

double worstAbs(const Words& got, const std::uint32_t* want) {
    double m = 0;
    for (std::size_t i = 0; i < got.size(); ++i) m = std::fmax(m, std::fabs(double(f(got[i])) - double(f(want[i]))));
    return m;
}

// nd-matrix-1's coefficient check: |got - want| <= rel |want| + abs, as the excess over it.
bool within(const Words& got, const std::uint32_t* want, double rel, double abs) {
    for (std::size_t i = 0; i < got.size(); ++i) {
        const double a = f(got[i]), b = f(want[i]);
        if (std::fabs(a - b) > rel * std::fabs(b) + abs) return false;
    }
    return true;
}

Words copy(const std::uint32_t* p, int n) { return Words(p, p + n); }

float noise(std::uint32_t& s) {
    s = s * 1664525u + 1013904223u;
    return float(s >> 8) / 16777216.0f - 0.5f;
}

void run4(sy::Filter& flt, const sy::FilterCoefs& co, const float* in, Words& out) {
    float x[4] = {in[0], in[1], in[2], in[3]};
    flt.process(x, co);
    for (float v : x) out.push_back(w(v));
}

// Runs `n` golden input words (a multiple of 4) through one filter, a call per 4.
void feed(sy::Filter& flt, const sy::FilterCoefs& co, const std::uint32_t* words, int n, Words& out) {
    for (int s = 0; s < n; s += 4) {
        const float in[4] = {f(words[s]), f(words[s + 1]), f(words[s + 2]), f(words[s + 3])};
        run4(flt, co, in, out);
    }
}

// Coefficient and output words of a golden run.
struct GoldRun {
    Words coefs, out;
};

// --- Tables ----------------------------------------------------------------------------------

void testTables() {
    std::printf("Tables (C, D, ladder rows and shaper, stage 3)\n");
    namespace t = sy::filter_tables;
    const struct {
        const std::uint32_t *ours, *rust;
        int n;
    } tabs[] = {{t::kC, g::kTabC, 129},       {t::kD, g::kTabD, 129},       {t::kRow0, g::kTabRow0, 129},
                {t::kRow1, g::kTabRow1, 129}, {t::kRow2, g::kTabRow2, 129}, {t::kRow4, g::kTabRow4, 129},
                {t::kShaper, g::kTabShaper, 1025}, {t::kT0, g::kTabT0, 129}, {t::kT1, g::kTabT1, 129},
                {t::kT2, g::kTabT2, 129}};
    int bad = 0, shifted = 0;
    for (const auto& tab : tabs) {
        bad += differing(copy(tab.ours, tab.n), tab.rust);
        shifted += differing(copy(tab.ours + 1, tab.n - 1), tab.rust) > 0;
    }
    check(bad == 0, "10 tables equal nd-matrix-1's arrays entry for entry (2186 words)");
    check(shifted == 10, "calibrated: every table read one index off differs");
}

// --- Two-section stages: LP24, BP, HP goldens and LP12 ---------------------------------------

const FilterType kSecTypes[3] = {FilterType::Lp24, FilterType::Bp, FilterType::Hp};

// nd-matrix-1's rows x (lp, bp, hp). `bad` 1 nudges row 0's R by an ulp, 2 by 2 %, 3 runs each
// row's coefficients through the next type.
GoldRun secGold(int bad = 0) {
    GoldRun run;
    for (int r = 0; r < g::kSecGoldRows; ++r) {
        float rr = f(g::kSecGoldR[r]);
        if (bad == 1 && r == 0) rr = std::nextafter(rr, 2.0f);
        if (bad == 2 && r == 0) rr *= 1.02f;
        for (int t = 0; t < 3; ++t) {
            auto co = sy::FilterCoefs::make(kSecTypes[t], rr, sy::TablePos::fromWord(g::kSecGoldW28[r]));
            run.coefs.insert(run.coefs.end(), {w(co.sec.cin), w(co.sec.g), w(co.sec.k)});
            if (bad == 3) co.type = kSecTypes[(t + 1) % 3];
            sy::Filter flt;
            feed(flt, co, g::kSecGoldInput, 48, run.out);
        }
    }
    return run;
}

// `bad` reads LP24's damping table B instead of D.
Words lp12Gold(bool bad = false) {
    Words out;
    for (int r = 0; r < 2; ++r) {
        auto co = sy::FilterCoefs::make(FilterType::Lp12, f(g::kLp12R[r]), sy::TablePos::fromWord(g::kLp12W28[r]));
        if (bad) {
            const auto lp24 = sy::FilterCoefs::make(FilterType::Lp24, f(g::kLp12R[r]), sy::TablePos::fromWord(g::kLp12W28[r]));
            co.sec.g = lp24.sec.g, co.sec.k = lp24.sec.k;
        }
        sy::Filter flt;
        feed(flt, co, g::kLp12Input + 8 * r, 8, out);
    }
    return out;
}

void testSections() {
    std::printf("LP24 0x12566E, BP 0x125913, HP 0x125A50, LP12 0x1253BD\n");
    const auto run = secGold();
    std::printf("    golden rows: %d of 432 words differ from nd-matrix-1, worst %.3g against its Python model\n",
                differing(run.out, g::kSecGoldRust), worstAbs(run.out, g::kSecGoldPython));
    check(differing(run.coefs, g::kSecGoldCoefRust) == 0 && differing(run.out, g::kSecGoldRust) == 0,
          "golden rows: prologue and output word-identical to nd-matrix-1's FwFilter (3 rows x 3 types)");
    check(within(run.coefs, g::kSecGoldCoefPython, 5e-6, 0.0), "prologue within 5e-6 relative of the Python model");
    check(worstAbs(run.out, g::kSecGoldPython) < 2e-5, "output within 2e-5 of the Python model (nd-matrix-1's tolerance)");
    check(differing(secGold(1).out, g::kSecGoldRust) > 0, "calibrated: an R word nudged by one ulp differs");
    const auto off = secGold(2);
    check(!within(off.coefs, g::kSecGoldCoefPython, 5e-6, 0.0) && worstAbs(off.out, g::kSecGoldPython) >= 2e-5,
          "calibrated: an R word 2 % off fails both tolerances");
    check(worstAbs(secGold(3).out, g::kSecGoldPython) >= 2e-5, "calibrated: the wrong type fails the tolerance");
    const auto lp12 = lp12Gold();
    std::printf("    LP12: worst %.3g against the Python words\n", worstAbs(lp12, g::kLp12Python));
    check(differing(lp12, g::kLp12Rust) == 0, "LP12 word-identical to nd-matrix-1 (2 rows x 8 samples)");
    check(worstAbs(lp12, g::kLp12Python) < 1e-6, "LP12 within 1e-6 of the Python words (nd-matrix-1's tolerance)");
    check(worstAbs(lp12Gold(true), g::kLp12Python) >= 1e-6, "calibrated: LP24's damping table B fails it");
}

// --- Ladder24 --------------------------------------------------------------------------------

// `bad` 1 nudges row 3's kf (position 0.8, resonance 0.81) by an ulp, 2 scales it by 1.05, 3
// reads the resonance one index up.
GoldRun ladGold(int bad = 0) {
    GoldRun run;
    for (int r = 0; r < g::kLadGoldRows; ++r) {
        auto pos = sy::TablePos::fromWord(g::kLadGoldWords[2 * r + 1]);
        if (bad == 3) pos.idx = std::min(pos.idx + 1, 127);
        const auto co = sy::LadderCoefs::make(f(g::kLadGoldWords[2 * r]), pos);
        run.coefs.insert(run.coefs.end(), {w(co.b), w(co.a), w(co.c), w(co.kf)});
        sy::FilterCoefs gco;
        gco.type = FilterType::Ladder;
        const std::uint32_t* c = g::kLadGoldCoefPython + 4 * r;
        gco.ladder = {f(c[0]), f(c[1]), f(c[2]), f(c[3])};
        if (bad == 1 && r == 3) gco.ladder.kf = std::nextafter(gco.ladder.kf, 2.0f);
        if (bad == 2 && r == 3) gco.ladder.kf *= 1.05f;
        sy::Filter flt;
        feed(flt, gco, g::kLadGoldInput, 64, run.out);
    }
    return run;
}

void testLadder() {
    std::printf("Ladder24 \"LP M\" 0x12549D\n");
    const auto run = ladGold();
    std::printf("    golden rows: worst %.3g against the Python model\n", worstAbs(run.out, g::kLadGoldPython));
    check(differing(run.coefs, g::kLadGoldCoefRust) == 0 && differing(run.out, g::kLadGoldRust) == 0,
          "golden rows: coefficients and output word-identical to nd-matrix-1 (5 rows x 64 samples)");
    check(within(run.coefs, g::kLadGoldCoefPython, 2e-6, 1e-9), "coefficients within 2e-6 relative of the Python model");
    check(worstAbs(run.out, g::kLadGoldPython) < 2e-5, "output within 2e-5 of the Python model (nd-matrix-1's tolerance)");
    check(!within(ladGold(3).coefs, g::kLadGoldCoefPython, 2e-6, 1e-9), "calibrated: the resonance one index up fails");
    check(differing(ladGold(1).out, g::kLadGoldRust) > 0, "calibrated: a kf nudged by one ulp differs");
    check(worstAbs(ladGold(2).out, g::kLadGoldPython) >= 2e-5, "calibrated: a kf 5 % off fails the tolerance");
    // The ramp the ladder reads: the oracle (word, R) pairs of fw_strip_cutoff.rs.
    Words ramp, rampOracle, rampRust, rampBad;
    for (int i = 0; i < g::kRampPairs; ++i) {
        const std::uint32_t* p = g::kRampPair + 3 * i;
        ramp.push_back(w(sy::filter_detail::stripRamp(std::int32_t(p[0]))));
        rampBad.push_back(w(sy::filter_detail::stripRamp(std::int32_t(p[0]) + (1 << 22))));
        rampOracle.push_back(p[1]);
        rampRust.push_back(p[2]);
    }
    check(differing(ramp, rampRust.data()) == 0, "strip ramp word-identical to fw_strip_cutoff_r (19 words)");
    check(within(ramp, rampOracle.data(), 0.0, 5e-6), "strip ramp within 5e-6 of the oracle pairs (nd-matrix-1's tolerance)");
    check(!within(rampBad, rampOracle.data(), 0.0, 5e-6), "calibrated: a word a quarter index up fails");
    // The strip cases: strip R -> stage coefficients, recorded by the oracle.
    Words coefs, wantC, coefsBad;
    for (int c = 0; c < g::kLadStripCases; ++c) {
        const std::uint32_t* k = g::kLadStrip + 7 * c;
        const auto co = sy::FilterCoefs::make(FilterType::Ladder, f(k[1]), sy::TablePos::fromWord(k[2])).ladder;
        coefs.insert(coefs.end(), {w(co.b), w(co.a), w(co.c), w(co.kf)});
        wantC.insert(wantC.end(), k + 3, k + 7);
        const auto ex = sy::FilterCoefs::make(FilterType::Ladder, sy::cutoffR(float(std::int32_t(k[0])) / 16777216.0f + 52.0f),
                                              sy::TablePos::fromWord(k[2]))
                            .ladder;
        coefsBad.insert(coefsBad.end(), {w(ex.b), w(ex.a), w(ex.c), w(ex.kf)});
    }
    check(within(coefs, wantC.data(), 2e-6, 1e-9), "strip cases: coefficients within 2e-6 of the oracle stage");
    check(!within(coefsBad, wantC.data(), 2e-6, 1e-9), "calibrated: the exponential law instead of the ramp fails");
}

// --- Stage 3 ---------------------------------------------------------------------------------

// `bad` 1 nudges row 0's R by an ulp, 2 scales it by 1.02.
GoldRun s3Gold(int bad = 0) {
    GoldRun run;
    for (int r = 0; r < g::kS3GoldRows; ++r) {
        float rr = f(g::kS3GoldWords[2 * r]);
        if (bad == 1 && r == 0) rr = std::nextafter(rr, 2.0f);
        if (bad == 2 && r == 0) rr *= 1.02f;
        const auto co = sy::FilterCoefs::make(FilterType::LpHp, rr, sy::TablePos::fromWord(g::kS3GoldWords[2 * r + 1]));
        const auto& s = co.stage3;
        run.coefs.insert(run.coefs.end(), {w(s.h), w(s.g), w(s.v), w(s.kc), w(s.x1x2), w(s.x2), w(s.kh)});
        sy::Filter flt;
        feed(flt, co, g::kS3GoldInput, 64, run.out);
    }
    return run;
}

void testStage3() {
    std::printf("LP+HP, stage 0x1257B2 (raw kFltType 3)\n");
    const auto run = s3Gold();
    std::printf("    golden rows: worst %.3g against the Python model\n", worstAbs(run.out, g::kS3GoldPython));
    check(differing(run.coefs, g::kS3GoldCoefRust) == 0 && differing(run.out, g::kS3GoldRust) == 0,
          "golden rows: coefficients and output word-identical to nd-matrix-1 (5 rows x 64 samples)");
    Words six;  // the Python model holds the six frame words, not kh
    for (std::size_t i = 0; i < run.coefs.size(); ++i)
        if (i % 7 != 6) six.push_back(run.coefs[i]);
    check(within(six, g::kS3GoldCoefPython, 2e-6, 1e-9), "coefficients within 2e-6 relative of the Python model");
    check(worstAbs(run.out, g::kS3GoldPython) < 2e-5, "output within 2e-5 of the Python model (nd-matrix-1's tolerance)");
    check(differing(s3Gold(1).out, g::kS3GoldRust) > 0, "calibrated: an R word nudged by one ulp differs");
    check(worstAbs(s3Gold(2).out, g::kS3GoldPython) >= 2e-5, "calibrated: an R word 2 % off fails the tolerance");
}

// --- The six types on the opt-in laws --------------------------------------------------------

struct LawRun {
    Words r, coefs, out;
};

// Every type in kFltType order, 7 rows x 128 calls; `wrongType` runs type t's coefficients
// through type t + 1, `nudge` moves row 2's index by 1e-3 semitone.
LawRun lawRun(bool wrongType = false, bool nudge = false) {
    LawRun run;
    std::uint32_t s = g::kSeed;
    std::vector<float> xs(4 * g::kLawCalls);
    for (float& x : xs) x = noise(s);
    for (int t = 0; t < 6; ++t) {
        const auto type = FilterType(t);
        for (int row = 0; row < g::kLawRows; ++row) {
            const float knob = f(g::kLawIndex[row]);
            const auto pos = sy::TablePos::fromValue(sy::resonancePosition(f(g::kLawRes[row])));
            const float amp = 1.0f + float(row);
            sy::Filter flt;
            for (int c = 0; c < g::kLawCalls; ++c) {
                float index = knob < 0.0f ? 10.0f + float(c) : knob;
                if (nudge && row == 2) index += 1e-3f;
                const float r = sy::stageR(type, index);
                auto co = sy::FilterCoefs::make(type, r, pos);
                run.r.push_back(w(r));
                const auto& l = co.ladder;
                const auto& s3 = co.stage3;
                const float q[7] = {l.b, l.a, l.c, l.kf, 0.0f, 0.0f, 0.0f};
                const float q3[7] = {s3.h, s3.g, s3.v, s3.kc, s3.x1x2, s3.x2, s3.kh};
                const float qs[7] = {co.sec.cin, co.sec.g, co.sec.k, co.h, 0.0f, 0.0f, 0.0f};
                const float* qq = type == FilterType::Ladder ? q : type == FilterType::LpHp ? q3 : qs;
                for (int k = 0; k < 7; ++k) run.coefs.push_back(w(qq[k]));
                if (wrongType) co.type = FilterType((t + 1) % 6);
                float in[4];
                for (int i = 0; i < 4; ++i) in[i] = xs[4 * c + i] * amp;
                run4(flt, co, in, run.out);
            }
        }
    }
    return run;
}

void testLaws() {
    std::printf("The six types on the opt-in laws, one prologue per call of 4 samples at 2F\n");
    const auto run = lawRun();
    const int per = g::kLawRows * g::kLawCalls;
    const char* names[6] = {"LP12", "LP24", "Ladder", "LP+HP", "BP", "HP"};
    for (int t = 0; t < 6; ++t) {
        const Words r(run.r.begin() + t * per, run.r.begin() + (t + 1) * per);
        const Words co(run.coefs.begin() + 7 * t * per, run.coefs.begin() + 7 * (t + 1) * per);
        const Words out(run.out.begin() + 4 * t * per, run.out.begin() + 4 * (t + 1) * per);
        const bool ok = differing(r, g::kLawR + t * per) == 0 && differing(co, g::kLawCoefs + 7 * t * per) == 0 &&
                        differing(out, g::kLawOut + 4 * t * per) == 0;
        char what[128];
        std::snprintf(what, sizeof what, "%s: R, prologue and output word-identical (7 rows x 128 calls)", names[t]);
        check(ok, what);
    }
    const auto wrong = lawRun(true);
    int typesOff = 0;
    for (int t = 0; t < 6; ++t)
        typesOff += differing(Words(wrong.out.begin() + 4 * t * per, wrong.out.begin() + 4 * (t + 1) * per),
                              g::kLawOut + 4 * t * per) > 0;
    check(typesOff == 6, "calibrated: each type run as the next one differs");
    const auto nudged = lawRun(false, true);
    check(differing(nudged.r, g::kLawR) > 0 && differing(nudged.out, g::kLawOut) > 0,
          "calibrated: an index nudged by 1e-3 semitone differs in R and output");
}

// --- Knob laws -------------------------------------------------------------------------------

void testKnobLaws() {
    std::printf("Knob laws: CUTOFF, the two R laws, RES, velocity factor\n");
    Words words, linear;
    for (int k = 0; k < 128; ++k) {
        words.push_back(std::uint32_t(std::int32_t((sy::cutoffIndexForKnob(k) - 52.0f) * 16777216.0f)));
        linear.push_back(std::uint32_t(std::int32_t((float(k) - 52.0f) * 16777216.0f)));
    }
    // Knobs 124 and 125 land above index 128, where a float index holds the word to 2^-16 semitone.
    const auto worstUnits = [](const Words& v) {
        std::int64_t m = 0;
        for (int k = 0; k < 128; ++k) m = std::max(m, std::abs(std::int64_t(std::int32_t(v[k])) - std::int32_t(g::kCutoffWord[k])));
        return m;
    };
    std::printf("    cutoff words: %d of 128 differ, worst %lld units of 2^-24 semitone\n", differing(words, g::kCutoffWord),
                (long long)worstUnits(words));
    check(worstUnits(words) <= 128, "cutoff word of all 128 knobs = cutoff_word_for_knob to the float index (CUTOFF_TOP above 117)");
    check(worstUnits(linear) > 128, "calibrated: the straight law above 117 fails");
    Words rExp, rLad, rLadBad;
    for (int i = 0; i < g::kSweep; ++i) {
        const float index = f(g::kSweepIndex[i]);
        rExp.push_back(w(sy::stageR(FilterType::Lp24, index)));
        rLad.push_back(w(sy::stageR(FilterType::Ladder, index)));
        rLadBad.push_back(w(sy::stageR(FilterType::Ladder, std::nextafter(index, 1e9f))));
    }
    Words far;
    for (int i = 0; i < 5; ++i) far.push_back(w(sy::stageR(FilterType::Ladder, f(g::kLadderFarIndex[i]))));
    check(differing(rExp, g::kSweepRExp) == 0, "exponential law R word-identical, 430 indexes -20 .. 138.7");
    check(differing(rLad, g::kSweepRLadder) == 0 && differing(far, g::kLadderFarR) == 0,
          "ladder ramp R word-identical, 430 indexes and 5 saturating ones");
    check(differing(rLadBad, g::kSweepRLadder) > 0, "calibrated: indexes nudged by one ulp differ on the ramp");
    Words res, resDefault;
    for (int k = 0; k < 128; ++k) {
        res.push_back(w(sy::resonancePosition(float(k) / 127.0f)));
        resDefault.push_back(w(std::fmin(127.0f * float(k) / 127.0f, 127.999f)));
    }
    check(differing(res, g::kResPosition) == 0, "resonance position of all 128 knobs word-identical (settled 64 + 128 w)");
    check(differing(resDefault, g::kResPosition) > 0, "calibrated: the engine default 127 r differs");
    Words vf, vfBad;
    for (int k = 0; k < 128; ++k) {
        vf.push_back(w(sy::velocityFactor(k, true)));
        vfBad.push_back(w(float(k) / 127.0f));
    }
    check(differing(vf, g::kFilterFactor) == 0, "velocity factor of all 128 key bytes word-identical to filter_factor");
    int ulps = 0, ulpsBad = 0;
    for (int i = 0; i < g::kOracleVelRows; ++i) {
        const std::uint32_t* v = g::kOracleVel + 3 * i;
        const auto d = [&](float x) { return std::uint32_t(std::abs(std::int64_t(w(x)) - std::int64_t(v[2]))); };
        ulps = std::max<int>(ulps, int(d(sy::velocityFactor(int(v[1]), v[0] != 0))));
        ulpsBad = std::max<int>(ulpsBad, int(d(v[0] != 0 ? float(v[1]) / 127.0f : 1.0f)));
    }
    check(ulps <= 1, "velocity factor within 1 ulp of the oracle (256 rows, settings 0 and 1)");
    check(ulpsBad > 1 && differing(vfBad, g::kFilterFactor) > 0, "calibrated: G / 127 fails both");

    // the amp velocity gain (adr.h ampVelocityGain), every setting and key byte, against
    // nd-matrix-1's amp_gain and the oracle rows it is held to; calibrated by every key byte
    // one up
    namespace gv = nordvst::golden::synth_velocity;
    Words ag, agBad;
    for (int s = 0; s < 4; ++s)
        for (int k = 0; k < 128; ++k) {
            ag.push_back(w(sy::ampVelocityGain(s, k)));
            agBad.push_back(w(sy::ampVelocityGain(s, k + 1)));   // every key byte one up
        }
    check(differing(ag, gv::kAmpGain) == 0, "amp velocity gain of 4 settings x 128 key bytes word-identical to amp_gain");
    int ampUlps = 0;
    for (int i = 0; i < gv::kOracleAmpRows; ++i) {
        const std::uint32_t* v = gv::kOracleAmp + 3 * i;
        ampUlps = std::max<int>(ampUlps, int(std::abs(std::int64_t(w(sy::ampVelocityGain(int(v[0]), int(v[1])))) - std::int64_t(v[2]))));
    }
    check(ampUlps <= 1, "amp velocity gain within 1 ulp of the oracle (512 rows)");
    check(differing(agBad, gv::kAmpGain) > 0, "calibrated: every key byte one up differs");

    // the key byte of a MIDI velocity (adr.h keyByteOf), velocities 0..127, against
    // key_velocity_g; calibrated by the velocity taken as the key byte, as before ticket 11
    Words kb, kbBad;
    for (int v = 0; v < 128; ++v) {
        kb.push_back(std::uint32_t(sy::keyByteOf(v)));
        kbBad.push_back(std::uint32_t(v));
    }
    check(differing(kb, gv::kKeyVelocityG) == 0, "key byte of all 128 velocities equal to key_velocity_g");
    check(differing(kbBad, gv::kKeyVelocityG) > 0, "calibrated: the velocity as the key byte differs");
}

// --- Oracle rows of the cutoff index sum -----------------------------------------------------

// nd-matrix-1's law before the guard of lp24.h cutoffR: tan past fc = F.
float unguardedR(float index) {
    const float hz = 13.75f * nordvst::crm::exp2(index / 12.0f);
    return std::fmin(nordvst::crm::tan(3.14159265f * hz / sy::kStageRateHz), 1.99f);
}

void testOracle() {
    std::printf("The index sum against the oracle rows\n");
    double base = 0;
    for (int i = 0; i < g::kOracleBaseRows; ++i) {
        const float knob = f(g::kOracleBase[2 * i]), want = f(g::kOracleBase[2 * i + 1]);
        base = std::fmax(base, std::fabs(sy::stageR(FilterType::Lp24, sy::cutoffIndexForKnob(int(knob))) / want - 1.0));
    }
    std::printf("    base rows: worst %.3g relative\n", base);
    check(base < 6e-3, "CUTOFF knob 0..127 (23 rows, CUTOFF_TOP and the clip included): R within 0.6 %");
    double env = 0, sat = 0, envDefault = 0, satUnguarded = 0;
    for (int i = 0; i < g::kOracleEnvRows; ++i) {
        const float knob = f(g::kOracleEnv[4 * i]), amt = f(g::kOracleEnv[4 * i + 1]);
        const float level = f(g::kOracleEnv[4 * i + 2]), want = f(g::kOracleEnv[4 * i + 3]);
        const float index = sy::cutoffIndexForKnob(int(knob)) + sy::envSemitones(int(amt), level);
        const float r = sy::stageR(FilterType::Lp24, index);
        // The engine default: 2^(8 amount level) octaves.
        const float rDefault = sy::cutoffR(sy::cutoffIndexForKnob(int(knob)) + 96.0f * amt / 127.0f * level);
        if (want >= 1.99f - 1e-3f) {
            sat = std::fmax(sat, std::fabs(r / 1.99 - 1.0));
            satUnguarded = std::fmax(satUnguarded, std::fabs(unguardedR(index) / 1.99 - 1.0));
        } else {
            env = std::fmax(env, std::fabs(r / want - 1.0));
            envDefault = std::fmax(envDefault, std::fabs(rDefault / want - 1.0));
        }
    }
    std::printf("    env rows: worst %.3g relative below the clip, %.3g at it\n", env, sat);
    check(env < 5e-3, "ENV AMT x level (8 rows below the clip): R within 0.5 %");
    check(sat < 1e-3, "rows at the clip (2 rows, index 152 and 183): R = 1.99 within 1e-3");
    check(envDefault >= 5e-3, "calibrated: the engine default 2^(8 amount level) fails");
    check(satUnguarded >= 1e-3, "calibrated: the law without the guard at fc = F fails the clip rows");
    double link = 0, linkNoVel = 0;
    for (int i = 0; i < g::kOracleLinkRows; ++i) {
        const int amt = int(f(g::kOracleLink[5 * i]));
        const bool on = f(g::kOracleLink[5 * i + 1]) != 0.0f;
        const int key = int(f(g::kOracleLink[5 * i + 2]));
        const float chain = f(g::kOracleLink[5 * i + 3]), want = f(g::kOracleLink[5 * i + 4]);
        link = std::fmax(link, std::fabs(sy::envSemitones(amt, chain * sy::velocityFactor(key, on)) - want));
        linkNoVel = std::fmax(linkNoVel, std::fabs(sy::envSemitones(amt, chain) - want));
    }
    std::printf("    level link: worst %.3g semitone\n", link);
    check(link < 0.05, "ENV AMT x chain x velocity factor (20 rows, 2 programs): semitones within 0.05 of the oracle peak");
    check(linkNoVel >= 0.05, "calibrated: the velocity factor left out fails");
    double rl = 0, rlSwapped = 0;
    for (int i = 0; i < g::kOracleRLawRows; ++i) {
        const bool ladder = f(g::kOracleRLaw[4 * i]) != 0.0f;
        const float index = f(g::kOracleRLaw[4 * i + 1]) + f(g::kOracleRLaw[4 * i + 2]), want = f(g::kOracleRLaw[4 * i + 3]);
        rl = std::fmax(rl, std::fabs(sy::stageR(ladder ? FilterType::Ladder : FilterType::Lp12, index) / want - 1.0));
        rlSwapped = std::fmax(rlSwapped, std::fabs(sy::stageR(ladder ? FilterType::Lp12 : FilterType::Ladder, index) / want - 1.0));
    }
    check(rl < 6e-3, "stage law, ladder ramp and LP12 exponential, key offset included (12 rows): R within 0.6 %");
    check(rlSwapped >= 6e-3, "calibrated: the two laws swapped fail");
    double m0 = 0, m0Bad = 0;
    for (int i = 0; i < g::kOracleM0Rows; ++i) {
        const float in = f(g::kOracleM0[2 * i]), want = f(g::kOracleM0[2 * i + 1]);
        m0 = std::fmax(m0, std::fabs(sy::kbdTrackSemitones(3, 60 + int(in)) - want));
        m0Bad = std::fmax(m0Bad, std::fabs(sy::kbdTrackSemitones(2, 60 + int(in)) - want));
    }
    check(m0 < 0.01, "key offset adds 1:1 to the index (6 rows): KBD TRK 1 within 0.01 semitone");
    check(m0Bad >= 0.01, "calibrated: KBD TRK 2/3 fails");
    // synth-cutoff-voice-law.md s2: knob 52, KBD TRK 1, notes 36 / 60 / 84 read R 0.002540 /
    // 0.010179 / 0.04074 (VERIFIED run). The ratios hold the slope; this run's base sits 1.4 %
    // off the CSV base rows, so the ratio, not R, is what it measures.
    const double want[2] = {0.010179 / 0.002540, 0.04074 / 0.010179};
    double slope = 0, slopeBad = 0;
    for (int k = 0; k < 2; ++k) {
        const auto ratio = [&](int trk) {
            const float lo = sy::stageR(FilterType::Lp24, 52.0f + sy::kbdTrackSemitones(trk, 36 + 24 * k));
            const float hi = sy::stageR(FilterType::Lp24, 52.0f + sy::kbdTrackSemitones(trk, 60 + 24 * k));
            return double(hi) / double(lo);
        };
        slope = std::fmax(slope, std::fabs(ratio(3) / want[k] - 1.0));
        slopeBad = std::fmax(slopeBad, std::fabs(ratio(2) / want[k] - 1.0));
    }
    check(slope < 6e-3, "KBD TRK 1 over two octaves of note: the R ratios of the oracle run within 0.6 %");
    check(slopeBad >= 6e-3, "calibrated: KBD TRK 2/3 fails");
}

// --- Filter envelope and the per-call index --------------------------------------------------

// nd-matrix-1's chain. Its row at DECAY 127 takes nd-matrix-1's record, index 64 toward 0.5, in place of
// adr.h's, which holds; no other row gets to where its decay ends. `bad` 1 reads row 0's attack one
// index off, 2 its decay.
Words fenvRun(int bad = 0) {
    Words out;
    for (int r = 0; r < g::kFenvRows; ++r) {
        const std::uint32_t* k = g::kFenvKnobs + 4 * r;
        sy::FilterAdr env;
        env.noteOn(int(k[0]), int(k[1]), int(k[2]));
        if (k[1] >= 127) env.rec[1] = {sy::decayCoeff(64), 0.0f, 0.5f};
        if (bad == 1 && r == 0) env.rec[0].b = sy::adr_tables::kAttackB[sy::rateIndexForKnob(int(k[0])) + 1 + 64];
        if (bad == 2 && r == 0) env.rec[1].a = sy::decayCoeff(sy::rateIndexForKnob(int(k[1])) + 1);
        for (int p = 0; p < g::kFenvPasses; ++p) out.push_back(w(env.pass(p < int(k[3]))));
    }
    return out;
}

// The index sum of a composition row; `trkScale` rescales KBD TRK (the calibration).
float mixR(int row, float trkScale = 1.0f) {
    const std::uint32_t* m = g::kMix + 7 * row;
    const float level = f(m[2]) * sy::velocityFactor(int(m[3]), m[4] != 0);
    const float index = sy::cutoffIndexForKnob(int(m[0])) + trkScale * sy::kbdTrackSemitones(int(m[5]), int(m[6])) +
                        sy::envSemitones(int(m[1]), level);
    return sy::stageR(FilterType::Lp24, index);
}

void testEnvelope() {
    std::printf("Filter envelope (the amp chain's step, unscaled attack) and the per-call index\n");
    check(differing(fenvRun(), g::kFenvLevel) == 0, "filter chain from knobs word-identical (4 rows x 4000 passes)");
    check(differing(fenvRun(1), g::kFenvLevel) > 0, "calibrated: the attack table read one index off differs");
    check(differing(fenvRun(2), g::kFenvLevel) > 0, "calibrated: the decay table read one index off differs");
    double mix = 0, mixBad = 0;
    for (int r = 0; r < g::kMixRows; ++r) {
        const double want = f(g::kMixRHz[r]);
        mix = std::fmax(mix, std::fabs(mixR(r) / want - 1.0));
        mixBad = std::fmax(mixBad, std::fabs(mixR(r, 0.75f) / want - 1.0));
    }
    std::printf("    index sum against nd-matrix-1's Hz composition: worst %.3g relative\n", mix);
    check(mix < 1e-5, "CUTOFF + KBD TRK + ENV AMT x level x F as an index sum: R within 1e-5 of nd-matrix-1's Hz product (10 rows)");
    check(mixBad >= 1e-5, "calibrated: KBD TRK at 3/4 of its slope fails");
}

// Eight voices in registers (lanes.h): each lane's words are the float stage's.
void testLanesOnce() {
    // the shaper over a fine grid, the ties of the rounding, and the edges
    std::vector<float> xs;
    for (int i = -240000; i <= 240000; ++i) xs.push_back(float(i) * 5e-6f);
    for (int m = -3000; m < 3000; ++m) xs.push_back(float(2 * m + 1) / 4294967296.0f);   // halfway between words
    for (float e : {0.0f, -0.0f, 1.0f, -1.0f, 0.99999994f, -0.99999994f, 1e-40f, -1e-40f, 1e30f, -1e30f,
                    std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                    std::numeric_limits<float>::quiet_NaN()})
        xs.push_back(e);
    constexpr int W = sy::FV::kWidth;
    while (xs.size() % W) xs.push_back(0.5f);
    int off = 0, ties = 0;
    for (std::size_t i = 0; i < xs.size(); i += W) {
        const sy::FV y = sy::filter_detail::shaper(sy::FV::load(&xs[i]));
        for (int k = 0; k < W; ++k) {
            off += w(y.lane(k)) != w(sy::filter_detail::shaper(xs[i + std::size_t(k)]));
            const double v = double(xs[i + std::size_t(k)]) * 2147483648.0;
            ties += std::isfinite(v) && std::fabs(v) < 1e9 && sy::filter_detail::fix31(xs[i + std::size_t(k)]) != std::trunc(v);
        }
    }
    std::printf("    shaper: %d of %zu words off; %d inputs where rounding is not truncation\n", off, xs.size(), ties);
    check(off == 0, "the shaper on every lane is the float shaper, word for word (ties, saturation and NaN included)");
    check(ties > 0, "calibrated: the grid holds inputs a truncating conversion would get wrong");

    // every type: each lane a different voice, against one float stage per lane, an inf input included
    std::uint32_t seed = 12345;
    const auto noise = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(int(seed >> 8) - (1 << 23)) / float(1 << 23);
    };
    int typesOff = 0, swapped = 0;
    for (int type = 0; type < 6; ++type) {
        const auto ft = FilterType(type);
        sy::FilterT<sy::FV> lanes;
        sy::Filter one[W];
        for (int call = 0; call < 3000; ++call) {
            sy::FilterCoefs co[W];
            float x[W][4];
            for (int k = 0; k < W; ++k) {
                const float index = 40.0f + 12.0f * float(k) + 20.0f * noise();
                co[k] = sy::FilterCoefs::make(ft, sy::stageR(ft, index), sy::TablePos::fromValue(64.0f + 63.0f * noise()));
                for (int i = 0; i < 4; ++i) x[k][i] = call == 1500 && k == 2 && i == 1 ? std::numeric_limits<float>::infinity() : noise();
            }
            sy::FV v[4];
            for (int i = 0; i < 4; ++i) v[i] = sy::FV::from([&](int k) { return x[k][i]; });
            lanes.process(v, sy::FilterCoefsV::pack(co, ft));
            for (int k = 0; k < W; ++k) {
                one[k].process(x[k], co[k]);
                for (int i = 0; i < 4; ++i) {
                    typesOff += w(v[i].lane(k)) != w(x[k][i]);
                    swapped += w(v[i].lane(k)) != w(x[W - 1 - k][i]);
                }
            }
        }
    }
    std::printf("    filters: %d of %d words off over the six types\n", typesOff, 6 * 3000 * 4 * W);
    check(typesOff == 0, "every filter type on its lanes is one float stage per lane, word for word");
    check(swapped > 0, "calibrated: the lanes read in the wrong order differ");

    // the register model's two roundings on their edges, four doubles at a time
    {
        namespace ad = sy::adr_detail;
        namespace al = sy::adr_lanes_detail;
        const auto bitsOf = [](double d) { return std::bit_cast<std::uint64_t>(d); };
        const auto fromBits = [](std::uint64_t u) { return std::bit_cast<double>(u); };
        std::vector<double> ds;
        for (double base : {0.7, 1.0, 0.000123, 1.5e-38, 1.1754943508222875e-38, -0.3})
            for (std::uint64_t low : {0ull, 1ull, (1ull << 20) - 1, 1ull << 20, (1ull << 20) + 1, (1ull << 21) - 1,
                                      (1ull << 20) | (1ull << 21), 1ull << 28, (1ull << 29) - 1})
                ds.push_back(fromBits((bitsOf(base) & ~((1ull << 22) - 1)) | low));   // ties, odd and even kept bits
        for (double e : {0.0, -0.0, 1e-300, -1e-300, std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
            ds.push_back(e);
        while (ds.size() % 4) ds.push_back(0.5);
        int roundOff = 0, storeOff = 0, exactTies = 0;
        for (std::size_t i = 0; i < ds.size(); i += 4) {
            alignas(32) double r[4];
            alignas(16) float s[4];
            _mm256_store_pd(r, al::round32(_mm256_loadu_pd(&ds[i])));
            _mm_store_ps(s, al::storeF32(_mm256_loadu_pd(&ds[i])));
            for (int k = 0; k < 4; ++k) {
                const double x = ds[i + std::size_t(k)];
                roundOff += bitsOf(r[k]) != bitsOf(ad::round32(x));
                storeOff += w(s[k]) != w(ad::storeF32(x));
                exactTies += (bitsOf(x) & ((1ull << 21) - 1)) == (1ull << 20);
            }
        }
        std::printf("    round32 / storeF32 edges: %d and %d of %zu words off (%d exact ties)\n", roundOff, storeOff,
                    ds.size(), exactTies);
        check(roundOff == 0 && storeOff == 0,
              "the lanes' round32 and storeF32 are adr.h's on ties, the 2^-126 flush, -0, NaN and inf");
        check(exactTies > 0, "calibrated: the inputs hold exact ties, where nearest-even decides");
    }

    // the ladder's rebuild on eight lanes (setLadderLanes) against FilterCoefs::make and set(),
    // every word of the struct, on lanes that rebuild and lanes that keep their words
    {
        std::vector<float> idx;
        for (int i = 0; i < 4000; ++i) idx.push_back(-60.0f + 0.0753f * float(i));   // past both clips
        for (int i = -64; i <= 64; ++i) idx.push_back(52.0f + std::ldexp(float(i), -18));  // the finest grid
        for (float e : {0.0f, -0.0f, 52.0f, 1e-30f, 1e30f, -1e30f, 158.0f, 200.0f, std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
            idx.push_back(e);
        while (idx.size() % W) idx.push_back(70.0f);
        int ladOff = 0, ladSwapped = 0, keptOff = 0;
        for (float res : {0.0f, 0.3f, 1.0f}) {
            const sy::FilterRes fres = sy::FilterRes::make(FilterType::Ladder, sy::TablePos::fromValue(res));
            for (std::size_t i = 0; i < idx.size(); i += W) {
                sy::FilterCoefsLanes got, want, swappedLanes;
                alignas(32) float mask[W];
                for (int k = 0; k < W; ++k) {
                    // every lane starts on another type's words, as a voice switched to the ladder
                    const sy::FilterCoefs old = sy::FilterCoefs::make(FilterType::LpHp, 0.1f * float(k), sy::TablePos::fromValue(0.5f));
                    got.set(k, old), want.set(k, old), swappedLanes.set(k, old);
                    mask[k] = (i / W + std::size_t(k)) % 3 != 0 ? -1.0f : 0.0f;   // a sign bit: rebuild
                }
                sy::setLadderLanes(got, _mm256_load_ps(mask), sy::FV::load(&idx[i]), fres);
                for (int k = 0; k < W; ++k) {
                    if (mask[k] == 0.0f) continue;
                    const auto make = [&](float index) { return sy::FilterCoefs::make(sy::stageR(FilterType::Ladder, index), fres); };
                    want.set(k, make(idx[i + std::size_t(k)]));
                    swappedLanes.set(k, make(idx[i + std::size_t(W - 1 - k)]));
                }
                for (int word = 0; word < sy::FilterCoefsLanes::kWords; ++word)
                    for (int k = 0; k < W; ++k) {
                        ladOff += w(got.w[word][k]) != w(want.w[word][k]);
                        ladSwapped += w(got.w[word][k]) != w(swappedLanes.w[word][k]);
                        keptOff += mask[k] == 0.0f && w(got.w[word][k]) != w(want.w[word][k]);
                    }
            }
        }
        std::printf("    ladder rebuild: %d of %zu words off (%d on kept lanes)\n", ladOff,
                    3 * idx.size() * std::size_t(sy::FilterCoefsLanes::kWords), keptOff);
        check(ladOff == 0, "setLadderLanes is FilterCoefs::make and set() on its lanes, every word, the edges included");
        check(ladSwapped > 0, "calibrated: the indices read in the wrong lane order differ");
    }

    // both envelopes: each lane its own knobs and gate, against the scalar chain
    int envOff = 0, late = 0;
    sy::AdrLanes ampLanes, envLanes;
    sy::AmpAdr amp[W], late1[W];
    sy::FilterAdr env[W];
    int offAt[W];
    for (int k = 0; k < W; ++k) {
        const int attack = 16 * k, decay = 127 - 15 * k, release = 9 * k + 3;
        amp[k].noteOn(attack, decay, release);
        late1[k] = amp[k];
        env[k].noteOn(release, attack, decay);
        ampLanes.start(k, amp[k].rec);
        envLanes.start(k, env[k].rec);
        offAt[k] = 200 + 300 * k;
    }
    for (int pass = 0; pass < 4000; ++pass) {
        bool gate[W], lateGate[W];
        for (int k = 0; k < W; ++k) {
            gate[k] = pass < offAt[k];
            lateGate[k] = pass < offAt[k] + 1;
        }
        const sy::FV a = ampLanes.pass(gate), e = envLanes.pass(gate);
        for (int k = 0; k < W; ++k) {
            const float want = amp[k].pass(gate[k]);
            envOff += (w(a.lane(k)) != w(want)) + (w(e.lane(k)) != w(env[k].pass(gate[k])));
            late += w(a.lane(k)) != w(late1[k].pass(lateGate[k]));
        }
    }
    std::printf("    envelopes: %d of %d levels off; the gate one pass late: %d\n", envOff, 2 * 4000 * W, late);
    check(envOff == 0, "both ADR chains on their lanes are the scalar chains, word for word");
    check(late > 0, "calibrated: a release one pass late differs");
}

// Run once in the default mode, and once with denormals flushed (FTZ / DAZ), the mode the
// plugin's audio thread runs in (ScopedNoDenormals): lanes and scalar agree in both.
void testLanes() {
    const unsigned csr = _mm_getcsr();
    std::printf("Lanes (eight voices per register), default mode\n");
    testLanesOnce();
    golden::flushDenormals();
    std::printf("Lanes, denormals flushed (FTZ / DAZ)\n");
    testLanesOnce();
    _mm_setcsr(csr);
}

}  // namespace

int main() {
    testTables();
    testSections();
    testLadder();
    testStage3();
    testLaws();
    testKnobLaws();
    testOracle();
    testEnvelope();
    testLanes();
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
