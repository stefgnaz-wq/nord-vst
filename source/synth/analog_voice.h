#pragma once
// ANALOG voices, eight at a time, as the firmware's strip runs each on 4 stage
// samples per call (analog-port tickets 03 to 06): the oscillator of the
// panel's wave (oscillator.h), the filter of the panel's type (filter.h), and
// the amp ADR level of that call (adr.h, one step per call: the F / 2
// cadence), applied to its 4 samples (ASSUMED: one level per call), times the
// amp velocity gain of the note's key byte (adr.h ampVelocityGain, ticket 11, at
// the amp envelope's VELOCITY setting, ticket 15). In ANALOG that product is the
// DRIVE block's V, before its shaper (drive.h, ticket 20: the firmware's order,
// filter, V, the shaper, A), in ANALOG and in SAMPLES (VERIFIED by run on the
// voice core, tools/ns4_samples_drive_oracle.py). FILTER ON off bypasses the filter,
// its envelope still stepping and its state held, turned on again resuming from
// it (ASSUMED: nd-matrix-1's engine, render.rs; the firmware's kFltEnable 0
// installs the null stage, drive.h).
//
// The oscillator envelope (osc_env.h, ticket 06) steps once a call too, before
// the oscillator: its level (times the velocity factor with VELOCITY on) moves
// that call's shape word by oscEnvWord x level, or, with ENV TO PITCH, its
// pitch by oscEnvPitchSemitones. ASSUMED: the moved shape word is clipped to
// 0..1, as the firmware's pass block clips the wave position (0x24D24C, the
// clip's bounds not traced); the semitones scale the note's phase increment
// by 2^(st / 12), as noteDt builds it.
//
// Each lane of the group's registers is one voice (lanes.h): the oscillator,
// the filter and both envelopes (adr_lanes.h) run on the eight at once, and
// give each voice the words the float stages give it. What stays scalar per
// voice is the filter's cutoff, which each voice rebuilds every call in the
// firmware's index-sum form: the FREQ knob's index, plus KBD TRK
// for its note, plus ENV AMT times its filter envelope's level of that call
// (times the velocity factor when VEL is on). The coefficients follow from
// that index, each call (FilterCoefs::make), kept per lane in register form
// (FilterCoefsLanes) and reloaded only when one moved.
//
// The stage rate is a parameter, so one voice code serves 2F (ANALOG) and F
// (SAMPLES, synth-analog ticket 06, analog-port ticket 11). A SAMPLES lane's
// oscillator is its stroke (nsmp::Playback: zone, pitch, Hermite, loop), read
// per lane, scalar, divided by kFullScale; the filter, its cutoff index and
// both envelopes are the same code as ANALOG's. What the rate changes, and
// nothing else:
// - a pass is 2 frames of F, so a call of 4 samples at F holds two passes: the
//   envelopes step twice a call, each level (and each coefficient build) on
//   its 2 samples, so the envelopes keep the F / 2 cadence of their tables;
// - the cutoff index is raised kAtFSemitones: the 2F law's coefficients of
//   index i + 12 are, at F, the corner the law gives index i at 2F (exact for
//   the tangent law; the ladder's ramp runs 1.015 rows a semitone, so its
//   corner lands within 1.5 % of an octave there). ASSUMED: no firmware runs
//   the strip filter at F; nd-matrix-1 builds R = tan(pi fc / fs) at the rate
//   it runs, which is this for the tangent types;
// - the DRIVE block shapes at F what the firmware shapes at 2F: the same curve on each frame, but
//   its harmonics past F / 2 fold (docs/synth-spec.md has the sizes);
// - the gain de-zipper after the sum is at F in both modes (the section's).
// A stereo stroke's right channel runs through its own filter state on the
// same coefficients, as nd-matrix-1's shared voice does.
//
// Stereo (analog-port ticket 17): the firmware's lane x is the left channel, lane y the
// right, at unity (INFERRED: the stage writes lane x to the even words of the voice record,
// lane y to the odd ones, nd-matrix-1 synth-wave-models.md; the path from there to the DAC is
// not traced). At UNISON 1..3 lane y runs through filterRight on the shared coefficients (the
// firmware's filter is per lane on one cutoff word, VERIFIED there), the amp's one gain on both
// (ASSUMED: where the amp multiplies is not traced). At UNISON 0 lane y's words mirror lane x's,
// so the right channel is lane x's (the section copies it; a voice copies it only for a lane
// switch). OSC TYPE W2 has two lanes at every UNISON (OscSettings::stereo). The lane
// switch is the key word's two low bits (nd-matrix-1 arp-pan-lanes.md, D175,
// VERIFIED run): 0x02 left only, 0x01 right only, 0x03 both, at unity; the arpeggiator's step
// pan sets it.
//
// The amp envelope's SUSTAIN (ticket 24, the user's choice, 2026-12-09): a note whose SUSTAIN is
// set runs the Wave 2's ADSR (w2_env.h AdsrEnv, VERIFIED against the Wave 2 oracle) on its lane in
// place of the Stage 4's ADR, whose decay falls to silence; OFF keeps the Stage 4's. The ADSR steps
// where the ADR does, once a pass (VERIFIED: the Wave 2 has F / 2 passes a second too,
// wave2-firmware.md 2.2.79), and its gain (the level clipped to 1) stands for the ADR's level. Its
// key off comes before its step, as the oracle's. SUSTAIN moved reaches held notes, through the ADSR's smoothing (setSustain); the
// other knobs are taken at the note on, as the ADR's. A note starts from the level the ADR's
// would (0, or MONO's sounding level). The core smooths a slot's sustain on every pass, sounding or
// not, so a note from rest finds it settled: here a lane steps only while it sounds, and such a note
// takes it at its word (a lane's first note, and one after SUSTAIN moved, fell to the old value and
// rose to the new one over 0.1 s, until 2026-12-16). NOT PORTED there: the
// Wave 2's modulation terms, which are not read. The Stage 4's VELOCITY gain (ampVelocityGain) still multiplies the ADSR's (ASSUMED). The filter
// envelope's SUSTAIN does the same with the Wave 2's second envelope, whose attack stops at 1.

#include "nsmp/player.hpp"
#include "synth/adr.h"
#include "synth/adr_lanes.h"
#include "synth/drive.h"
#include "synth/filter.h"
#include "synth/glide_words.h"
#include "synth/lanes.h"
#include "synth/osc_env.h"
#include "synth/oscillator.h"
#include "synth/w2_bank0.h"
#include "synth/w2_control.h"
#include "synth/w2_env.h"
#include "synth/w2_osc.h"
#include "synth/w2_pitch.h"
#include "synth/w2_sample_filter_lanes.h"

#include "simd.h"
#include "cr_math.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace nordvst::synth {

// An envelope's knobs, as the firmware's 0..127 bytes.
struct AdrBytes {
    int attack = 0;
    int decay = 64;
    int release = 25;
};

// The filter knobs every voice shares, in the firmware's units.
struct FilterSettings {
    float baseIndex = 127.0f;   // cutoffIndexForKnob(FREQ)
    FilterRes res;              // the type, and its words of the resonance position (filter.h)
    int envAmount = 0;          // ENV AMT, 0..127
    int kbdTrack = 0;           // KBD TRK, 0..3 (Off, 1/3, 2/3, 1)
    bool velocity = false;      // VEL: the key byte scales the envelope
    bool on = true;             // FILTER ON (kFltEnable): off, the filter is bypassed
    int drive = 0;              // DRIVE 0..3 (drive.h)
    bool envInvert = false;     // INV ENV (the Wave 2's): the envelope's 1 - level in place of its level
};

// The section's moves of one call, the same for every voice (analog-port tickets 12, 13):
// GLIDE's slew rate, VIBRATO's offset this call at full depth with the delay ramp of DLY, and the
// LFO's offsets on the pitch, the cutoff index and the shape word. The firmware sums its cutoff
// index in integers (D207), so the order the floats add in here is the port's: each lane's index,
// then the LFO's (plus F's octave at F). Where the LFO's pitch joins the increment (off the DLY ramp,
// with the vibrato's) is ASSUMED: the firmware's pitch reader is not located.
// GLIDE's and DLY's fields hold for a chunk; the others move each call. The factors are with()'s:
// set the vibrato and the LFO's pitch through it only.
struct CallMods {
    float glideRate = 0.0f;      // GLIDE's, the knob's (AnalogSection::glideRate)
    float vibrato = 0.0f;        // octaves this call, times each lane's ramp (with)
    float pitch = 0.0f;          // the LFO's octaves this call, on every lane, never ramped (with)
    float factor = 1.0f;         // 2^(vibrato + pitch): a lane at its note, the vibrato at full
    double factorD = 1.0;        // the same in double, for a SAMPLES stroke
    float cutoff = 0.0f;         // the LFO's semitones on every lane's cutoff index
    float shape = 0.0f;          // the LFO's offset on the shape word (process clips the sum to 0..1)
    int delayCalls = -1;         // DLY: calls before the ramp, -1 for none (every lane at 1)
    int rampCalls = 1;           // DLY: calls of the ramp to full depth

    // These with the vibrato's and the LFO's octaves this call (the vibrato ramped by DLY, the
    // LFO's not), and their factors.
    CallMods with(float vibratoOctaves, float lfoOctaves) const {
        CallMods m = *this;
        m.vibrato = vibratoOctaves;
        m.pitch = lfoOctaves;
        m.factor = crm::exp2(vibratoOctaves + lfoOctaves);
        m.factorD = std::exp2(double(vibratoOctaves + lfoOctaves));
        return m;
    }
};

// The three envelopes' knobs a note starts with, and the amp envelope's VELOCITY 0..3
// (kAmpEnvVel, adr.h ampVelocityGain).
struct VoiceAdrs {
    AdrBytes amp, filter, osc;
    int ampVelocity = kAmpVelocityDefault;
    int ampSoftAttack = kNoSoftAttack;   // a sample's, for the note's key (adr.h attackIndex)
    int ampSustain = kSustainOff;   // SUSTAIN 0..127, the Wave 2's ADSR; kSustainOff the Stage 4's ADR
    int filterSustain = kSustainOff;  // the filter envelope's, the same
    int oscEnvMode = kOscEnvStage4;   // the osc envelope: the Stage 4's ADR, or the Wave 2's AD / AR
    bool ampFast = false;             // TRANSIENT: the Wave 2's fast attack, on its amp envelope only
    bool startFlag = false;           // the Wave 2's key-on start: at attack 0, amp from 0.9, filter from 1
    static constexpr int kSustainOff = -1;
    static constexpr int kOscEnvStage4 = 0, kOscEnvAd = 1, kOscEnvAr = 2;
};

// The Wave 2's third envelope (w2_env.h AdEnv, its mod envelope, VERIFIED against the Wave 2
// oracle) on the lanes whose note set OSC ENV MODE, over the osc ADR's levels (ticket 24, the
// user's choice, 2026-12-09). AD: the attack, then the decay to 0 whether the key is held or not;
// AR: the attack, held at 1 while the key is, the decay from the key off. The Wave 2 has one
// DEC/REL knob: AD takes the DECAY dial, AR the RELEASE dial (the plugin's choice). As the
// Wave 2's, a note starts from 0 (from 1 at ATTACK 0), MONO's retrigger included.
struct AdLanes {
    static constexpr int kWidth = FV::kWidth;
    w2::AdEnv env[kWidth];
    bool on[kWidth] = {};   // the lane's note runs env, not the ADR

    void start(int lane, const AdrBytes& knobs, int mode) {
        on[lane] = mode != VoiceAdrs::kOscEnvStage4;
        if (!on[lane]) return;
        const bool ar = mode == VoiceAdrs::kOscEnvAr;
        env[lane].set({knobs.attack, ar ? knobs.release : knobs.decay, ar});
        env[lane].noteOn();
    }
    // After `adr`'s pass into `level`: each live AD lane steps (its key off first) and its level
    // stands for the ADR's, in `adr.y` too.
    void pass(AdrLanes& adr, const bool gates[kWidth], const bool live[kWidth], float level[kWidth]) {
        for (int k = 0; k < kWidth; ++k) {
            if (!on[k] || !live[k]) continue;
            if (!gates[k]) env[k].noteOff();
            level[k] = adr.y[k] = env[k].step();
        }
    }
};

// The Wave 2's ADSR (w2_env.h) on the lanes whose note set its SUSTAIN, over an AdrLanes' levels:
// the amp envelope (its attack ceiling table) or the filter envelope (the Wave 2's second
// envelope, whose attack stops at 1; wave2-firmware.md 2.2.12 reads it as the filter's).
struct AdsrLanes {
    static constexpr int kWidth = FV::kWidth;
    w2::AdsrEnv env[kWidth];
    bool on[kWidth] = {};   // the lane's note runs env, not the ADR

    explicit AdsrLanes(bool ceilingTable) {
        for (w2::AdsrEnv& e : env) e = w2::AdsrEnv(ceilingTable);
    }
    // A note on `lane` with SUSTAIN `sustain` (kSustainOff: the ADR's), from the level `from`;
    // `fast` the fast attack (the amp envelope's TRANSIENT, wave2-port ticket 68); `startFlag`
    // VoiceAdrs::startFlag, which at attack 0 overrides `from`. A retrigger
    // continues from at most 1: `from` is the gain a lane sounds, which TRANSIENT's boost lifts
    // above its level (ASSUMED: the boosted note's level taken as 1, the Wave 2 keeps its own).
    // Only a retrigger of a note that ran the ADSR keeps the sustain where its smoothing is.
    void start(int lane, const AdrBytes& knobs, int sustain, float from, bool fast, bool startFlag, bool fromRest) {
        const bool smoothing = on[lane] && !fromRest;
        on[lane] = sustain != VoiceAdrs::kSustainOff;
        if (!on[lane]) return;
        env[lane].set({knobs.attack, knobs.decay, sustain, knobs.release, fast, startFlag});
        if (!smoothing) env[lane].settleSustain();
        env[lane].startAt(std::min(from, 1.0f));
        env[lane].noteOn();
    }
    // SUSTAIN moved: every lane whose note runs the ADSR takes it, held or not.
    void setSustain(int cc) {
        for (int k = 0; k < kWidth; ++k)
            if (on[k]) env[k].setSustain(cc);
    }
    // After `adr`'s pass into `level`: each live ADSR lane steps (its key off first, as the
    // oracle's) and its gain stands for the level, in `adr.y` too, where a MONO retrigger to the
    // ADR and a steal's level byte read it.
    void pass(AdrLanes& adr, const bool gates[kWidth], const bool live[kWidth], float level[kWidth]) {
        for (int k = 0; k < kWidth; ++k) {
            if (!on[k] || !live[k]) continue;
            if (!gates[k]) env[k].noteOff();
            env[k].step();
            level[k] = adr.y[k] = env[k].gain();
        }
    }
};

// The oscillator's knobs every voice shares.
struct OscSettings {
    int wave = 0;               // WAVEFORM SELECT: selectedWave (oscillator.h)
    const WaveBank* bank = nullptr;   // the WAVE type's available tables (AnalogSection::setWaveBank)
    const w2::WaveTableImage* w2Tables = nullptr;   // W2 WAVE TABLE's, when there (setW2Tables)
    const w2::FmBank* w2Fm = nullptr;               // W2 FM's words, when there (setW2Fm)
    float shape = 0.5f;         // OSC CTRL, the shape word 0..1
    float envSteps = 0.0f;      // the osc envelope's ENV AMT, -60..60 steps
    bool envToPitch = false;    // ENV TO PITCH: the envelope moves the pitch, not OSC CTRL
    bool envVelocity = false;   // VELOCITY: the key byte scales the envelope
    int unison = 0;             // UNISON 0..3: the variant P words of the stages that read them
    int dual = 0;               // DUAL 0..3, the Wave 2's dual mode: W2 ANALOG's saw only (w2::dualRecord)

    // The oscillator gives the right channel samples of its own: UNISON 1..3's lane y, or W2,
    // whose two lanes always run (equal unless the note has played a DUAL mode, so that DUAL back
    // to 0 on a held note does not swap one channel's filtered signal for the other's).
    bool stereo() const { return unison > 0 || typeOf(wave) == kTypeW2; }
};

// nsmp::Playback::sampleAt at four positions `at` of the samples `d`, i = trunc(at), none of
// whose reads leaves the stroke (i - 1 >= 0, i + 2 < the size): the four frames in one register, the same
// double operations per frame in sampleAt's order, rounded to float as it rounds.
inline __m128 hermite4(const nsmp::Sample* d, const std::ptrdiff_t (&i)[4], const double (&at)[4]) {
    __m256d row[4];   // frame f's y0 .. y3: the four samples from i - 1
    for (int f = 0; f < 4; ++f)
        row[f] = _mm256_cvtepi32_pd(_mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + i[f] - 1))));
    const __m256d lo01 = _mm256_unpacklo_pd(row[0], row[1]), hi01 = _mm256_unpackhi_pd(row[0], row[1]);
    const __m256d lo23 = _mm256_unpacklo_pd(row[2], row[3]), hi23 = _mm256_unpackhi_pd(row[2], row[3]);
    const __m256d y0 = _mm256_permute2f128_pd(lo01, lo23, 0x20), y1 = _mm256_permute2f128_pd(hi01, hi23, 0x20);
    const __m256d y2 = _mm256_permute2f128_pd(lo01, lo23, 0x31), y3 = _mm256_permute2f128_pd(hi01, hi23, 0x31);
    const __m256d t = _mm256_sub_pd(_mm256_loadu_pd(at),
                                    _mm256_setr_pd(double(i[0]), double(i[1]), double(i[2]), double(i[3])));
    const auto k = [](double v) { return _mm256_set1_pd(v); };
    const __m256d c0 = y1;
    const __m256d c1 = _mm256_mul_pd(k(0.5), _mm256_sub_pd(y2, y0));
    const __m256d c2 = _mm256_sub_pd(_mm256_add_pd(_mm256_sub_pd(y0, _mm256_mul_pd(k(2.5), y1)), _mm256_mul_pd(k(2.0), y2)),
                                     _mm256_mul_pd(k(0.5), y3));
    const __m256d c3 = _mm256_add_pd(_mm256_mul_pd(k(0.5), _mm256_sub_pd(y3, y0)), _mm256_mul_pd(k(1.5), _mm256_sub_pd(y1, y2)));
    const __m256d y = _mm256_add_pd(
        _mm256_mul_pd(_mm256_add_pd(_mm256_mul_pd(_mm256_add_pd(_mm256_mul_pd(c3, t), c2), t), c1), t), c0);
    return _mm256_cvtpd_ps(y);
}

// nsmp::Playback::read at the `frames` positions `at` (4 unless the stroke ended), word for
// word: where the four read no sample outside the stroke, their Hermite at once (hermite4);
// otherwise readAt frame by frame.
inline void readFrames(const nsmp::Playback& p, const double (&at)[4], int frames, float (&l)[4], float (&r)[4]) {
    const auto& ch = p.stroke->audio.channels;
    const bool stereo = ch.size() > 1;
    const auto n = std::ptrdiff_t(stereo ? std::min(ch[0].size(), ch[1].size()) : ch[0].size());
    std::ptrdiff_t i[4] = {};
    bool inside = frames == 4;
    for (int f = 0; f < frames; ++f) {
        i[f] = std::ptrdiff_t(at[f]);
        inside = inside && i[f] - 1 >= 0 && i[f] + 2 < n;
    }
    if (!inside) {
        for (int f = 0; f < frames; ++f) p.readAt(at[f], l[f], r[f]);
        return;
    }
    _mm_storeu_ps(l, hermite4(ch[0].data(), i, at));
    _mm_storeu_ps(r, stereo ? hermite4(ch[1].data(), i, at) : _mm_loadu_ps(l));
}

// The key word's lane switch (the header): its two low bits.
inline constexpr unsigned kLaneRight = 0x01, kLaneLeft = 0x02, kLanesBoth = 0x03;

struct AnalogVoices {
    static constexpr int kLanes = FV::kWidth;
    // A released voice below this level stops (engine, ASSUMED).
    static constexpr float kIdle = 1e-5f;

    bool active[kLanes] = {};   // a voice sounds on the lane
    bool gate[kLanes] = {};     // its key (or the pedal) holds it

    OscillatorT<FV> osc;
    // OSC TYPE W2 (wave2-port ticket 88): each lane's Wave 2 oscillator (processW2), one instance
    // a voice as ported for channel 0 (ticket 86)
    w2::Oscillator w2Osc[kLanes];
    // and its control block, OSC CTRL's shape word (ticket 93): stepped every call on every lane, kept
    // across notes, as the firmware's runs every pass from the boot
    w2::Control w2Control[kLanes];
    // and the third envelope's amount stage, its envelope term (ticket 95), the same, from the state
    // the boot's passes leave (its smoothed amount settled at 0: a group's first note comes long
    // after the Wave 2's boot, not on it)
    struct BootedAmount : w2::EnvAmount {
        BootedAmount() : w2::EnvAmount(false, 0.0f) {}
    };
    BootedAmount w2EnvAmount[kLanes];
    w2::OscWords w2Words;    // the selected W2 wave's words (processW2), decoded for w2WordsWave
    int w2WordsWave = -1;
    FilterT<FV> filter;
    FV dt;                      // the note's phase increment, before GLIDE and ENV TO PITCH
    double keyShift[kLanes] = {};  // and the semitones it holds above the key (retarget)
    AdrLanes amp;
    AdsrLanes ampAdsr{true};                // the Wave 2's amp envelope, on a lane whose note set SUSTAIN
    AdrLanes filterEnv;
    AdsrLanes filterAdsr{false};            // and its filter envelope
    AdrLanes oscEnv;
    AdLanes oscAd;                          // the Wave 2's mod envelope, on a lane whose note set OSC ENV MODE
    int note[kLanes] = {};
    float velocity[kLanes] = {};            // velocityFactor of the key byte, VEL on
    alignas(32) float ampVelocity[kLanes] = {};   // ampVelocityGain of the key byte (adr.h)
    // Each lane's gain on the left and on the right channel (setLanes)
    float leftGain[kLanes] = {1, 1, 1, 1, 1, 1, 1, 1};
    float rightGain[kLanes] = {1, 1, 1, 1, 1, 1, 1, 1};
    static_assert(kLanes == 8);
    FilterCoefsLanes coefs;                 // the last call's, per lane
    FilterCoefsV packed;                    // their registers, for packed.type
    bool loaded = false;                    // packed holds them
    std::uint32_t lastIndex[kLanes] = {};   // the index word they were built from
    bool built[kLanes] = {};                // false until a lane's first call
    FilterRes lastRes;                      // and the resonance's words
    // SAMPLES only: each lane's stroke, and the right channel of a stereo one through its own
    // filter state
    nsmp::Playback play[kLanes];
    alignas(32) float sampleLevel[kLanes] = {};   // and its level (nsmp::Instrument::levelOf)
    double pitch[kLanes] = {};   // each stroke's pitch ratio this call, 1 at its start
    // and its Wave 2 sample filter (startSampleFilter), run on the lanes whose note enabled it
    SampleFilterLanes sampleFilter;
    // GLIDE: each lane's pitch from its note's, in octaves, slewed to 0 (slew()); 0 at a start
    float glide[kLanes] = {};
    float glideSpan[kLanes] = {};   // what the knob's rate multiplies (glideFrom)
    int age[kLanes] = {};   // calls since the lane's note started (VIBRATO's DLY), not a LEGATO note's
    // The right channel's filter state: a stereo stroke's, or lane y's at UNISON 1..3
    FilterT<FV> filterRight;
    bool rightOwn = false;   // the last ANALOG call ran lane y through filterRight
    // Each lane's DRIVE curve (driveCurveBase), latched at its note's first pass (the
    // note-on: the settings hold over a render); kUnlatched from its start until then
    static constexpr std::int32_t kUnlatched = -1;
    std::int32_t driveBase[kLanes] = {
        drive_detail::kCenter, drive_detail::kCenter, drive_detail::kCenter, drive_detail::kCenter,
        drive_detail::kCenter, drive_detail::kCenter, drive_detail::kCenter, drive_detail::kCenter};

    // At F the cutoff index is raised an octave (the header).
    static constexpr float kAtFSemitones = 12.0f;

    // The phase increment of `note` (fractional: a tune) at `stageRate`: f / rate.
    static float noteDt(double note, double stageRate) {
        return float(440.0 * std::exp2((note - 69) / 12.0) / stageRate);
    }

    // A new note on `lane`: its stages from rest, both envelopes from their
    // knobs and the key byte (the section passes keyByteOf of the velocity), by the scalar laws.
    // The filter starts from rest unless `fromRest` is false (MONO's new note on its voice keeps
    // the filter state, as nd-matrix-1's slot does: ASSUMED). `shift` semitones (OCTAVE SHIFT's and
    // the tune's) move the pitch, not the key tracking (nd-matrix-1: the frequency, not v.note).
    void start(int lane, int key, int keyByte, const VoiceAdrs& adr, double stageRate, bool fromRest = true,
               double shift = 0.0) {
        startStages(lane, key, keyByte, adr, fromRest);
        osc.startLane(lane);
        // channel 0's boot: phases 0, the Saw routine, the boot's record (w2_osc.h; ticket 86).
        // ASSUMED: a note starts there; the firmware keeps a channel's phases across notes (its
        // key-on reset flags are off on the boot record)
        // Its key on binds the voice's table (nothing the Saw reads).
        w2Osc[lane] = w2::Oscillator{};
        // The key on reads the wave's flags and offsets (an FM wave's phases start at its offsets,
        // ticket 96): the words of the wave decoded last (processW2 decodes a new one at its call).
        w2Words.applyTo(w2Osc[lane]);
        w2Osc[lane].noteOn();
        retarget(lane, key, stageRate, shift);
    }

    // `lane`'s slot is stolen: its amp level runs to 0 on the steal's record, its pitch its own and
    // its filter envelope released (VERIFIED run; the oscillator envelope's release ASSUMED). ASSUMED
    // too: a lane on the Wave 2's amp envelope leaves it, from a level of at most 1 (TRANSIENT's boost
    // is above). Returns the passes to 0.
    int fade(int lane) {
        gate[lane] = false;
        ampAdsr.on[lane] = false;
        return amp.steal(lane);
    }

    // SUSTAIN moved (kSustainOff: not set, nothing moves).
    void setSustain(int amp, int filter) {
        if (amp != VoiceAdrs::kSustainOff) ampAdsr.setSustain(amp);
        if (filter != VoiceAdrs::kSustainOff) filterAdsr.setSustain(filter);
    }

    // `lane`'s note sounds on the channels of `lanes` (kLaneLeft, kLaneRight, kLanesBoth: the
    // key word's switch), at `left` and `right` (a SAMPLES UNISON voice's gains, else unity).
    void setLanes(int lane, unsigned lanes, float left = 1.0f, float right = 1.0f) {
        leftGain[lane] = (lanes & kLaneLeft) != 0 ? left : 0.0f;
        rightGain[lane] = (lanes & kLaneRight) != 0 ? right : 0.0f;
    }

    // A live lane's gains are not both unity (setLanes).
    bool panned() const {
        for (int k = 0; k < kLanes; ++k)
            if (active[k] && (leftGain[k] != 1.0f || rightGain[k] != 1.0f)) return true;
        return false;
    }

    // A SAMPLES note on `lane` at F: the stroke `stroke`, at `level`, in place of the oscillator, the
    // rest as start(). The key `key` sets the cutoff's key tracking.
    void startSample(int lane, int key, int keyByte, const VoiceAdrs& adr, const nsmp::Playback& stroke,
                     float level, bool fromRest = true) {
        startStages(lane, key, keyByte, adr, fromRest);
        play[lane] = stroke;
        sampleLevel[lane] = level;
        pitch[lane] = 1.0;
    }

    // SAMPLES: `lane`'s sample filter for the key word's note `key` and velocity `velocity` (the
    // Wave 2's key on, w2_sample_filter.h); a type of -1 (ENABLE off) leaves the reads as they are, so processSamples
    // does not run it.
    void startSampleFilter(int lane, const w2::SampleFilterWords& words, int key, int velocity) {
        sampleFilter.start(lane, words, key, velocity);
    }

    // `lane` plays `key` at `stageRate`, `shift` semitones up: its key tracking, FM's position
    // word and its increment. start()'s pitch, and LEGATO's on a sounding lane, whose stages,
    // phases and envelopes go on.
    void retarget(int lane, int key, double stageRate, double shift = 0.0) {
        note[lane] = key;
        keyShift[lane] = shift;
        osc.setNote(lane, float(key + shift));
        dt.setLane(lane, noteDt(key + shift, stageRate));
    }

    // LEGATO in SAMPLES: `lane`'s stroke goes on at `increment` (the new key's, from the same
    // zone), its key tracking on `key`.
    void retargetSample(int lane, int key, double increment) {
        note[lane] = key;
        play[lane].increment = increment;
    }

    // GLIDE, on ORG core 2 (pc 0x1209DE..0x120A23; VERIFIED, SHARC run: tools/ns4_glide_oracle.py). Its step
    // a pass is the knob's rate times a span taken once, from where it starts: so the rate holds all along
    // it, and a longer glide is faster, though it takes longer. The span of one from `from` octaves off:
    static float glideSpanOf(float from) {
        constexpr float kShare = float(glide_words::kShare) / 2147483648.0f;   // strip word 52, 0.03
        constexpr float kOctave = 24.0f / 256.0f;                             // an octave of its pitch word
        return kShare * std::abs(from) + (0.5f - kShare) / 128.0f / kOctave;
    }
    // and one `g` octaves off, `passes` passes of `perPass` later.
    static float glided(float g, float perPass, int passes) {
        for (int p = 0; p < passes && g != 0.0f; ++p)
            g = g > perPass ? g - perPass : g < -perPass ? g + perPass : 0.0f;
        return g;
    }
    void glideFrom(int lane, float from) {
        glide[lane] = from;
        glideSpan[lane] = glideSpanOf(from);
    }

    // `passes` passes of every lane's glide to its note. True when a lane is still off its note after them.
    bool slew(float rate, int passes) {
        bool off = false;
        for (int k = 0; k < kLanes; ++k) {
            glide[k] = glided(glide[k], rate * glideSpan[k], passes);
            off = off || glide[k] != 0.0f;
        }
        return off;
    }

    // One call: every lane's 4 samples into `out`, a lane to a row (the register transposed,
    // out[k] is lane k's call), and the lanes that sounded (add() sums those, in lane order); 0
    // when none was active. A released lane below kIdle stops. With `right`, the left channel
    // into `out` and the right one into `right` (process).
    unsigned renderLanes(float out[kLanes][4], const FilterSettings& f, const OscSettings& o, const CallMods& m,
                         float (*right)[4] = nullptr) {
        const unsigned sounded = liveMask();
        if (sounded == 0) return 0;
        FV s[4], r[4];
        alignas(32) float level[kLanes];
        process(s, gate, active, f, o, level, m, right != nullptr ? r : nullptr);
        transpose(s, out);
        if (right != nullptr) transpose(r, right);
        retire(level, 0);
        return sounded;
    }

    // renderLanes for SAMPLES lanes at F: 4 frames of each, the left channel into `left`, and
    // with `stereo` (a stereo stroke) or `both` the right one into `right` (a mono instrument's
    // right is its left), each lane at its switch (setLanes) then. A lane stops below kIdle once
    // released, or at the end of a stroke without a loop.
    unsigned renderSampleLanes(float left[kLanes][4], float right[kLanes][4], const FilterSettings& f, bool stereo,
                               const CallMods& m, bool both = false) {
        const unsigned sounded = liveMask();
        if (sounded == 0) return 0;
        FV l[4], r[4];
        alignas(32) float level[kLanes];
        const unsigned ended = processSamples(l, r, gate, active, f, stereo, level, m);
        if (stereo || both) {
            if (!stereo)
                for (int i = 0; i < 4; ++i) r[i] = l[i];
            laneSwitch(l, r);
            transpose(r, right);
        }
        transpose(l, left);
        retire(level, ended);
        return sounded;
    }

    // The lanes a voice sounds on, lane k as bit k.
    unsigned liveMask() const {
        unsigned m = 0;
        for (int k = 0; k < kLanes; ++k) m |= unsigned(active[k]) << k;
        return m;
    }

    // `sum` plus the lanes of `sounded`, in lane order, one call's 4 samples at a time: render's sum.
    static __m128 add(__m128 sum, const float out[kLanes][4], unsigned sounded) {
        for (int k = 0; k < kLanes; ++k)
            if (sounded >> k & 1u) sum = _mm_add_ps(sum, _mm_loadu_ps(out[k]));
        return sum;
    }

    // `lane`'s cutoff index this call, for a filter envelope level `envLevel`. INV ENV takes
    // 1 - level, as the Wave 2's inverted amount stage gives |amount| (1 - level) (wave2-firmware.md
    // 2.2.11, VERIFIED there); that it goes through the Stage 4's amount law, before VEL, ASSUMED.
    float cutoffIndex(int lane, const FilterSettings& f, float envLevel) const {
        const float e = f.envInvert ? 1.0f - envLevel : envLevel;
        return f.baseIndex + kbdTrackSemitones(f.kbdTrack, note[lane])
               + envSemitones(f.envAmount, e * (f.velocity ? velocity[lane] : 1.0f));
    }

    // One call: 4 stage samples of every lane into `s`, each at its lane's
    // level of the call, which `level` receives. Every lane runs (both
    // envelopes step even on lanes not `live`, which start() resets); only
    // the `live` ones build coefficients, and only theirs are a voice's.
    // The pitch moves `m` first: GLIDE's slew, one pass, VIBRATO and the LFO (moved()); the
    // LFO's shape offset adds after the osc envelope's, the sum clipped to 0..1, as the firmware's
    // pass block 0x126926 clips s + env + lfo (ticket 13), and its cutoff offset adds to the index.
    // With `r`, the right channel into it (the header): at UNISON 1..3 lane y through filterRight
    // (from filter's state when the level rises during a note), at 0 a copy of the left; then each
    // lane at its switch. render's step, open for the tests.
    void process(FV s[4], const bool gates[kLanes], const bool live[kLanes], const FilterSettings& f,
                 const OscSettings& o, float level[kLanes], const CallMods& m = {}, FV* r = nullptr) {
        FV inc = moved(m, 1);
        FV shape(o.shape);
        alignas(32) float oscLevels[kLanes];
        oscEnv.pass(gates).store(oscLevels);
        oscAd.pass(oscEnv, gates, live, oscLevels);
        FV oscLevel = FV::load(oscLevels);
        if (o.envSteps != 0.0f) {
            if (o.envVelocity) oscLevel = oscLevel * FV::load(velocity);
            if (o.envToPitch) {
                // oscEnvPitchSemitones's (48 x word) x level, the depth taken once a call, on the
                // increment the pitch moves gave
                const float depth = osc_env_words::kWordSemitones * oscEnvWord(o.envSteps, true);
                alignas(32) float base[kLanes], l[kLanes];
                inc.store(base);
                oscLevel.store(l);
                inc = FV::from([&](int k) { return live[k] ? base[k] * crm::exp2(depth * l[k] / 12.0f) : base[k]; });
            } else {
                shape = shape + FV(oscEnvWord(o.envSteps, false)) * oscLevel;
            }
        }
        shape = clampv(shape + FV(m.shape), FV(0.0f), FV(1.0f));
        osc.select(o.wave, o.unison);
        // the right channel runs its own chain where the stage wrote a lane y of its own
        bool own = false;
        if (typeOf(o.wave) == kTypeW2) {
            own = r != nullptr;
            processW2(s, inc, live, o, r, oscLevel, m.shape);
        } else
            own = osc.process(s, inc, shape, o.bank, r);
        if (own && !rightOwn) filterRight = filter;
        rightOwn = own;
        // nd-matrix-1's raw_osc x table_gain, before the filter: the wave's P[16] (wave_level.h)
        const float waveLevel = selectedLevel(o.wave);
        for (int i = 0; i < 4; ++i) s[i] = s[i] * waveLevel;
        if (own)
            for (int i = 0; i < 4; ++i) r[i] = r[i] * waveLevel;
        const FV g = pass<4>(s, own ? r : nullptr, gates, live, f, m.cutoff, level);
        driveBlock<4>(s, own ? r : nullptr, f, g);
        if (r == nullptr) return;
        if (!own)
            for (int i = 0; i < 4; ++i) r[i] = s[i];
        laneSwitch(s, r);
    }

    // OSC TYPE W2, ANALOG's saw (wave2-port ticket 88): each `live` lane's w2::Oscillator, one pass, its
    // lane 0's 4 samples into `s` and, with `r`, its lane 1's into `r`, a pass per call: 4 frames at
    // the stage's 2F, the Wave 2's own rate (VERIFIED, wave2-firmware.md 2.2.79), note 60 at
    // 261.76 Hz in its oracle and here. DUAL (ticket 89): the Wave 2's dual mode record; at 0 lane 1
    // mirrors lane 0. ASSUMED: lane 0 is the left channel; a held note takes the record at once (the
    // ARM rewrites the channels' records at an edit, no golden edits one mid-note). The pitch is the
    // voice's:
    // `inc` (dt after GLIDE, VIBRATO, the LFO and ENV TO PITCH) as semitones off the key,
    // shift + 12 log2(inc / dt), through w2::Pitch::voiceIncrement (ticket 87); unmoved, inc is
    // dt and the term is 0. The record's output gain 0.25 is the level (selectedLevel 1). A lane
    // not live plays 0.
    // - ASSUMED: the stage steps on the key on's call; the firmware skips the routine on the key
    //   on's pass (w2_osc.h), which this does not model.
    // - Not used under W2: UNISON (the Wave 2 oscillator's second lane is DUAL's), the WAVE bank.
    // ANALOG's other waves (ticket 93): the routine and words of the bank 0 wave (w2_bank0.h); OSC
    // CTRL k is CC 38's value 127 k, the base of each lane's w2::Control, whose words both
    // oscillator lanes read as the routine does (setControl; the Saw and the tables read none).
    // OSC CTRL's modulations (ticket 95) are the block's F8 term, as on the Wave 2:
    // - the osc envelope: `envLevel`, the lane's level this call (the Stage 4's ADR or the Wave 2's
    //   AD / AR, velocity applied as for the other types), through the Wave 2's third amount stage
    //   (w2::EnvAmount: gain the smoothed ENV AMT, offset depths 0 / -1 as CC 44 = 64 leaves them, so
    //   a negative amount swings |amount| (1 - level)), at the block's depth 1 (CC 44 on the control
    //   target), 0 under ENV TO PITCH, whose pitch moves stay the Stage 4's (process). ASSUMED: ENV
    //   AMT's steps -60..60 are CC 45's k, amount k / 60 in float (the ARM's bits for whole steps
    //   differ in their low bits, kAmount3Bits).
    // - the LFO: `lfoShape`, the Stage 4 LFO's OSC CTRL offset (lfo.h), as the value at the block's
    //   LFO depth 1. ASSUMED: the Wave 2's LFO runs outside the voice core (its value arrives in the
    //   exchange block, DM(0xC0140)), not read; the layer's LFO stands in, this call's value (the
    //   Wave 2's block reads the pass before's).
    // Both depths smooth from the boot's 0, as DM(0xC1B14) and DM(0xC1B16). DUAL acts on the saw only (no golden runs another wave in a dual mode). ASSUMED: each
    // note starts from the boot's oscillator under the wave's words (noise from the image's state,
    // the stack phases from the image's: the firmware keeps them across notes, its noise one state
    // drawn by sixteen channels). Waves 41, 42 and 44 (ticket 94) play the table record their edit
    // uploads (w2::bank0Table), silent without the image, as WAVE TABLE.
    // WAVE TABLE (ticket 90): 0x12406F on the selected record, its own output gain the level as the
    // Saw's, DUAL ignored (no golden runs a table in a dual mode); silent without the image.
    // W2 FM (ticket 96): the bank 1 wave's words (w2::FmBank), silent without content/wave2/fm_words.bin.
    // ASSUMED: a held note takes another wave at once, its phases going on, and the table's
    // half-band filters stand still while the Saw plays.
    void processW2(FV s[4], FV inc, const bool live[kLanes], const OscSettings& o, FV* r,
                   FV envLevel, float lfoShape) {
        constexpr std::uint32_t kDepthOn = 0x3F800000u;   // 1.0
        alignas(32) float base[kLanes], moved[kLanes], envLevels[kLanes], out[4][kLanes] = {}, right[4][kLanes] = {};
        const bool fm = o.wave >= kFirstW2Fm, table = !fm && o.wave >= kFirstW2Table, saw = o.wave == kW2Saw;
        // Decoded once a wave, and set on the sounding lanes then (a lane's key on sets them after:
        // start); a table's: the boot's record under its routine.
        const bool changed = o.wave != w2WordsWave;
        if (changed) {
            w2Words = fm && o.w2Fm != nullptr ? o.w2Fm->waves[std::size_t(w2FmWave(o.wave))] : w2::OscWords{};
            if (table) w2Words.routine = w2::Oscillator::Routine::WaveTable, w2Words.table = o.wave - kFirstW2Table;
            else if (!fm) w2::bank0Wave(w2AnalogWave(o.wave), w2Words);
            w2WordsWave = o.wave;
        }
        const w2::OscRecord dual = w2::dualRecord(saw ? o.dual : 0);
        const std::uint32_t ctrl = w2::Control::baseWord(double(o.shape) * 127.0);
        dt.store(base);
        inc.store(moved);
        envLevel.store(envLevels);
        const bool needsTable = w2Words.table >= 0;
        const float amount = o.envSteps / 60.0f;
        for (int k = 0; k < kLanes; ++k) {
            w2Control[k].setBase(ctrl);
            w2Control[k].setDepths(kDepthOn, o.envToPitch ? 0u : kDepthOn);
            w2Control[k].step(lfoShape, w2EnvAmount[k].out());   // the amount stage's of the call before
            w2EnvAmount[k].set(amount, 0.0f, -1.0f);
            w2EnvAmount[k].step(double(envLevels[k]));
            if (!live[k] || (needsTable && o.w2Tables == nullptr) || (fm && o.w2Fm == nullptr)) continue;
            const double semitones = moved[k] == base[k] ? keyShift[k]   // 12 log2(1) = 0
                                                         : keyShift[k] + 12.0 * std::log2(double(moved[k]) / double(base[k]));
            if (changed) w2Words.applyTo(w2Osc[k]);
            if (saw) w2Osc[k].set(dual);
            for (int l = 0; l < 2; ++l)
                w2Osc[k].setControl(l, w2Control[k].control(), w2Control[k].shape(), w2Control[k].second());
            if (needsTable)
                w2Osc[k].setWaveTable(o.w2Tables->tables[std::size_t(w2Words.table)], o.w2Tables->interpolation);
            // FM (ticket 96): the rows' key is the pitch sum; bank 1's edits drop the key offset.
            const std::int32_t sum = w2::Pitch::voiceSum(note[k], semitones, w2Words.pitchKeyOffset);
            for (int l = 0; l < 2; ++l) w2Osc[k].setPitchSum(l, sum);
            const auto& lanes = w2Osc[k].step(w2::Pitch::incrementOf(sum));
            for (int i = 0; i < 4; ++i) out[i][k] = lanes[0][i], right[i][k] = lanes[1][i];
        }
        for (int i = 0; i < 4; ++i) s[i] = FV::load(out[i]);
        if (r != nullptr)
            for (int i = 0; i < 4; ++i) r[i] = FV::load(right[i]);
    }

    // The voice core's input stage for a sample (PNO core 2, 0x124C3A): the stroke's frame at its
    // level, clipped to +-kSampleClip, times kSampleIn to the voice record, which then goes to the
    // SYNTH bus as ANALOG's does. VERIFIED by run (tools/ns4_synth_level_oracle.py, OS v1.66): the
    // ceiling (nd-matrix-1 sample-gaps.md reads a clip at 3 there), and the gain at DC. INFERRED: the
    // SY chip's frames, whose full scale at level 1 is 1, reach it unscaled. Not ported: the stage's
    // fall, 4.9 dB at 8 kHz (docs/references.md).
    static constexpr float kSampleClip = 3.0f;
    static constexpr float kSampleIn = 0.54942f;
    void sampleIn(FV x[4]) const {
        const FV level = FV::load(sampleLevel);
        for (int i = 0; i < 4; ++i)
            x[i] = clipv(x[i] * level, kSampleClip) * FV(kSampleIn);
    }

    // process() for SAMPLES lanes at F: 4 frames of each `live` lane's stroke, in kFullScale
    // units and at its level (sampleIn), then two passes of 2 frames, each the filter envelope's level,
    // the coefficients at index + the LFO's offset + kAtFSemitones, the filter (both channels with
    // `stereo`; without, `r` is left as it was and not to be read), and the amp level, which `level`
    // receives (the second pass's). Returns the lanes whose stroke ended in the call (silent after its
    // end).
    unsigned processSamples(FV l[4], FV r[4], const bool gates[kLanes], const bool live[kLanes],
                            const FilterSettings& f, bool stereo, float level[kLanes], const CallMods& m = {}) {
        alignas(32) float off[kLanes];
        bool own[kLanes];
        offsets(m, 2, off, own);   // a call at F is two passes
        for (int k = 0; k < kLanes; ++k) pitch[k] = own[k] ? std::exp2(double(off[k])) : m.factorD;
        alignas(32) float sl[4][kLanes] = {}, sr[4][kLanes] = {};
        unsigned ended = 0, reading = 0;
        constexpr float kScale = 1.0f / nsmp::kFullScale;   // a power of two: exact
        for (int k = 0; k < kLanes; ++k) {
            if (!live[k]) continue;
            reading |= 1u << k;
            // the frames' positions first (advance, its wrap), then their reads (readFrames)
            double at[4];
            int frames = 0;
            while (frames < 4) {
                at[frames++] = play[k].position;
                if (!play[k].advance(pitch[k])) {
                    ended |= 1u << k;
                    break;
                }
            }
            float a[4], b[4];
            readFrames(play[k], at, frames, a, b);
            for (int i = 0; i < frames; ++i) {
                sl[i][k] = a[i] * kScale;
                if (stereo) sr[i][k] = b[i] * kScale;
            }
        }
        // the Wave 2's sample filter on the call's reads, two passes at 2F, before the Stage 4's
        // filter (the Wave 2's order: the voice routine's tail, then the channel's)
        sampleFilter.run(0, sl, reading);
        if (stereo) sampleFilter.run(1, sr, reading);
        for (int i = 0; i < 4; ++i) l[i] = FV::load(sl[i]);
        if (stereo)
            for (int i = 0; i < 4; ++i) r[i] = FV::load(sr[i]);
        sampleIn(l);
        if (stereo) sampleIn(r);
        for (int h = 0; h < 2; ++h) {
            FV* const ll = l + 2 * h;
            FV* const rr = stereo ? r + 2 * h : nullptr;
            const FV g = pass<2>(ll, rr, gates, live, f, m.cutoff + kAtFSemitones, level);
            if (f.on && f.res.type == FilterType::Ladder) ladderGainAt2F(live, f);
            driveBlock<2>(ll, rr, f, g);
        }
        return ended;
    }

private:
    // The ladder's f16 in SAMPLES: a row of the cutoff position, so the firmware's, whose stage runs at
    // 2F, is the index's before kAtFSemitones. With FREQ high and RES up the two are up to 3.7 dB apart.
    void ladderGainAt2F(const bool live[kLanes], const FilterSettings& f) {
        using namespace filter_detail;
        packed.gainIn = FV::from([&](int k) {
            if (!live[k]) return 1.0f;
            return ladderGainIn(LadderPos::of(ladderFixed(stageR(FilterType::Ladder, fx::sharc::f(lastIndex[k]) - kAtFSemitones))), f.res.q);
        });
    }

    // One pass on N samples of `l` (and of `r`, lane y or a stereo stroke's right channel, unless
    // null): the filter envelope's level, the coefficients at the index + `indexOffset` (the LFO's
    // offset, plus kAtFSemitones at F), the filter, and the amp level, which `level` receives.
    // Returns the amp level times the velocity gain, for the caller to apply. A call at 2F is one
    // pass of 4, at F two of 2.
    template <int N>
    FV pass(FV* l, FV* r, const bool gates[kLanes], const bool live[kLanes], const FilterSettings& f,
            float indexOffset, float level[kLanes]) {
        alignas(32) float env[kLanes];
        filterEnv.pass(gates).store(env);
        filterAdsr.pass(filterEnv, gates, live, env);
        if (f.on) {
            buildCoefs(live, f, env, indexOffset);
            filter.process<N>(l, packed);
            if (r != nullptr) filterRight.process<N>(r, packed);
        }
        amp.pass(gates).store(level);
        ampAdsr.pass(amp, gates, live, level);
        return FV::load(level) * FV::load(ampVelocity);
    }

    // The DRIVE block (drive.h) on N samples of `l` and of `r` unless null, V `g` (pass): the
    // record read live, each lane's curve latched at its note-on. FILTER ON off is the null stage,
    // whose gains are 1.0.
    template <int N>
    void driveBlock(FV* l, FV* r, const FilterSettings& f, FV g) {
        const DriveRecord rec = driveRecord(f.res.type, f.drive, f.on);
        if (std::find(std::begin(driveBase), std::end(driveBase), kUnlatched) != std::end(driveBase)) {
            const std::int32_t latch = driveCurveBase(driveCurve(f.res.type, f.drive, f.on));
            for (std::int32_t& base : driveBase)
                if (base == kUnlatched) base = latch;
        }
        const __m128i base[2] = {_mm_loadu_si128(reinterpret_cast<const __m128i*>(driveBase)),
                                 _mm_loadu_si128(reinterpret_cast<const __m128i*>(driveBase + 4))};
        DriveGains gains[2];
        driveGains(gains, f.on ? packed.gainIn : FV(1.0f), g, kDriveA, rec.in, f.on ? f.res.gainOut : 1.0f, rec.out);
        if (r == nullptr) {
            FV* const left[1] = {l};
            drive<N>(left, gains, base);
            return;
        }
        FV* const both[2] = {l, r};   // in one call: twice the independent chains to overlap
        drive<N, 2>(both, gains, base);
    }

    // Each lane's 4 samples of both channels at its gains (setLanes): times 1 on a lane on both,
    // which keeps its words.
    void laneSwitch(FV l[4], FV r[4]) const {
        const FV gl = FV::load(leftGain), gr = FV::load(rightGain);
        for (int i = 0; i < 4; ++i) {
            l[i] = l[i] * gl;
            r[i] = r[i] * gr;
        }
    }

    // A released lane below kIdle stops, and so does a lane of `ended` (its stroke ended).
    void retire(const float level[kLanes], unsigned ended) {
        for (int k = 0; k < kLanes; ++k)
            if (active[k] && ((!gate[k] && level[k] < kIdle) || (ended >> k & 1u))) active[k] = false;
    }

    // Each lane's pitch offset this call into `off`, in octaves: its glide after `passes` passes
    // of the slew, plus the vibrato times its DLY ramp (nd-matrix-1's vib_amount: 0 before the
    // delay, full depth rampCalls later), plus the LFO's; every lane's age steps a call. `own`
    // marks a lane whose offset is its own (a glide under way, or inside the ramp): every other
    // lane's is the vibrato and the LFO's, whose 2^ the call's CallMods::factor already is
    // (2^+-0 = 1 exactly). False when no lane moves.
    bool offsets(const CallMods& m, int passes, float off[kLanes], bool own[kLanes]) {
        const bool gliding = slew(m.glideRate, passes);
        for (int k = 0; k < kLanes; ++k) {
            float ramp = 1.0f;
            if (m.delayCalls >= 0)
                ramp = std::clamp(float(age[k] - m.delayCalls) / float(m.rampCalls), 0.0f, 1.0f);
            off[k] = glide[k] + m.vibrato * ramp + m.pitch;
            own[k] = glide[k] != 0.0f || ramp != 1.0f;
            ++age[k];
        }
        return gliding || m.vibrato != 0.0f || m.pitch != 0.0f;
    }

    // The call's phase increments: dt times 2^offset (the call's factor on a lane not its own);
    // dt itself when no lane moves (no word moves).
    FV moved(const CallMods& m, int passes) {
        alignas(32) float off[kLanes];
        bool own[kLanes];
        if (!offsets(m, passes, off, own)) return dt;
        alignas(32) float base[kLanes];
        dt.store(base);
        return FV::from([&](int k) { return own[k] ? base[k] * crm::exp2(off[k]) : base[k] * m.factor; });
    }

    // start()'s stages but the oscillator's: the lane live and gated, the filter from rest (with
    // `fromRest`), the key and its velocity factor, the three envelopes from their knobs. Without
    // `fromRest` (MONO's retrigger on its sounding voice) the amp's attack starts from the lane's
    // level, not from 0 (the user's decision, 2026-12-02; ASSUMED, nd-matrix-1 resets it).
    void startStages(int lane, int key, int keyByte, const VoiceAdrs& adr, bool fromRest) {
        active[lane] = gate[lane] = true;
        glide[lane] = 0.0f;
        age[lane] = 0;
        if (fromRest) {
            filter.forEachState([lane](FV& s) { s.setLane(lane, 0.0f); });
            filterRight.forEachState([lane](FV& s) { s.setLane(lane, 0.0f); });
        }
        note[lane] = key;
        built[lane] = false;
        driveBase[lane] = kUnlatched;   // the note-on latches the DRIVE curve (drive.h)
        velocity[lane] = velocityFactor(keyByte, true);
        ampVelocity[lane] = ampVelocityGain(adr.ampVelocity, keyByte);
        AmpAdr a;
        a.noteOn(adr.amp.attack, adr.amp.decay, adr.amp.release, adr.ampSoftAttack, keyByte);
        amp.start(lane, a.rec, fromRest);
        ampAdsr.start(lane, adr.amp, adr.ampSustain, amp.y[lane], adr.ampFast, adr.startFlag, fromRest);   // 0, or with !fromRest the level it sounds
        FilterAdr e;
        e.noteOn(adr.filter.attack, adr.filter.decay, adr.filter.release);
        filterEnv.start(lane, e.rec);
        filterAdsr.start(lane, adr.filter, adr.filterSustain, filterEnv.y[lane], false, adr.startFlag, fromRest);   // no fast attack: the second envelope has none
        OscAdr o;
        o.noteOn(adr.osc.attack, adr.osc.decay, adr.osc.release);
        oscEnv.start(lane, o.rec);
        oscAd.start(lane, adr.osc, adr.oscEnvMode);
    }

    // Each live lane's coefficients for its filter envelope level `env`, the index raised
    // `indexOffset` semitones (pass), into `packed`.
    // A lane whose index word and resonance words are the last call's keeps its
    // coefficients: make is a pure function of them, so the words are the same.
    // The registers are reloaded only when a lane rebuilt or the type moved: otherwise they
    // hold the words a load would give.
    void buildCoefs(const bool live[kLanes], const FilterSettings& f, const float env[kLanes], float indexOffset) {
        const bool sameRes = f.res == lastRes;
        lastRes = f.res;
        bool changed = !loaded || packed.type != f.res.type;
        const bool ladder = f.res.type == FilterType::Ladder;
        alignas(32) float index[kLanes] = {};
        alignas(32) std::uint32_t rebuild[kLanes] = {};   // the ladder's lanes, all eight at once
        bool any = false;
        for (int k = 0; k < kLanes; ++k) {
            if (!live[k]) continue;
            // + 0 (2F, no LFO) leaves every index word: the sum is never -0 (-0 + +0 is +0)
            index[k] = cutoffIndex(k, f, env[k]) + indexOffset;
            const std::uint32_t word = fx::sharc::w(index[k]);
            if (sameRes && built[k] && word == lastIndex[k]) continue;
            if (ladder)
                rebuild[k] = ~0u;
            else
                coefs.set(k, FilterCoefs::make(stageR(f.res.type, index[k]), f.res));
            lastIndex[k] = word;
            built[k] = true;
            any = true;
        }
        if (any && ladder)
            setLadderLanes(coefs, _mm256_load_ps(reinterpret_cast<const float*>(rebuild)), FV::load(index), f.res);
        if (any || changed) {
            coefs.load(packed, f.res.type);
            loaded = true;
        }
    }

    // 4 x 8 to 8 x 4: out[k] is lane k's 4 samples. t pairs samples 0 / 1 and 2 / 3 of each
    // lane, u holds lanes k and k + 4.
    static void transpose(const FV s[4], float out[kLanes][4]) {
        const __m256 t0 = _mm256_unpacklo_ps(s[0].v, s[1].v), t1 = _mm256_unpackhi_ps(s[0].v, s[1].v);
        const __m256 t2 = _mm256_unpacklo_ps(s[2].v, s[3].v), t3 = _mm256_unpackhi_ps(s[2].v, s[3].v);
        const __m256 u0 = _mm256_shuffle_ps(t0, t2, 0x44), u1 = _mm256_shuffle_ps(t0, t2, 0xEE);
        const __m256 u2 = _mm256_shuffle_ps(t1, t3, 0x44), u3 = _mm256_shuffle_ps(t1, t3, 0xEE);
        float* p = out[0];
        _mm256_storeu_ps(p, _mm256_permute2f128_ps(u0, u1, 0x20));        // lanes 0, 1
        _mm256_storeu_ps(p + 8, _mm256_permute2f128_ps(u2, u3, 0x20));    // lanes 2, 3
        _mm256_storeu_ps(p + 16, _mm256_permute2f128_ps(u0, u1, 0x31));   // lanes 4, 5
        _mm256_storeu_ps(p + 24, _mm256_permute2f128_ps(u2, u3, 0x31));   // lanes 6, 7
    }
};

}  // namespace nordvst::synth
