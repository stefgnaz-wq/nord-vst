// AnalogSection (analog-port ticket 03): the stages around the decimator, the
// 48-voice pool (ticket 19), the pedal, and the worst-case bench that fixes the
// performance budget.
//
// - Ten notes through the section are, word for word, the oscillator of the
//   panel's wave, the filter on its per-voice cutoff and both envelopes, summed,
//   brought down by a RateMatch::Down at 2F and scaled by the gain de-zipper at
//   F, written out here stage by stage, for every filter type and every wave.
//   Calibrated: each term of the chain, left out or one call late, shows.
// - 49 held notes keep 48 voices; a released note falls idle, unless the
//   pedal holds it. The stolen voice fades out on the firmware's words
//   (tools/ns4_steal_oracle.py), then the new one starts.
// - The bench renders the worst case, 48 held voices, and prints the share of
//   one core; the figure is the port's budget.

#include "bench.h"
#include "golden/compare.h"
#include "golden/held_keys_arm.h"
#include "golden/synth_glide_oracle.h"
#include "golden/synth_steal_oracle.h"
#include "golden/synth_vibrato_rate.h"
#include "golden/voice_switch_arm.h"
#include "synth/analog_section.h"
#include "synth/synth_layers.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <memory>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <numbers>
#include <string_view>
#include <utility>
#include <vector>
#include <thread>

namespace {

namespace s = nordvst::synth;
namespace fx = nordvst::fx;

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// The shape word (OSC CTRL) of the lane-level checks: the knob at its middle.
constexpr float kShape = 0.5f;

// The first wave of the ANALOG category `name` (waves.h), by name: a category inserted before it
// moves its position.
int firstOf(std::string_view name) {
    for (int c = 0; c < int(std::size(s::kWaveCategories)); ++c)
        if (name == s::kWaveCategories[c].name) return s::waveAt(c, 0);
    return -1;
}
int subOsc0() { return firstOf("SUB OSC"); }

int wordsOff(const std::vector<float>& got, const std::vector<float>& want);

// The section's decimator (decimator.h, eight frames to a register) against RateMatch::Down's
// push of the same samples on both channels, both channels' words: a long signal with runs of
// silence (+0 and -0, longer than the kernel), denormal runs, products that underflow, and loud
// passages, taken in uneven slices of 1 .. 8 frames. `flush` runs both under FTZ / DAZ, the
// decimator's kernel built before in the default mode (as prepare() and the audio thread do).
// `bad` nudges one input inside a silent run: the calibration. Returns the words off, and in
// `frames` the frames compared.
int decimatorOff(bool bad, bool flush, int& frames) {
    const fx::RateMatch::Tables t(s::AnalogSection::kStageRate);
    fx::RateMatch::Down scalar;
    scalar.reset(&t);
    s::Decimator dec;
    dec.reset(t);
    const unsigned csr = _mm_getcsr();
    if (flush) golden::flushDenormals();
    std::vector<float> a, b;
    int step = 1;
    for (int call = 0; call < 12000; ++call) {
        float x[4];
        for (int i = 0; i < 4; ++i) {
            const int n = 4 * call + i;
            const float wave = std::sin(0.013f * float(n));
            switch ((n / 700) % 5) {
                case 0: x[i] = wave * 0.7f; break;
                case 1: x[i] = n % 3 == 0 ? -0.0f : 0.0f; break;   // silence, both zeros
                case 2: x[i] = wave * 1e-39f; break;                // denormal inputs
                case 3: x[i] = wave * 1e-36f; break;                // products below the normals
                default: x[i] = wave * 3000.0f; break;
            }
            const float in[2] = {x[i], x[i]};
            scalar.push(in, [&](float* f) { a.push_back(f[0]), a.push_back(f[1]); });
        }
        if (bad && call == 230) x[1] = 1e-3f;   // one input inside a silent run
        dec.push(x);
        step = step * 5 % 8 + 1;   // 1 .. 8 frames
        while (dec.inputsFor(step) == 0) {
            alignas(32) float f[8];
            dec.take(f, step);
            for (int j = 0; j < step; ++j) b.push_back(f[j]), b.push_back(f[j]);
        }
    }
    _mm_setcsr(csr);
    a.resize(std::min(a.size(), b.size()));
    frames = int(a.size() / 2);
    return a.size() != b.size() || frames < 20000 ? 1000000 : wordsOff(b, a);
}

// A played passage, notes on and off between renders of uneven sizes, the pedal, releases that
// fall idle, all 48 voices at once, through a section with `workers` worker threads. `nudge`
// moves one note by a semitone: the calibration. Returns the left channel. A render that left
// calls rendered ahead would carry an earlier note state into a later one: the hash shows it.
// `wave`: SUPER 0's unless given.
std::vector<float> played(int workers, bool nudge, int wave = -1) {
    s::AnalogSection::Settings set;
    set.adr = {.attack = 10, .decay = 60, .release = 20};
    set.filterAdr = {.attack = 30, .decay = 50, .release = 30};
    set.envAmount = 50;
    set.osc.wave = wave < 0 ? firstOf("SUPER") : wave;
    s::AnalogSection section;
    section.setWorkers(workers);
    section.prepare();
    section.set(set);
    std::vector<float> l;
    int step = 1;
    for (int event = 0; event < 160; ++event) {
        const int note = 30 + (event * 7) % 50;
        if (event % 3 == 0) section.noteOff(30 + ((event - 9) * 7) % 50);
        else section.noteOn(nudge && event == 80 ? note + 1 : note, 40 + event % 80);
        if (event == 60) section.setSustain(true);
        if (event == 100) section.setSustain(false);
        if (event == 120) section.allNotesOff();
        step = step * 7 % 97 + 1;   // 1 .. 97 frames
        std::vector<float> bl(std::size_t(step), 0.0f), br(std::size_t(step), 0.0f);
        section.render(bl.data(), br.data(), step);
        l.insert(l.end(), bl.begin(), bl.end());
    }
    return l;
}

// GroupPool runs each job in the caller's MXCSR (FTZ / DAZ), on several threads: jobs long
// enough for the workers to take some. Returns the jobs that ran in another mode, and in
// `threads` how many threads ran jobs, over all the rounds: on a busy machine the workers can miss one.
int poolModeOff(int& threads) {
    s::GroupPool pool;
    pool.start(3);
    const unsigned csr = _mm_getcsr();
    golden::flushDenormals();
    const unsigned want = _mm_getcsr();
    struct Seen {
        unsigned csr[6];
        std::thread::id id[6];
    } seen{};
    int off = 0;
    std::vector<std::thread::id> ids;
    for (int round = 0; round < 20; ++round) {
        pool.run(6, [](void* ctx, int i) {
            auto& s = *static_cast<Seen*>(ctx);
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - t0 < std::chrono::microseconds(300)) {}
            s.csr[i] = _mm_getcsr();
            s.id[i] = std::this_thread::get_id();
        }, &seen);
        for (int i = 0; i < 6; ++i) {
            off += seen.csr[i] != want;
            if (std::find(ids.begin(), ids.end(), seen.id[i]) == ids.end()) ids.push_back(seen.id[i]);
        }
    }
    _mm_setcsr(csr);
    threads = int(ids.size());
    return off;
}

// The amp velocity gain a voice of key byte `key` takes after its amp level (adr.h, the default setting kAmpVelocityDefault, 0).
float ampVel(int key) { return s::ampVelocityGain(s::kAmpVelocityDefault, key); }

// A filtered sample `b` of a voice through the DRIVE block (ticket 20, drive.h): V = `level` x the
// velocity gain of key byte `key`, the stage's f16 / f18 (`co`), the record of `type` at DRIVE
// `drive` read live, the curve latched at the note-on for `latched` (the type then).
float driven(float b, const s::FilterCoefs& co, float level, int key, s::FilterType type, int drive = 0,
             s::FilterType latched = s::FilterType::Lp24) {
    return s::driveSample(b, co.gainIn(), level * ampVel(key), s::kDriveA, s::driveRecord(type, drive, true), co.gainOut,
                          s::driveCurve(latched, drive, true));
}

// What byHand leaves out or shifts, each a calibration of the comparison.
enum class Fault { none, lateLevel, lateEnvelope, noKbdTrack, noVelocity, noOscEnv, velocityAsKey, noVibratoRamp, noStream };

// A voice's noise words: lane x's and lane y's before its first call, and its jump after each call.
struct NoiseAt {
    std::uint32_t x, y;
    s::NoiseJump skip;
};

namespace mw = s::misc_words;

// The merged form of ticket 16, before the layer trace: one stream at 3 / 4 on every core.
constexpr std::uint32_t kOneBootForAll[mw::kNoiseCores][2] = {{3u, 4u}, {3u, 4u}, {3u, 4u}};

// The noise streams by hand (misc.h, ticket 16's layer trace), written out apart from
// NoiseStreams: slot s, on core s / `perCore` from that core's `boot` words, takes each call the
// block of words after its core's lower slots' steps, and jumps past its core's other voices'
// after it. `steps[s]`: slot s's words a call, 0 for none. Returns each slot's words.
std::vector<NoiseAt> streamByHand(const std::vector<int>& steps, const std::uint32_t (*boot)[2] = mw::kNoiseBoot,
                                  int perCore = mw::kSlotsPerCore) {
    int total[mw::kNoiseCores] = {}, before[mw::kNoiseCores] = {};
    for (std::size_t slot = 0; slot < steps.size(); ++slot) total[int(slot) / perCore] += steps[slot];
    std::vector<NoiseAt> at;
    for (std::size_t slot = 0; slot < steps.size(); ++slot) {
        const int c = int(slot) / perCore;
        const auto j = s::noiseJump(std::uint64_t(before[c]));
        at.push_back({j(boot[c][0]), j(boot[c][1]), s::noiseJump(std::uint64_t(total[c] - steps[slot]))});
        before[c] += steps[slot];
    }
    return at;
}

// The same notes stage by stage, one float voice each, in the section's order:
// the osc envelope's level moving the shape word or the pitch, the wave's oscillator, the filter envelope's level of the call, the cutoff index as the
// firmware sums it, the filter on that call's coefficients, the DRIVE block at the amp level; the
// voices summed in the order they started. `velocity` is the MIDI note-on's: the voice reads its
// key byte (adr.h keyByteOf), as the section feeds it.
// `wheel`: the controller VIBRATO's WHEEL reads (AnalogSection::setControllers). `laneY`: the
// right channel instead (ticket 17): each oscillator's lane y (lane x's at UNISON 0) through the
// same chain. `stream`: voice n's noise words, else a lone section's (voice n at slot n).
std::vector<float> byHand(const s::AnalogSection::Settings& set, const std::vector<int>& notes, int velocity, int frames,
                          Fault fault, float wheel = 0.0f, bool laneY = false,
                          const std::vector<NoiseAt>* stream = nullptr) {
    const int key = fault == Fault::velocityAsKey ? velocity : s::keyByteOf(velocity);
    const fx::RateMatch::Tables t(s::AnalogSection::kStageRate);
    fx::RateMatch::Down down;
    down.reset(&t);
    struct Voice {
        s::Oscillator osc;
        s::Filter filter;
        s::AmpAdr amp;
        s::FilterAdr env;
        s::OscAdr oscEnv;
        float kbd = 0.0f, dt = 0.0f, previous = 0.0f, previousEnv = 0.0f;
    };
    std::vector<Voice> voices(notes.size());
    const int steps = s::noiseStepsOf(set.osc.wave);
    const auto lone = streamByHand(std::vector<int>(notes.size(), steps));
    if (stream == nullptr) stream = &lone;
    const float base = s::cutoffIndexForKnob(set.cutoffKnob);
    const auto pos = s::TablePos::fromValue(s::resonancePosition(set.resonance));
    const float vel = set.velocity && fault != Fault::noVelocity ? s::velocityFactor(key, true) : 1.0f;
    for (std::size_t n = 0; n < notes.size(); ++n) {
        Voice& v = voices[n];
        v.amp.noteOn(set.adr.attack, set.adr.decay, set.adr.release);
        v.env.noteOn(set.filterAdr.attack, set.filterAdr.decay, set.filterAdr.release);
        v.oscEnv.noteOn(set.oscAdr.attack, set.oscAdr.decay, set.oscAdr.release);
        v.kbd = fault == Fault::noKbdTrack ? 0.0f : s::kbdTrackSemitones(set.kbdTrack, notes[n]);
        v.dt = s::AnalogVoices::noteDt(notes[n], s::AnalogSection::kStageRate);
        v.osc.setNote(0, float(notes[n]));
        // the noise streams (misc.h, ticket 16): voice n's words; noStream leaves every voice at
        // the stage's own boot words
        if (steps > 0 && fault != Fault::noStream) {
            const NoiseAt& w = (*stream)[n];
            v.osc.setNoise(0, w.x, w.y, w.skip);
        }
    }
    s::GainDezip gain;
    std::vector<float> out;
    // VIBRATO: the section's sine, stepped each call before it is read, its depth in octaves,
    // the controller's share; DLY's delay and ramp in calls (written out, not the section's own)
    double vibPhase = 0.0, depth = 0.0;
    if (set.vibrato != s::AnalogSection::kVibOff)
        depth = 92.0 * set.vibratoAmount / s::AnalogSection::kVibratoAmountMax / 1200.0;
    if (set.vibrato == s::AnalogSection::kVibWheel || set.vibrato == s::AnalogSection::kVibAt
        || set.vibrato == s::AnalogSection::kVibPedal)
        depth *= double(set.vibrato == s::AnalogSection::kVibWheel ? wheel : 0.0f);
    const double callsPerSecond = s::AnalogSection::kStageRate / 4.0;
    const double vibStep = s::AnalogSection::vibratoHz(set.vibratoRate) / callsPerSecond;
    const bool delayed = set.vibrato == s::AnalogSection::kVibDly && fault != Fault::noVibratoRamp;
    const int delayCalls = int(std::lround(s::AnalogSection::vibratoDelaySeconds(set.vibratoDelay) * callsPerSecond));
    const int rampCalls = int(std::lround(0.45 * callsPerSecond));
    // the LFO: one pass a call at 2F, from the wave's restart; its destination's move this call.
    // The laws are lfo.h's own (held to the oracle and the ARM's words in synth_lfo_test): this
    // proves the section's routing, not the laws.
    s::Lfo lfo;
    lfo.phase.restart(set.lfoWave);
    const auto dest = s::LfoDest(set.lfoDest);
    for (int call = 0; int(out.size()) < frames; ++call) {
        vibPhase += vibStep;
        vibPhase -= std::floor(vibPhase);
        const float vib = float(depth * std::sin(2.0 * std::numbers::pi * vibPhase));
        const float ramp = delayed ? std::clamp(float(call - delayCalls) / float(rampCalls), 0.0f, 1.0f) : 1.0f;
        const auto move = s::lfoMove(dest, set.lfoAmount, lfo.pass(set.lfoWave, s::lfo_words::kRate[set.lfoRate], s::lfoBias(dest)));
        const float lfoCutoff = move.cutoff, lfoShape = move.shape;
        const float offset = vib * ramp + move.octaves;
        float sum[4] = {};
        for (Voice& v : voices) {
            float b[4];
            const float oscLevel = v.oscEnv.pass(true) * (set.osc.envVelocity ? s::velocityFactor(key, true) : 1.0f);
            float dt = offset == 0.0f ? v.dt : v.dt * nordvst::crm::exp2(offset), shape = set.osc.shape;
            if (fault != Fault::noOscEnv && set.osc.envSteps != 0.0f) {
                if (set.osc.envToPitch)
                    dt = dt * nordvst::crm::exp2(s::oscEnvPitchSemitones(set.osc.envSteps, oscLevel) / 12.0f);
                else
                    shape = shape + s::oscEnvWord(set.osc.envSteps, false) * oscLevel;
            }
            shape = std::clamp(shape + lfoShape, 0.0f, 1.0f);   // one clip of the sum (block 0x126926)
            v.osc.select(set.osc.wave, set.osc.unison);
            float y[4];
            if (v.osc.process(b, dt, shape, set.osc.bank, y) && laneY) std::copy(y, y + 4, b);
            const float waveGain = s::selectedLevel(set.osc.wave);
            for (float& x : b) x = x * waveGain;
            const float e = v.env.pass(true);
            const float appliedEnv = fault == Fault::lateEnvelope ? v.previousEnv : e;
            v.previousEnv = e;
            const float index = base + v.kbd + s::envSemitones(set.envAmount, appliedEnv * vel) + lfoCutoff;
            const auto co = s::FilterCoefs::make(set.filterType, s::stageR(set.filterType, index), pos);
            v.filter.process(b, co);
            const float level = v.amp.pass(true);
            const float applied = fault == Fault::lateLevel ? v.previous : level;
            v.previous = level;
            for (int i = 0; i < 4; ++i)
                sum[i] += driven(b[i], co, applied, key, set.filterType, set.filterDrive, set.filterType);
        }
        for (float x : sum) {
            const float in[2] = {x, x};
            down.push(in, [&](float* f) {
                if (int(out.size()) < frames) out.push_back(f[0] * gain.process(set.level));
            });
        }
    }
    return out;
}

// The firmware's noise words (ticket 16's layer trace, scratchpad t16/nl_PNO.entries.txt and
// nl_ORG.entries.txt, sharc-org on the OS 1.66 core 2 images): layers A, B, C on PURE 6, MISC 0,
// PURE 6, each holding C4 E4 G4, so voice records 0..8 hold A, B, C, A, B, C, A, B, C; each entry's
// generator words x, y as the stage enters, the first two calls after the keys.
constexpr std::uint32_t kTracePno[18][2] = {
    {0x00000005, 0x00000006}, {0x4d434989, 0xc4ea7fba}, {0x71d362d1, 0x56059062}, {0xf4a43a95, 0x58728956},
    {0xe8fcdf19, 0x9efda80a}, {0x9143de61, 0xa2a866b2}, {0x3e2c4125, 0x5b026ea6}, {0xe55880a9, 0x3e176c5a},
    {0xa896e5f1, 0x6b185902}, {0x179913b5, 0x97bcaff6}, {0xc3872e39, 0xf2b4ccaa}, {0x505d7981, 0x8fb26752},
    {0x4aabb245, 0x9e6e4d46}, {0xd779e7c9, 0x8112c8fa}, {0xbbe89911, 0x8c9391a2}, {0xbfe51cd5, 0x4ea44696},
    {0xd7e1ad59, 0x712e614a}, {0x494944a1, 0xc998d7f2}};
constexpr std::uint32_t kTraceOrg2[18][2] = {
    {0x00000003, 0x00000004}, {0x5df4dd27, 0xd59c1358}, {0xa96f07af, 0x8da13540}, {0x2d079d13, 0x90d5ebd4},
    {0x7cfb4d37, 0x32fc1628}, {0x6e7acdbf, 0x7fdf5610}, {0x047fe623, 0x215613a4}, {0x33daa947, 0x8c9994f8},
    {0x2393ffcf, 0xe61572e0}, {0x1751db33, 0x97757774}, {0x652bf157, 0x94598fc8}, {0xd1b39ddf, 0x11088bb0},
    {0xa3267c43, 0xf6e91744}, {0x84482567, 0x2de10698}, {0x1a92a7ef, 0xeb3da080}, {0xa266c953, 0x3125f314},
    {0xa5484577, 0x3e94f968}, {0x48aa1dff, 0xc8f9b150}};

// NoiseStreams (misc.h) against the trace, on slots 0..8 (PNO core 2) and 32..40 (ORG core 2):
// each voice's words at calls 0 and 1 of a render; call 1's again from call 0's after the voice's
// own steps and its skip (as NoiseLanesT steps them); and call 0 of the next render after two
// sections rendered one call and none. `bad` steps MISC 0 by 4, as PURE 6: the calibration.
// Returns the words off.
int traceOff(bool bad) {
    constexpr int kOrg2 = mw::kOracleCore * mw::kSlotsPerCore;   // ORG core 2's first slot
    s::NoiseStreams streams;
    std::array<int, s::NoiseStreams::kSlots> steps{};
    for (int r = 0; r < 9; ++r) steps[std::size_t(r)] = steps[std::size_t(kOrg2 + r)] = r % 3 == 1 && !bad ? 8 : 4;
    int off = 0;
    const auto against = [&](const std::uint32_t (*trace)[2], int slot0) {
        for (int r = 0; r < 9; ++r) {
            const int slot = slot0 + r;
            for (int call = 0; call < 2; ++call) {
                const auto w = streams.of(slot, call);
                off += w.x != trace[9 * call + r][0] || w.y != trace[9 * call + r][1];
            }
            const auto w = streams.of(slot, 0);
            std::uint32_t x = w.x, y = w.y;
            for (int k = 0; k < steps[std::size_t(slot)]; ++k) x = s::noiseStep(x), y = s::noiseStep(y);
            off += w.skip(x) != trace[9 + r][0] || w.skip(y) != trace[9 + r][1];
        }
    };
    const auto nextRender = [&](const std::uint32_t (*trace)[2], int slot0) {
        for (int r = 0; r < 9; ++r) {
            const auto w = streams.of(slot0 + r, 0);
            off += w.x != trace[9 + r][0] || w.y != trace[9 + r][1];
        }
    };
    streams.begin(steps);
    against(kTracePno, 0);
    against(kTraceOrg2, kOrg2);
    streams.rendered(1);   // two sections: the most of their calls
    streams.rendered(0);
    streams.begin(steps);
    nextRender(kTracePno, 0);
    nextRender(kTraceOrg2, kOrg2);
    return off;
}

// Frames of `got` whose word differs from `want`.
int wordsOff(const std::vector<float>& got, const std::vector<float>& want) {
    int off = 0;
    for (std::size_t i = 0; i < got.size(); ++i)
        off += std::bit_cast<std::uint32_t>(got[i]) != std::bit_cast<std::uint32_t>(want[i]);
    return off;
}

// FNV-1a over the words of `v`
std::uint64_t wordsHash(const std::vector<float>& v) {
    std::uint64_t h = 14695981039346656037ull;
    for (float x : v) {
        const std::uint32_t w = std::bit_cast<std::uint32_t>(x);
        for (int b = 0; b < 4; ++b) h = (h ^ ((w >> (8 * b)) & 0xFFu)) * 1099511628211ull;
    }
    return h;
}

// wordsHash of played(0, false). Rendered first at 6b2b07f (the scalar decimator, the coefficients
// packed every call, the envelopes' phases gathered per lane), whose words the passes since kept;
// rebaked by analog-port ticket 11 for the amp velocity gain (adr.h ampVelocityGain), and again for
// the key byte through the ARM curve (adr.h keyByteOf), and by ticket 15 for the amp envelope's
// VELOCITY at its firmware default 0, not 3 (adr.h kAmpVelocityDefault; with 3 the passage is
// dbd103e9831cca6f still), and by ticket 19 for the voice allocation: the passage reaches 48
// voices, and steals by the ARM's score (voice_pool.h) where the engine took the oldest of 46, and a
// second note-on of a held key no longer takes a voice (60a3597edac574a0 without that rule alone).
// The layer PAN at 0 is 1 exactly on both channels and moves no word (panGains, checked below).
// Rebaked by ticket 20 (f077cb9b73d73d4c before) for the DRIVE block: the passage plays LP24 at
// DRIVE 0, whose record passes the identity curve, so the amp level now multiplies before it, as
// V, and each sample is the block's: FIX(x V / 2, 31), its Q31 clip at |x V| >= 2, times 2, the
// register stored truncated, where it was the float product of the sample, the level and the
// velocity gain. The ladder's own
// gains, the ticket's other change, do not reach this LP24 passage.
// Rebaked on 2026-12-16 (b312c8d5755742fc before) for the steals: the stolen voice fades out
// and the new one starts after it. With AnalogSection::kill stopping the voice at once, the words
// are still the ones before.
// And again that day (2504cf2020a03146 before) when the velocity stopped scaling the amp's attack (adr.h).
// And again (7598d1a28582f7aa before) for the wave's level, its P[16] without the 1.6 (wave_level.h): the
// passage is the one before x 0.625, and with the old table back it is the one before word for word.
// Rebake it only in a commit that means to change the sound, and say so in that commit.
constexpr std::uint64_t kPassageWordsHash = 0x7da88e7e4b7c74d2ull;

struct NamedType {
    s::FilterType type;
    const char* name;
};
constexpr NamedType kTypes[] = {{s::FilterType::Lp12, "LP12"},  {s::FilterType::Lp24, "LP24"},
                                {s::FilterType::Ladder, "LP M"}, {s::FilterType::LpHp, "LP+HP"},
                                {s::FilterType::Bp, "BP"},       {s::FilterType::Hp, "HP"}};

// The section's left channel for `notes`, rendered in uneven slices.
// `right`: the right channel into it. `lanes`: the notes' lane switch, played as the arpeggiator's
// steps (trigger) unless both.
std::vector<float> sectionNotes(const s::AnalogSection::Settings& set, const std::vector<int>& notes, int key,
                                int frames, const s::WaveBank* bank = nullptr, float wheel = 0.0f,
                                std::vector<float>* right = nullptr, unsigned lanes = s::kLanesBoth,
                                const s::w2::WaveTableImage* w2Tables = nullptr) {
    const auto section = std::make_unique<s::AnalogSection>();
    section->prepare();
    if (bank != nullptr) section->setWaveBank(*bank);
    if (w2Tables != nullptr) section->setW2Tables(*w2Tables);
    section->set(set);
    section->setControllers(wheel, 0.0f, 0.0f);
    for (int note : notes) lanes == s::kLanesBoth ? section->noteOn(note, key) : section->trigger(note, key, lanes);
    std::vector<float> l(std::size_t(frames), 0.0f), r(std::size_t(frames), 0.0f);
    for (int done = 0, step = 1; done < frames; done += step, step = step % 29 + 3)
        section->render(l.data() + done, r.data() + done, std::min(step, frames - done));
    if (right != nullptr) *right = r;
    return l;
}

// Four voices of one group, ENV AMT at 0 (so each lane's index holds and its
// coefficients are kept), the resonance and then the type changed every 100
// calls; against four float voices that build their coefficients every call
// (the group's other lanes stay idle).
// `stale` keeps the reference on the first resonance: the calibration.
int keptCoefsOff(bool stale) {
    constexpr double rate = s::AnalogSection::kStageRate;
    const int notes[4] = {40, 52, 64, 76};
    s::AnalogVoices group;
    struct Ref {
        s::SubOsc0 osc;
        s::Filter filter;
        s::AmpAdr amp;
    } ref[4];
    for (int k = 0; k < 4; ++k) {
        group.start(k, notes[k], 100, {}, rate);
        ref[k].amp.noteOn(0, 64, 25);
    }
    bool on[s::AnalogVoices::kLanes];
    for (bool& o : on) o = true;
    int off = 0;
    for (int call = 0; call < 1200; ++call) {
        s::FilterSettings f;
        const auto type = call < 600 ? s::FilterType::Lp24 : s::FilterType::Ladder;
        f.baseIndex = 80.0f;
        const float res = stale ? 0.1f : 0.1f + 0.1f * float((call / 100) % 6);
        f.res = s::FilterRes::make(type, s::TablePos::fromValue(s::resonancePosition(res)));
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, on, on, f, {.wave = subOsc0(), .shape = kShape}, level);
        const auto want = s::FilterRes::make(type, s::TablePos::fromValue(s::resonancePosition(0.1f + 0.1f * float((call / 100) % 6))));
        for (int k = 0; k < 4; ++k) {
            float b[4];
            ref[k].osc.process(b, s::AnalogVoices::noteDt(notes[k], rate), kShape);
            for (float& x : b) x = x * s::selectedLevel(subOsc0());   // the voice's level, before the filter
            const float index = f.baseIndex + s::kbdTrackSemitones(0, notes[k]);
            const auto co = s::FilterCoefs::make(s::stageR(type, index), want);
            ref[k].filter.process(b, co);
            const float l = ref[k].amp.pass(true);
            // the type moves mid-note: the record follows it, the curve stays LP24's (the note-on's)
            for (int i = 0; i < 4; ++i)
                off += std::bit_cast<std::uint32_t>(v[i].lane(k)) != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, type));
        }
    }
    return off;
}

// What w2StageOff's reference leaves out, each a calibration of the comparison.
enum class W2Spoil { none, noTune, levelRow, phaseKept, nextTable, tableKept, unbound, noShape, noModulation };

// W2 ANALOG's saw, the position of bank 0 wave 2.
constexpr int kW2SawAt = s::kW2Saw - s::kFirstW2;

// OSC TYPE W2 through the voice, both channels: ANALOG's wave at position `wave` (the
// saw, wave2-port ticket 88; the other bank 0 waves, ticket 93: DUAL at 3, ignored), or with `tables`
// WAVE TABLE's table `wave` (ticket 90, DUAL at 3: ignored); every lane on the next wave from call
// 300. Four lanes, one with a tune, lane 1 taken by a new note after 300 calls, OSC CTRL and its
// modulations moving every call. Against, per lane, a fresh w2::Oscillator under the wave's words
// (w2::bank0Wave) or table, its key on, stepped at w2::Pitch::voiceIncrement of the lane's key and
// tune, a w2::Control per lane on OSC CTRL's CC 38 word and its F8 term (ticket 95: the osc ADR's level
// through a w2::EnvAmount settled at boot, ENV AMT 20 steps, depths 0 / -1; the LFO offset; both depths
// 1), its words read as the routine reads them (setControl), no level factor,
// then its lane 0 through a filter on the left and its lane 1 through one on the right, and the amp
// as keptCoefsOff's reference.
int w2StageOff(W2Spoil spoil, const s::w2::WaveTableImage* tables = nullptr, int wave = kW2SawAt,
               const s::w2::WaveTableImage* analogTables = nullptr) {
    constexpr double rate = s::AnalogSection::kStageRate;
    const int count = tables != nullptr ? s::w2::kWaveTables : s::kW2AnalogWaves;
    const auto waveNow = [&] { return s::selectedWave(s::kTypeW2, tables != nullptr ? 1 : 0, wave); };
    const auto setWave = [&](s::w2::Oscillator& osc) {
        const int at = spoil == W2Spoil::nextTable ? (wave + 1) % count : wave;
        if (tables != nullptr) {
            osc.setRoutine(s::w2::Oscillator::Routine::WaveTable);
            osc.setWaveTable(tables->tables[std::size_t(at)], tables->interpolation);
            return;
        }
        s::w2::OscWords words;
        s::w2::bank0Wave(s::kW2Analog[at], words);
        words.applyTo(osc);
        if (words.table >= 0 && analogTables != nullptr)   // waves 41, 42, 44 (ticket 94)
            osc.setWaveTable(analogTables->tables[std::size_t(words.table)], analogTables->interpolation);
    };
    const auto fresh = [&] {
        s::w2::Oscillator osc;
        setWave(osc);
        if (spoil != W2Spoil::unbound) osc.noteOn();
        return osc;
    };
    const int notes[4] = {36, 52, 64, 96};
    const double tunes[4] = {0.0, 0.0, 0.0, 7.25};
    s::AnalogVoices group;
    struct Ref {
        s::w2::Oscillator osc;
        s::w2::Control control;
        s::OscAdr oscEnv;
        s::w2::EnvAmount amount{false, 0.0f};
        s::Filter filter[2];   // the left channel's lane 0, the right's lane 1
        s::AmpAdr amp;
        int note = 0;
        double tune = 0.0;
    } ref[4];
    constexpr float kEnvSteps = 20.0f;
    for (int k = 0; k < 4; ++k) {
        group.start(k, notes[k], 100, {}, rate, true, tunes[k]);
        ref[k].amp.noteOn(0, 64, 25);
        ref[k].oscEnv.noteOn(0, 64, 25);
        ref[k].osc = fresh();
        ref[k].note = notes[k], ref[k].tune = spoil == W2Spoil::noTune ? 0.0 : tunes[k];
    }
    bool on[s::AnalogVoices::kLanes];
    for (bool& o : on) o = true;
    s::FilterSettings f;
    f.baseIndex = 80.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.1f)));
    const float level = spoil == W2Spoil::levelRow ? s::waveLevel(s::LevelRow::Fm) : 1.0f;
    int off = 0;
    for (int call = 0; call < 600; ++call) {
        if (call == 300) {
            wave = (wave + 1) % count;
            if (spoil != W2Spoil::tableKept)
                for (Ref& x : ref) setWave(x.osc);
            group.start(1, 60, 100, {}, rate);
            if (spoil != W2Spoil::phaseKept) ref[1].osc = fresh();
            ref[1].filter[0] = ref[1].filter[1] = s::Filter{};
            ref[1].amp = s::AmpAdr{};
            ref[1].amp.noteOn(0, 64, 25);
            ref[1].oscEnv = s::OscAdr{};
            ref[1].oscEnv.noteOn(0, 64, 25);
            ref[1].note = 60;
        }
        s::FV v[4], y[4];
        float lvl[s::AnalogVoices::kLanes];
        // OSC CTRL, the osc envelope's ENV AMT on it and the LFO's shape offset all moving
        const float knob = float(call % 5) / 4.0f;
        const bool saw = tables == nullptr && waveNow() == s::kW2Saw;
        const float lfo = 0.5f * float(call % 3);
        group.process(v, on, on, f, {.wave = waveNow(), .w2Tables = tables != nullptr ? tables : analogTables, .shape = knob, .envSteps = kEnvSteps, .dual = saw ? 0 : 3},
                      lvl, {.shape = lfo}, y);
        for (int k = 0; k < 4; ++k) {
            Ref& x = ref[k];
            x.control.setBase(s::w2::Control::baseWord(spoil == W2Spoil::noShape ? 0.0 : 127.0 * knob));
            x.control.setDepths(0x3F800000u, 0x3F800000u);
            if (spoil == W2Spoil::noModulation) x.control.step();
            else x.control.step(lfo, x.amount.out());
            x.amount.set(kEnvSteps / 60.0f, 0.0f, -1.0f);
            x.amount.step(double(x.oscEnv.pass(true)));
            for (int l = 0; l < 2; ++l) x.osc.setControl(l, x.control.control(), x.control.shape(), x.control.second());
            const auto& smp = x.osc.step(s::w2::Pitch::voiceIncrement(x.note, x.tune));
            const auto co = s::FilterCoefs::make(s::stageR(f.res.type, f.baseIndex + s::kbdTrackSemitones(0, x.note)), f.res);
            const float l = x.amp.pass(true);
            for (int c = 0; c < 2; ++c) {
                float b[4];
                for (int i = 0; i < 4; ++i) b[i] = smp[std::size_t(c)][std::size_t(i)] * level;
                x.filter[c].process(b, co);
                for (int i = 0; i < 4; ++i)
                    off += std::bit_cast<std::uint32_t>((c == 0 ? v : y)[i].lane(k))
                           != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, f.res.type));
            }
        }
    }
    return off;
}

// W2 FM (wave2-port ticket 96) through the voice: four lanes on W2 CAT `cat` (2.., an FM category) at
// WAVE `pos`, with `bank`'s words, against per lane w2::Oscillator under bank 1 wave `refWave`'s words,
// its key on, stepped at the pitch sum of the lane's key and tune (setPitchSum, the key offset as the
// wave's words say, or kept: `keepOffset`), OSC CTRL and its F8 term as w2StageOff's; lane 0 through a
// filter on the left, lane 1 on the right. Without `bank` the voice must be silent: the count of
// nonzero words then. `env`: the osc envelope's ATTACK, DECAY and RELEASE knobs, and from call
// `keyOff` the keys are released (the osc and amp envelopes into their release). `refWave` another
// wave's, `keepOffset`, and `refEnvSteps` (the reference's ENV AMT steps, else kEnvSteps): the
// calibrations.
int w2FmOff(const s::w2::FmBank* bank, int cat, int pos, int refWave, bool keepOffset = false,
            s::AdrBytes env = {}, int keyOff = 400, float refEnvSteps = -1.0f) {
    constexpr double rate = s::AnalogSection::kStageRate;
    const int wave = s::selectedWave(s::kTypeW2, cat, pos);
    const int notes[4] = {36, 52, 64, 96};
    const double tunes[4] = {0.0, 0.0, 0.0, 7.25};
    s::AnalogVoices group;
    struct Ref {
        s::w2::Oscillator osc;
        s::w2::Control control;
        s::OscAdr oscEnv;
        s::w2::EnvAmount amount{false, 0.0f};
        s::Filter filter[2];
        s::AmpAdr amp;
    } ref[4];
    const s::w2::OscWords* words = bank != nullptr ? &bank->waves[std::size_t(refWave)] : nullptr;
    constexpr float kEnvSteps = 20.0f;
    const float refSteps = refEnvSteps < 0.0f ? kEnvSteps : refEnvSteps;
    bool on[s::AnalogVoices::kLanes], gate[s::AnalogVoices::kLanes];
    for (bool& o : on) o = true;
    s::FilterSettings f;
    f.baseIndex = 80.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.1f)));
    int off = 0;
    for (int call = 0; call < 400; ++call) {
        s::FV v[4], y[4];
        float lvl[s::AnalogVoices::kLanes];
        const float knob = float(call % 5) / 4.0f, lfo = 0.5f * float(call % 3);
        const bool held = call < keyOff;
        for (bool& g : gate) g = held;
        const s::OscSettings o{.wave = wave, .w2Fm = bank, .shape = knob, .envSteps = kEnvSteps};
        group.process(v, gate, on, f, o, lvl, {.shape = lfo}, y);
        for (int k = 0; k < 4; ++k) {
            Ref& x = ref[k];
            x.control.setBase(s::w2::Control::baseWord(127.0 * knob));
            x.control.setDepths(0x3F800000u, 0x3F800000u);
            x.control.step(lfo, x.amount.out());
            x.amount.set(refSteps / 60.0f, 0.0f, -1.0f);
            x.amount.step(double(x.oscEnv.pass(held)));
            if (call == 0) {   // the voice decodes the wave at its first call (no lane sounding); the key on reads it
                group.start(k, notes[k], 100, {.osc = env}, rate, true, tunes[k]);
                x.amp.noteOn(0, 64, 25);
                x.oscEnv.noteOn(env.attack, env.decay, env.release);
                if (words != nullptr) words->applyTo(x.osc);
                x.osc.noteOn();
                continue;
            }
            if (words == nullptr) {
                for (int i = 0; i < 4; ++i) off += (v[i].lane(k) != 0.0f) + (y[i].lane(k) != 0.0f);
                continue;
            }
            for (int l = 0; l < 2; ++l) x.osc.setControl(l, x.control.control(), x.control.shape(), x.control.second());
            const std::int32_t sum = s::w2::Pitch::voiceSum(notes[k], tunes[k], keepOffset || words->pitchKeyOffset);
            for (int l = 0; l < 2; ++l) x.osc.setPitchSum(l, sum);
            const auto& smp = x.osc.step(s::w2::Pitch::incrementOf(sum));
            const auto co = s::FilterCoefs::make(s::stageR(f.res.type, f.baseIndex + s::kbdTrackSemitones(0, notes[k])), f.res);
            const float l = x.amp.pass(held);
            for (int c = 0; c < 2; ++c) {
                float b[4];
                for (int i = 0; i < 4; ++i) b[i] = smp[std::size_t(c)][std::size_t(i)];
                x.filter[c].process(b, co);
                for (int i = 0; i < 4; ++i)
                    off += std::bit_cast<std::uint32_t>((c == 0 ? v : y)[i].lane(k))
                           != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, f.res.type));
            }
        }
    }
    return off;
}

// DUAL (wave2-port ticket 89) through the voice, both channels: three lanes at dual mode `dual`
// against, per lane, w2::Oscillator with w2::dualRecord's record, its lane 0 through a filter on the
// left and its lane 1 through one on the right. From call 300 the held notes play mode `then`.
// `refDual`, `swapped`, `kept` (the reference misses the change): the calibrations.
int w2DualOff(int dual, int refDual, bool swapped = false, int then = -1, bool kept = false) {
    const int notes[3] = {36, 60, 96};
    s::AnalogVoices group;
    struct Ref {
        s::w2::Oscillator osc;
        s::Filter filter[2];
        s::AmpAdr amp;
    } ref[3];
    bool on[s::AnalogVoices::kLanes] = {true, true, true};
    for (int k = 0; k < 3; ++k) {
        group.start(k, notes[k], 100, {}, s::AnalogSection::kStageRate);
        ref[k].osc.set(s::w2::dualRecord(refDual));
        ref[k].amp.noteOn(0, 64, 25);
    }
    s::FilterSettings f;
    f.baseIndex = 80.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.1f)));
    int off = 0;
    for (int call = 0; call < 600; ++call) {
        if (call == 300 && then >= 0) {
            dual = then;
            if (!kept)
                for (Ref& x : ref) x.osc.set(s::w2::dualRecord(then));
        }
        s::FV v[2][4];
        float lvl[s::AnalogVoices::kLanes];
        group.process(v[0], on, on, f, {.wave = s::kW2Saw, .dual = dual}, lvl, {}, v[1]);
        for (int k = 0; k < 3; ++k) {
            const auto smp = ref[k].osc.step(s::w2::Pitch::voiceIncrement(notes[k], 0.0));
            const auto co = s::FilterCoefs::make(s::stageR(f.res.type, f.baseIndex + s::kbdTrackSemitones(0, notes[k])), f.res);
            const float l = ref[k].amp.pass(true);
            for (int c = 0; c < 2; ++c) {
                float b[4];
                for (int i = 0; i < 4; ++i) b[i] = smp[std::size_t(swapped ? 1 - c : c)][std::size_t(i)];
                ref[k].filter[c].process(b, co);
                for (int i = 0; i < 4; ++i)
                    off += std::bit_cast<std::uint32_t>(v[c][i].lane(k))
                           != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, f.res.type));
            }
        }
    }
    return off;
}

// The pitch in Hz of OSC TYPE W2's Saw through the section (wave2-port ticket 88), or with `tables` of a
// wave table: the mean period
// of the left channel's rising crossings of 0 over its last half second, LP24 low enough to leave
// one crossing a cycle. The section's output is at F.
double w2Hz(int note, const s::w2::WaveTableImage* tables = nullptr, int table = kW2SawAt) {
    const double rate = fx::sharc::kFirmwareRateHz;
    const int frames = int(rate), from = frames / 2;
    s::AnalogSection::Settings set;
    set.osc.wave = s::selectedWave(s::kTypeW2, tables != nullptr ? 1 : 0, table);
    set.filterType = s::FilterType::Lp24;
    set.cutoffKnob = 40;
    const auto x = sectionNotes(set, {note}, 100, frames, nullptr, 0.0f, nullptr, s::kLanesBoth, tables);
    double first = -1.0, last = -1.0;
    int cycles = -1;
    for (int i = from; i + 1 < frames; ++i) {
        const double a = x[std::size_t(i)], b = x[std::size_t(i) + 1];
        if (!(a <= 0.0 && b > 0.0)) continue;
        last = i + a / (a - b);
        if (++cycles == 0) first = last;
    }
    return cycles > 0 ? cycles * rate / (last - first) : 0.0;
}

// A lane taken by a new note after 300 calls of another: from its start it is
// a float voice from rest, so every state word of the lane was cleared.
// `dirtyOsc` keeps the reference's oscillator phase running on: the calibration.
int reusedLaneOff(bool dirtyOsc) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    for (int k = 0; k < 4; ++k) group.start(k, 45 + 7 * k, 100, {.filter = {.attack = 30}}, rate);
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.envAmount = 30;
    f.res = s::FilterRes::make(s::FilterType::Ladder, s::TablePos::fromValue(s::resonancePosition(0.8f)));
    bool on[s::AnalogVoices::kLanes];
    for (bool& o : on) o = true;
    s::FV v[4];
    float level[s::AnalogVoices::kLanes];
    s::SubOsc0 osc;   // the reference, for lane 2's second note
    s::Filter filter;
    s::AmpAdr amp;
    s::FilterAdr env;
    for (int call = 0; call < 300; ++call) {
        group.process(v, on, on, f, {.wave = subOsc0(), .shape = kShape}, level);
        float scratch[4];
        if (dirtyOsc) osc.process(scratch, s::AnalogVoices::noteDt(59, rate), kShape);
    }
    group.start(2, 70, 90, {.filter = {.attack = 10}}, rate);
    amp.noteOn(0, 64, 25);
    env.noteOn(10, 64, 25);
    int off = 0;
    for (int call = 0; call < 300; ++call) {
        group.process(v, on, on, f, {.wave = subOsc0(), .shape = kShape}, level);
        float b[4];
        osc.process(b, s::AnalogVoices::noteDt(70, rate), kShape);
        for (float& x : b) x = x * s::selectedLevel(subOsc0());   // the voice's level, before the filter
        const float index = f.baseIndex + s::kbdTrackSemitones(0, 70) + s::envSemitones(f.envAmount, env.pass(true));
        const auto co = s::FilterCoefs::make(s::stageR(f.res.type, index), f.res);
        filter.process(b, co);
        const float l = amp.pass(true);
        for (int i = 0; i < 4; ++i)
            off += std::bit_cast<std::uint32_t>(v[i].lane(2))
                   != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 90, f.res.type, 0, f.res.type));
    }
    return off;
}

// One live lane, 5, its filter envelope moving, among lanes that rebuild nothing (not live): its
// coefficients reach the registers whenever it alone rebuilds them. Against a float voice.
int loneLaneOff() {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    group.start(5, 57, 100, {.filter = {.attack = 30, .decay = 50}}, rate);
    s::FilterSettings f;
    f.baseIndex = 70.0f;
    f.envAmount = 60;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.5f)));
    bool gates[s::AnalogVoices::kLanes], live[s::AnalogVoices::kLanes] = {};
    for (bool& g : gates) g = true;
    live[5] = true;
    s::SubOsc0 osc;
    s::Filter filter;
    s::AmpAdr amp;
    s::FilterAdr env;
    amp.noteOn(0, 64, 25);
    env.noteOn(30, 50, 25);
    int off = 0;
    for (int call = 0; call < 400; ++call) {
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, gates, live, f, {.wave = subOsc0(), .shape = kShape}, level);
        float b[4];
        osc.process(b, s::AnalogVoices::noteDt(57, rate), kShape);
        for (float& x : b) x = x * s::selectedLevel(subOsc0());
        const float index = f.baseIndex + s::kbdTrackSemitones(0, 57) + s::envSemitones(f.envAmount, env.pass(true));
        const auto co = s::FilterCoefs::make(s::stageR(f.res.type, index), f.res);
        filter.process(b, co);
        const float l = amp.pass(true);
        for (int i = 0; i < 4; ++i)
            off += std::bit_cast<std::uint32_t>(v[i].lane(5)) != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, f.res.type));
    }
    return off;
}

// SUSTAIN set (ticket 24): lane 3's amp level is the Wave 2's ADSR (w2_env.h) step for step, and
// its filter envelope's the Wave 2's second envelope (attack stopping at 1), while lane 6, both
// SUSTAINs OFF, keeps the Stage 4's ADRs. The amp's SUSTAIN moves from 32 to 0 under the held key at
// call 300, lane 3 is retriggered at call 400 from its level (MONO's new note), its key off is at
// call 500, before that call's step. Calibrations, which must miss: lane 3 against the Stage 4's
// chain, and against an ADSR SUSTAIN never reached. Returns the levels off.
// OSC ENV MODE (ticket 24): lane 1 at AD and lane 2 at AR run the Wave 2's mod envelope (w2_env.h
// AdEnv, AD on the DECAY dial, AR on RELEASE), lane 4 at OFF the Stage 4's ADR, key off at call
// 300. `swapped` checks lane 1 against the AR reference and lane 2 against the AD one: the
// calibration, which must miss. Returns the levels off.
int oscModeLevelsOff(bool swapped) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    const s::AdrBytes osc{.attack = 10, .decay = 30, .release = 40};
    group.start(1, 60, 100, {.osc = osc, .oscEnvMode = s::VoiceAdrs::kOscEnvAd}, rate);
    group.start(2, 62, 100, {.osc = osc, .oscEnvMode = s::VoiceAdrs::kOscEnvAr}, rate);
    group.start(4, 64, 100, {.osc = osc}, rate);
    bool gates[s::AnalogVoices::kLanes] = {}, live[s::AnalogVoices::kLanes] = {};
    for (const int k : {1, 2, 4}) gates[k] = live[k] = true;
    s::w2::AdEnv ad, ar;
    ad.set({osc.attack, osc.decay, false});
    ar.set({osc.attack, osc.release, true});
    ad.noteOn();
    ar.noteOn();
    s::OscAdr stage4;
    stage4.noteOn(osc.attack, osc.decay, osc.release);
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    int off = 0;
    for (int call = 0; call < 700; ++call) {
        if (call == 300) {
            gates[1] = gates[2] = gates[4] = false;
            ad.noteOff();
            ar.noteOff();
        }
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, gates, live, f, {.wave = subOsc0(), .shape = kShape}, level);
        const float a = ad.step(), r = ar.step();
        const auto bits = [](float x) { return std::bit_cast<std::uint32_t>(x); };
        off += bits(group.oscEnv.y[1]) != bits(swapped ? r : a);
        off += bits(group.oscEnv.y[2]) != bits(swapped ? a : r);
        off += bits(group.oscEnv.y[4]) != bits(stage4.pass(gates[4]));
    }
    return off;
}

enum class SustainRef { wave2, unmoved, stage4 };
int sustainLevelsOff(SustainRef ref) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    const s::AdrBytes adr{.attack = 10, .decay = 10, .release = 40};
    const s::AdrBytes fadr{.attack = 5, .decay = 20, .release = 30};
    group.start(3, 60, 100, {.amp = adr, .filter = fadr, .ampSustain = 32, .filterSustain = 96}, rate);
    group.start(6, 64, 100, {.amp = adr, .filter = fadr}, rate);
    bool gates[s::AnalogVoices::kLanes] = {}, live[s::AnalogVoices::kLanes] = {};
    gates[3] = gates[6] = live[3] = live[6] = true;
    s::w2::AdsrEnv w2;
    w2.set({adr.attack, adr.decay, 32, adr.release});
    w2.settleSustain();
    w2.noteOn();
    s::w2::AdsrEnv w2f(false);
    w2f.set({fadr.attack, fadr.decay, 96, fadr.release});
    w2f.settleSustain();
    w2f.noteOn();
    s::FilterAdr fstage4[2];
    fstage4[0].noteOn(fadr.attack, fadr.decay, fadr.release);
    fstage4[1].noteOn(fadr.attack, fadr.decay, fadr.release);
    s::AmpAdr stage4[2];
    stage4[0].noteOn(adr.attack, adr.decay, adr.release);
    stage4[1].noteOn(adr.attack, adr.decay, adr.release);
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    int off = 0;
    for (int call = 0; call < 900; ++call) {
        if (call == 300) {
            group.setSustain(0, s::VoiceAdrs::kSustainOff);
            if (ref != SustainRef::unmoved) w2.setSustain(0);
        }
        if (call == 400) {
            group.start(3, 62, 100, {.amp = adr, .filter = fadr, .ampSustain = 0, .filterSustain = 96}, rate, false);
            w2.noteOn();
            w2f.startAt(0.0f);   // the filter envelope starts from rest
            w2f.noteOn();
        }
        if (call == 500) {
            gates[3] = gates[6] = false;
            w2.noteOff();
            w2f.noteOff();
        }
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, gates, live, f, {.wave = subOsc0(), .shape = kShape}, level);
        w2.step();
        w2f.step();
        const float lane3 = ref == SustainRef::stage4 ? stage4[0].pass(gates[3]) : w2.gain();
        const float filter3 = ref == SustainRef::stage4 ? fstage4[0].pass(gates[3]) : w2f.gain();
        off += std::bit_cast<std::uint32_t>(group.filterEnv.y[3]) != std::bit_cast<std::uint32_t>(filter3);
        off += std::bit_cast<std::uint32_t>(group.filterEnv.y[6]) != std::bit_cast<std::uint32_t>(fstage4[1].pass(gates[6]));
        off += std::bit_cast<std::uint32_t>(level[3]) != std::bit_cast<std::uint32_t>(lane3);
        off += std::bit_cast<std::uint32_t>(level[6]) != std::bit_cast<std::uint32_t>(stage4[1].pass(gates[6]));
    }
    return off;
}

// TRANSIENT (wave2-port ticket 68): a lane whose note set it runs the Wave 2's amp envelope with
// the fast attack and its boost, a lane without it the plain one; both filter envelopes stay plain
// (the Wave 2's second envelope never reads the fast attack). Against w2::AdsrEnv. `ignoreFast`
// takes the plain amp envelope for the TRANSIENT lane: the calibration. `peak`: the TRANSIENT
// lane's highest level. Once the TRANSIENT lane's gain passes 1 (the boost on),
// a second key restarts it without rest (MONO's retrigger): it continues from 1, not
// from the boosted gain. `retrigger`: the call that happened at, -1 if none.
int transientLevelsOff(bool ignoreFast, float& peak, int& retrigger) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    const s::AdrBytes adr{.attack = 4, .decay = 0, .release = 20};   // ceiling 3.2: a start above 1 shows
    const s::AdrBytes fadr{.attack = 0, .decay = 20, .release = 30};
    const s::VoiceAdrs fast{.amp = adr, .filter = fadr, .ampSustain = 100, .filterSustain = 90, .ampFast = true};
    s::VoiceAdrs plain = fast;
    plain.ampFast = false;
    group.start(3, 60, 100, fast, rate);
    group.start(6, 64, 100, plain, rate);
    bool gates[s::AnalogVoices::kLanes] = {}, live[s::AnalogVoices::kLanes] = {};
    gates[3] = gates[6] = live[3] = live[6] = true;
    s::w2::AdsrEnv amp[2], filter[2] = {s::w2::AdsrEnv(false), s::w2::AdsrEnv(false)};
    for (int i = 0; i < 2; ++i) {
        amp[i].set({adr.attack, adr.decay, 100, adr.release, i == 0 && !ignoreFast});
        amp[i].settleSustain();
        amp[i].noteOn();
        filter[i].set({fadr.attack, fadr.decay, 90, fadr.release});
        filter[i].settleSustain();
        filter[i].noteOn();
    }
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    const auto bits = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    int off = 0;
    peak = 0.0f;
    retrigger = -1;
    for (int call = 0; call < 600; ++call) {
        if (retrigger < 0 && amp[0].gain() > 1.0f) {   // attack 4: a boost up to 2.07
            retrigger = call;
            group.start(3, 62, 100, fast, rate, false);
            amp[0].startAt(std::min(amp[0].gain(), 1.0f));
            amp[0].noteOn();
            filter[0].startAt(0.0f);   // the filter envelope starts from rest
            filter[0].noteOn();
        }
        if (call == 500) {
            gates[3] = gates[6] = false;
            for (int i = 0; i < 2; ++i) amp[i].noteOff(), filter[i].noteOff();
        }
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, gates, live, f, {.wave = subOsc0(), .shape = kShape}, level);
        for (int i = 0; i < 2; ++i) amp[i].step(), filter[i].step();
        off += bits(level[3]) != bits(amp[0].gain());
        off += bits(level[6]) != bits(amp[1].gain());
        off += bits(group.filterEnv.y[3]) != bits(filter[0].gain());
        off += bits(group.filterEnv.y[6]) != bits(filter[1].gain());
        peak = std::max(peak, level[3]);
    }
    return off;
}

// A held note's amp level, once it has begun to fall, never rises again: every attack, decay and
// SUSTAIN below (OFF, the Stage 4's ADR; a value, the Wave 2's ADSR) with and without TRANSIENT
// and the key-on start, 1.8 s each. Returns the largest rise; `raised` lifts SUSTAIN from 20 to 100
// under the held key, the calibration.
float heldLevelRise(bool raised, int& notes) {
    constexpr int kWidth = s::AnalogVoices::kLanes;
    std::vector<s::VoiceAdrs> all;
    for (const int attack : {0, 10, 25, 60, 90})
        for (const int decay : {0, 20, 50, 64, 100, 127})
            for (const int sustain : {s::VoiceAdrs::kSustainOff, 0, 32, 64, 100, 127})
                for (const bool fast : {false, true})
                    for (const bool flag : {false, true})
                        all.push_back({.amp = {.attack = attack, .decay = decay, .release = 30},
                                       .ampSustain = sustain, .ampFast = fast, .startFlag = flag});
    if (raised) all = {{.amp = {.attack = 0, .decay = 30, .release = 30}, .ampSustain = 20}};
    notes = int(all.size());
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    float most = 0.0f;
    for (std::size_t first = 0; first < all.size(); first += std::size_t(kWidth)) {
        s::AnalogVoices group;
        bool live[kWidth] = {}, fell[kWidth] = {};
        float last[kWidth] = {};
        for (int k = 0; k < kWidth && first + std::size_t(k) < all.size(); ++k) {
            group.start(k, 48 + k, 100, all[first + std::size_t(k)], s::AnalogSection::kStageRate);
            live[k] = true;
        }
        for (int call = 0; call < 40000; ++call) {
            if (raised && call == 20000) group.setSustain(100, s::VoiceAdrs::kSustainOff);
            s::FV v[4];
            float level[kWidth];
            group.process(v, live, live, f, {.wave = subOsc0(), .shape = kShape}, level);
            for (int k = 0; k < kWidth; ++k) {
                if (!live[k]) continue;
                fell[k] = fell[k] || level[k] < last[k];
                if (fell[k]) most = std::max(most, level[k] - last[k]);
                last[k] = level[k];
            }
        }
    }
    return most;
}

// The key-on start flag (wave2-port tickets 67, 72): a lane whose note set it, attack 0, starts
// its amp envelope at 0.9 and its filter envelope at 1, a lane without it from 0; both run the
// Wave 2's ADSR (SUSTAIN set). Against w2::AdsrEnv. `ignoreFlag` takes the flag off the
// reference's lane: the calibration. `ampOnly` gives the flag to the reference's amp
// envelope alone: a filter envelope that missed it shows.
int startFlagLevelsOff(bool ignoreFlag, bool ampOnly) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    const s::AdrBytes adr{.attack = 0, .decay = 30, .release = 20};
    const s::AdrBytes fadr{.attack = 0, .decay = 20, .release = 30};
    const s::VoiceAdrs flagged{.amp = adr, .filter = fadr, .ampSustain = 100, .filterSustain = 90, .startFlag = true};
    s::VoiceAdrs plain = flagged;
    plain.startFlag = false;
    group.start(3, 60, 100, flagged, rate);
    group.start(6, 64, 100, plain, rate);
    bool gates[s::AnalogVoices::kLanes] = {}, live[s::AnalogVoices::kLanes] = {};
    gates[3] = gates[6] = live[3] = live[6] = true;
    s::w2::AdsrEnv amp[2], filter[2] = {s::w2::AdsrEnv(false), s::w2::AdsrEnv(false)};
    for (int i = 0; i < 2; ++i) {
        const bool flag = i == 0 && !ignoreFlag;
        amp[i].set({adr.attack, adr.decay, 100, adr.release, false, flag});
        amp[i].settleSustain();
        amp[i].noteOn();
        filter[i].set({fadr.attack, fadr.decay, 90, fadr.release, false, flag && !ampOnly});
        filter[i].settleSustain();
        filter[i].noteOn();
    }
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    const auto bits = [](float x) { return std::bit_cast<std::uint32_t>(x); };
    int off = 0;
    for (int call = 0; call < 300; ++call) {
        if (call == 200) {
            gates[3] = gates[6] = false;
            for (int i = 0; i < 2; ++i) amp[i].noteOff(), filter[i].noteOff();
        }
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, gates, live, f, {.wave = subOsc0(), .shape = kShape}, level);
        for (int i = 0; i < 2; ++i) amp[i].step(), filter[i].step();
        off += bits(level[3]) != bits(amp[0].gain());
        off += bits(level[6]) != bits(amp[1].gain());
        off += bits(group.filterEnv.y[3]) != bits(filter[0].gain());
        off += bits(group.filterEnv.y[6]) != bits(filter[1].gain());
    }
    return off;
}

// DRIVE moved during a note (ticket 20): the gains follow at once, the curve stays the note-on's.
// One lane started at DRIVE 0 (the identity), DRIVE 2 from call 100, and a second lane started
// then (the curve). Against float voices. `relatch` takes the curve of the settings of the call
// for the first lane: the calibration.
int driveLatchOff(bool relatch) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    group.start(0, 60, 100, {}, rate);
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    bool on[s::AnalogVoices::kLanes] = {};
    on[0] = true;
    s::SubOsc0 osc[2];
    s::Filter filter[2];
    s::AmpAdr amp[2];
    amp[0].noteOn(0, 64, 25);
    int off = 0;
    for (int call = 0; call < 400; ++call) {
        if (call == 100) {
            f.drive = 2;
            group.start(1, 67, 100, {}, rate);
            amp[1].noteOn(0, 64, 25);
            on[1] = true;
        }
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, on, on, f, {.wave = subOsc0(), .shape = kShape}, level);
        for (int k = 0; k < 2 && on[k]; ++k) {
            const int note = k == 0 ? 60 : 67;
            float b[4];
            osc[k].process(b, s::AnalogVoices::noteDt(note, rate), kShape);
            for (float& x : b) x = x * s::selectedLevel(subOsc0());
            const auto co = s::FilterCoefs::make(s::stageR(f.res.type, f.baseIndex + s::kbdTrackSemitones(0, note)), f.res);
            filter[k].process(b, co);
            const float l = amp[k].pass(true);
            const int latched = k == 0 && !relatch ? 0 : 2;
            for (int i = 0; i < 4; ++i)
                off += std::bit_cast<std::uint32_t>(v[i].lane(k))
                       != std::bit_cast<std::uint32_t>(s::driveSample(
                           b[i], co.gainIn(), l * ampVel(100), s::kDriveA, s::driveRecord(f.res.type, f.drive, true),
                           co.gainOut, s::driveCurve(f.res.type, latched, true)));
        }
    }
    return off;
}

// Which stage plays each wave, written out here against the oscillator's own
// choice: kWaves's order, the firmware's category and index (SYNC 3 for SQUARE,
// sync.h), and SUPER 2..4 on their WAVE tables from `bank` (silent
// without one). Returns the waves whose words differ.
int dispatchOff(bool swapTwo, const s::WaveBank* bank) {
    int off = 0;
    for (int i = 0; i < int(std::size(s::kWaves)); ++i) {
        s::Oscillator osc;
        s::SubOsc0 sub;
        s::Pure0T<float> p0;
        s::Pure1T<float> p1;
        s::Pure2T<float> p2;
        s::PurePulseT<float> p3;   // PURE 3..5: one stage, its width from OSC CTRL (pure.h)
        s::Pure6T<float> p6;
        s::Misc0T<float> m0;
        s::Misc1T<float> m1;
        s::Misc2T<float> m2;
        m0.startLane(0);
        m2.startLane(0);
        s::Sync1T<float> y1;
        s::Sync2T<float> y2;
        s::Sync3T<float> y3;
        s::Sync4T<float> y4;
        s::Sync5T<float> y5;
        s::Sync6T<float> y6;
        s::Sync7T<float> y7;
        s::Sync8T<float> y8;
        s::Shape0T<float> s0;
        s::Shape1T<float> s1;
        s::Shape2T<float> s2;
        s::Shape3T<float> s3;
        s::Shape4T<float> s4;
        s::ShapeSine0T<float> n0;
        s::ShapeSine1T<float> n1;
        s::ShapeSine2T<float> n2;
        s::ShapeSine3T<float> n3;
        s::ShapeSine4T<float> n4;
        s::ShapeSine5T<float> n5;
        s::MultiT<float> mu(*s::stageWords(5, 0));
        s::Super0T<float> u0(*s::stageWords(6, 0));
        s::Super1T<float> u1(*s::stageWords(6, 1));
        s::Super24T<float> u24(*s::stageWords(6, 2));
        // the stage the firmware's (category, wave) names; HALF SINE (3, 3) and PARABOLIC (3, 4) swapped
        int which = s::kWaves[i].firmwareCat * 16 + s::kWaves[i].firmwareWave;
        if (swapTwo && (which == 3 * 16 + 3 || which == 3 * 16 + 4)) which ^= 7;
        bool differs = false;
        for (int call = 0; call < 200; ++call) {
            float got[4], want[4];
            const float dt = 0.0123f, shape = 0.37f;
            osc.select(i, 0);
            osc.process(got, dt, shape, bank);
            switch (which) {
                case 0 * 16 + 0: p0.process(want, dt, shape); break;
                case 0 * 16 + 1: p1.process(want, dt, shape); break;
                case 0 * 16 + 2: p2.process(want, dt, shape); break;
                case 0 * 16 + 3:
                case 0 * 16 + 4:
                case 0 * 16 + 5: p3.process(want, dt, s::pulseWidth(which % 16 - 3, shape)); break;
                case 0 * 16 + 6: p6.process(want, dt, shape); break;
                case 7 * 16 + 0: m0.process(want, dt, shape); break;
                case 7 * 16 + 1: m1.process(want, dt, shape); break;
                case 7 * 16 + 2: m2.process(want, dt, shape); break;
                case 1 * 16 + 0: sub.process(want, dt, shape); break;
                case 2 * 16 + 1: y1.process(want, dt, shape); break;
                case 2 * 16 + 2: y2.process(want, dt, shape); break;
                case 2 * 16 + 3: y3.process(want, dt, shape); break;
                case 2 * 16 + 4: y4.process(want, dt, shape); break;
                case 2 * 16 + 5: y5.process(want, dt, shape); break;
                case 2 * 16 + 6: y6.process(want, dt, shape); break;
                case 2 * 16 + 7: y7.process(want, dt, shape); break;
                case 2 * 16 + 8: y8.process(want, dt, shape); break;
                case 3 * 16 + 0: s0.process(want, dt, shape); break;
                case 3 * 16 + 1: s1.process(want, dt, shape); break;
                case 3 * 16 + 2: s2.process(want, dt, shape); break;
                case 3 * 16 + 3: s3.process(want, dt, shape); break;
                case 3 * 16 + 4: s4.process(want, dt, shape); break;
                case 4 * 16 + 0: n0.process(want, dt, shape); break;
                case 4 * 16 + 1: n1.process(want, dt, shape); break;
                case 4 * 16 + 2: n2.process(want, dt, shape); break;
                case 4 * 16 + 3: n3.process(want, dt, shape); break;
                case 4 * 16 + 4: n4.process(want, dt, shape); break;
                case 4 * 16 + 5: n5.process(want, dt, shape); break;
                case 5 * 16 + 0:
                case 5 * 16 + 1:
                case 5 * 16 + 2:
                case 5 * 16 + 3:
                case 5 * 16 + 4:
                case 5 * 16 + 5:   // MULTI on its wave's words
                    mu.words = s::stageWords(5, which % 16);
                    mu.process(want, dt, shape);
                    break;
                case 6 * 16 + 0: u0.process(want, dt, shape); break;
                case 6 * 16 + 1: u1.process(want, dt, shape); break;
                case 6 * 16 + 2:
                case 6 * 16 + 3:
                case 6 * 16 + 4:   // SUPER 2..4 on their tables, or silent
                    if (bank == nullptr) {
                        for (float& w : want) w = 0.0f;
                        break;
                    }
                    u24.words = s::stageWords(6, which % 16);
                    u24.table = bank->view(s::kWaves[i].waveTable);
                    u24.process(want, dt, shape);
                    break;
                default: for (float& w : want) w = -1.0f; break;   // a wave the test does not know
            }
            for (int k = 0; k < 4; ++k)
                differs = differs || std::bit_cast<std::uint32_t>(got[k]) != std::bit_cast<std::uint32_t>(want[k]);
        }
        off += differs;
    }
    return off;
}

// The loudest of the next `frames` frames.
float peakNext(s::AnalogSection& a, int frames) {
    std::vector<float> l(std::size_t(frames), 0.0f), r(std::size_t(frames), 0.0f);
    a.render(l.data(), r.data(), frames);
    float p = 0.0f;
    for (const float x : l) p = std::max(p, std::abs(x));
    return p;
}

// MONO and LEGATO's keys, under each priority and with the pedal, against the Stage 4 ARM's
// (golden/held_keys_arm.h): the steps after which another note sounds than there. `as` gives the
// priority a run plays under.
template <typename As>
int heldKeysOff(bool poly, As as) {
    namespace g = nordvst::golden::held_keys;
    int off = 0;
    std::unique_ptr<s::AnalogSection> a;
    int scenario = -1, mode = 0, priority = 0;
    for (const auto& step : g::kMono) {
        if (a == nullptr || step.scenario != scenario || step.mode != mode || step.priority != priority) {
            scenario = step.scenario, mode = step.mode, priority = step.priority;
            a = std::make_unique<s::AnalogSection>();
            a->prepare();
            s::AnalogSection::Settings set;
            set.voiceMode = poly ? s::AnalogSection::kPoly : mode;
            set.priority = as(priority);
            a->set(set);
        }
        if (step.kind == '+') a->noteOn(step.key, step.key + 40);
        if (step.kind == '-') a->noteOff(step.key);
        if (step.kind == 'P' || step.kind == 'p') a->setSustain(step.kind == 'P');
        peakNext(*a, 16);
        for (int n = 40; n < 80; ++n)
            if (a->sounding(n) != (n == step.note)) {
                ++off;
                break;
            }
    }
    return off;
}

// The keys left sounding by three held in poly, MONO or LEGATO then put on, and let go.
int leftAfterSwitch(int mode) {
    s::AnalogSection a;
    a.prepare();
    s::AnalogSection::Settings set;
    a.set(set);
    for (const int n : {60, 64, 67}) a.noteOn(n, 100);
    set.voiceMode = mode;
    a.set(set);
    for (const int n : {64, 67, 60}) a.noteOff(n);
    return a.sounding(60) + a.sounding(64) + a.sounding(67);
}

// The level of a note MONO goes back to, over that of the note played alone at the velocity the ARM
// gives it: under LAST the one of the key that came up, under LO its own (golden/held_keys_arm.h).
// `other`: over the other key's velocity, the calibration.
float goneBackRatio(int priority, bool other) {
    s::AnalogSection::Settings set;
    set.voiceMode = s::AnalogSection::kMono;
    set.priority = priority;
    set.ampVelocity = 3;
    set.ampSustain = 127;
    const auto settled = [&](s::AnalogSection& a) {
        peakNext(a, 8000);
        return peakNext(a, 4000);
    };
    constexpr int kStays = 64, kGoes = 60, kOwn = 20, kGoing = 100;
    s::AnalogSection back, alone;
    for (auto* a : {&back, &alone}) a->prepare(), a->set(set);
    back.noteOn(kStays, kOwn);
    back.noteOn(kGoes, kGoing);
    settled(back);
    back.noteOff(kGoes);
    alone.noteOn(kStays, (priority == s::AnalogSection::kLast) != other ? kGoing : kOwn);
    return settled(back) / settled(alone);
}

// A lane's glide against the Stage 4's (golden/synth_glide_oracle.h): its step a pass, and where it stands
// at the golden's end. Relative to the step, the largest difference; `semitones` adds to each glide's
// length, the calibration.
double glideStepOff(float semitones, double& endOff) {
    constexpr double kOctave = 24.0 * 8388608.0;
    double worst = 0.0;
    for (const auto& want : golden::glide::kGlides) {
        s::AnalogVoices group;
        group.glideFrom(1, float((want.from - want.to) / kOctave) + semitones / 12.0f);
        group.glide[1] = float((want.start - want.to) / kOctave);   // the knob turned, or not, on its way
        const float rate = s::AnalogSection::glideRate(want.knob);
        worst = std::max(worst, std::abs(rate * group.glideSpan[1] / std::abs(want.step / kOctave) - 1.0));
        group.slew(rate, want.passes);
        endOff = std::max(endOff, std::abs(group.glide[1] - (want.end - want.to) / kOctave));
    }
    return worst;
}

// VOICE switched under held keys, against the Stage 4's ARM run (tools/ndm1_voice_switch_oracle.py): the steps
// after which other keys sound. Known-bad: the key-up of a voice POLY left going back to a key held.
int voiceSwitchOff() {
    int bad = 0, scenario = -1;
    std::unique_ptr<s::AnalogSection> a;
    s::AnalogSection::Settings set;
    for (const auto& step : nordvst::golden::voice_switch::kSteps) {
        if (step.scenario != scenario) {
            scenario = step.scenario;
            a = std::make_unique<s::AnalogSection>();
            a->prepare();
            set.voiceMode = step.voice, set.priority = step.prio;
            a->set(set);
        }
        switch (step.kind) {
        case '+': a->noteOn(step.value, 100); break;
        case '-': a->noteOff(step.value); break;
        case 'P': a->setSustain(true); break;
        case 'p': a->setSustain(false); break;
        case 'V': set.voiceMode = step.value, a->set(set); break;
        default: set.priority = step.value, a->set(set);
        }
        peakNext(*a, 64);
        for (const int key : {60, 62, 64, 67}) {
            const bool want = std::find(std::begin(step.sounding), std::end(step.sounding), key) != std::end(step.sounding);
            if (a->sounding(key) == want) continue;
            ++bad;
            std::printf("    scenario %d, step %c%d: key %d %s\n", step.scenario, step.kind, step.value, key, want ? "silent" : "sounds");
        }
    }
    return bad;
}

// GLIDE on one lane, note 60 starting an octave up (from 72), at the rate of knob `knob`:
// against a float voice whose increment is dt x 2^g, g slewed to 0 by hand (one pass a call). `still` leaves the reference on 72's pitch: the calibration.
int glideOff(int knob, bool still) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices group;
    group.start(3, 60, 100, {}, rate);
    group.glideFrom(3, 1.0f);
    const float perPass = s::AnalogSection::glideRate(knob) * group.glideSpan[3];
    s::SubOsc0 osc;
    s::Filter filter;
    s::AmpAdr amp;
    amp.noteOn(0, 64, 25);
    s::FilterSettings f;
    f.baseIndex = 90.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp24, s::TablePos::fromValue(s::resonancePosition(0.3f)));
    bool on[s::AnalogVoices::kLanes] = {};
    on[3] = true;
    float g = 1.0f;
    int off = 0;
    for (int call = 0; call < 3000; ++call) {
        s::FV v[4];
        float level[s::AnalogVoices::kLanes];
        group.process(v, on, on, f, {.wave = subOsc0(), .shape = kShape}, level, {.glideRate = s::AnalogSection::glideRate(knob)});
        if (!still) g = g > perPass ? g - perPass : 0.0f;
        const float dt = s::AnalogVoices::noteDt(60, rate);
        float b[4];
        osc.process(b, g == 0.0f ? dt : dt * nordvst::crm::exp2(g), kShape);
        for (float& x : b) x = x * s::selectedLevel(subOsc0());
        const auto co = s::FilterCoefs::make(s::stageR(f.res.type, f.baseIndex + s::kbdTrackSemitones(0, 60)), f.res);
        filter.process(b, co);
        const float l = amp.pass(true);
        for (int i = 0; i < 4; ++i)
            off += std::bit_cast<std::uint32_t>(v[i].lane(3)) != std::bit_cast<std::uint32_t>(driven(b[i], co, l, 100, f.res.type));
    }
    return off;
}

// The LFO's seams of a call (CallMods, ticket 13): `cutoff` semitones on the index, `shape` on
// the shape word (clipped to 0..1) and `pitch` octaves on every lane's increment, on two lanes of
// SHAPE 0, against the same lanes with the FREQ index, the OSC CTRL word and a vibrato moved by
// them. `moved` false leaves the reference unmoved: the calibration. `envToPitch` runs the osc
// envelope on the pitch, so that the LFO alone has the shape word clipped.
int modsOff(float cutoff, float shape, float pitch, bool moved = true, bool envToPitch = false) {
    constexpr double rate = s::AnalogSection::kStageRate;
    s::AnalogVoices a, b;
    for (s::AnalogVoices* g : {&a, &b}) {
        g->start(2, 57, 100, {}, rate);
        g->start(5, 64, 90, {}, rate);
    }
    s::FilterSettings f;
    f.baseIndex = 80.0f;
    f.res = s::FilterRes::make(s::FilterType::Lp12, s::TablePos::fromValue(s::resonancePosition(0.4f)));
    s::FilterSettings fb = f;
    const s::OscSettings o{.wave = firstOf("SHAPE"), .shape = 0.7f, .envSteps = envToPitch ? 20.0f : 0.0f, .envToPitch = envToPitch};
    s::OscSettings ob = o;
    if (moved) {
        fb.baseIndex = f.baseIndex + cutoff;
        ob.shape = std::clamp(o.shape + shape, 0.0f, 1.0f);
    }
    s::CallMods ma = s::CallMods{.cutoff = cutoff, .shape = shape}.with(0.0f, pitch);
    s::CallMods mb = s::CallMods{}.with(moved ? pitch : 0.0f, 0.0f);
    bool on[s::AnalogVoices::kLanes] = {};
    on[2] = on[5] = true;
    int off = 0;
    for (int call = 0; call < 1500; ++call) {
        s::FV va[4], vb[4];
        float level[s::AnalogVoices::kLanes];
        a.process(va, on, on, f, o, level, ma);
        b.process(vb, on, on, fb, ob, level, mb);
        for (int i = 0; i < 4; ++i)
            for (const int k : {2, 5}) off += std::bit_cast<std::uint32_t>(va[i].lane(k)) != std::bit_cast<std::uint32_t>(vb[i].lane(k));
    }
    return off;
}

// The level a slow-attack note keeps when a second key comes in over it, as the ratio of the
// peaks after and before: LEGATO goes on (about 1), and MONO, its attack from the voice's level, too.
float overlapRatio(int mode) {
    s::AnalogSection::Settings set;
    set.voiceMode = mode;
    set.adr.attack = 70;
    s::AnalogSection a;
    a.prepare();
    a.set(set);
    a.noteOn(60, 100);
    peakNext(a, 8000);
    const float before = peakNext(a, 512);
    a.noteOn(62, 100);
    peakNext(a, 64);   // the decimator's delay
    return peakNext(a, 512) / before;
}

// A line of overlapping keys in `mode` (the render tool's mono_glide line, GLIDE off, SUPER 0):
// at each later key, the level 1 .. 3 ms after it (past the decimator's delay) over the 3 ms
// before, in dB; the deepest drop. MONO restarting its envelope at rest dropped 40 dB (a click).
float worstDropAtKeys(int mode) {
    s::AnalogSection::Settings set;
    set.voiceMode = mode;
    set.osc.wave = s::selectedWave(s::kTypeAnalog, 6, 0);
    set.adr.attack = 64;   // the panel's default ATTACK (0.5)
    s::AnalogSection a;
    a.prepare();
    a.set(set);
    const int notes[] = {60, 55, 52, 48, 52, 55, 60};
    const int keyFrames = 9000;   // about 0.2 s at F
    std::vector<float> l;
    for (int i = 0; i < 7; ++i) {
        a.noteOn(notes[i], 100);
        if (i > 0) a.noteOff(notes[i - 1]);
        std::vector<float> b(keyFrames, 0.0f), r(keyFrames, 0.0f);
        a.render(b.data(), r.data(), keyFrames);
        l.insert(l.end(), b.begin(), b.end());
    }
    const auto rms = [&](int from, int to) {
        double e = 0.0;
        for (int n = from; n < to; ++n) e += double(l[std::size_t(n)]) * l[std::size_t(n)];
        return std::sqrt(e / (to - from));
    };
    const int ms = int(0.001 * s::AnalogSection::kSamplesRate), delay = 64;
    float worst = 0.0f;
    for (int i = 1; i < 7; ++i) {
        const int n = i * keyFrames;
        worst = std::min(worst, float(20.0 * std::log10(rms(n + delay + ms, n + delay + 3 * ms) / rms(n - 3 * ms, n))));
    }
    return worst;
}

// MONO starts the amp attack again from the voice's level (the user's decision, 2026-12-02):
// over a note that has decayed, a new key in MONO rises again, in LEGATO it goes on decaying.
// The peak over 0.1 s after the new key over the peak just before it.
float retriggerRatio(int mode) {
    s::AnalogSection::Settings set;
    set.voiceMode = mode;
    set.adr = {.attack = 0, .decay = 40, .release = 25};
    s::AnalogSection a;
    a.prepare();
    a.set(set);
    a.noteOn(60, 100);
    peakNext(a, 20000);
    const float before = peakNext(a, 512);
    a.noteOn(62, 100);
    peakNext(a, 64);   // the decimator's delay
    return peakNext(a, 4400) / before;
}

// A stolen voice, heard alone as differences of passages that differ by one thing (the voices sum).
// Layer A holds three keys and has released the middle one, on a long release; layer B holds 45 at
// LEVEL 0: the 48 slots, the released voice the one to steal. Then layer C plays a key.
// C's key: none; at LEVEL 0; heard; heard, and up again at once; or no steal: A without its middle
// key, C's `wait` frames on.
enum class Steal { none, silent, heard, tapped, later };
std::vector<float> stealPassage(Steal kind, bool middle, int wait = 0) {
    s::AnalogSection::Settings set;
    set.adr = {.attack = 0, .decay = 127, .release = 126};   // held at its level (adr.h kHoldEnd)
    set.osc.wave = firstOf("PURE");
    set.filterOn = false;
    const auto layers = std::make_unique<s::SynthLayers>();
    layers->prepare();
    (*layers)[0].set(set);
    set.layerLevel = 0;
    (*layers)[1].set(set);
    set.layerLevel = kind == Steal::none || kind == Steal::silent ? 0 : 127;
    (*layers)[2].set(set);
    for (const int n : {40, 60, 80})
        if (n != 60 || middle) (*layers)[0].noteOn(n, 100);
    for (int n = 0; n < 45; ++n) (*layers)[1].noteOn(30 + n, 100);
    std::vector<float> l(8192), r(8192);
    layers->render(l.data(), r.data(), int(l.size()));
    (*layers)[0].noteOff(60);
    l.assign(2048, 0.0f);
    r.assign(2048, 0.0f);
    if (wait > 0) layers->render(l.data(), r.data(), wait);
    if (kind != Steal::none) (*layers)[2].noteOn(72, 100);
    if (kind == Steal::tapped) (*layers)[2].noteOff(72);
    layers->render(l.data() + wait, r.data() + wait, int(l.size()) - wait);
    return l;
}
std::vector<float> minus(std::vector<float> a, const std::vector<float>& b) {
    for (std::size_t i = 0; i < a.size(); ++i) a[i] -= b[i];
    return a;
}
float peakOf(const std::vector<float>& v) {
    float p = 0.0f;
    for (const float x : v) p = std::max(p, std::fabs(x));
    return p;
}

// AnalogVoices::fade's amp levels from each level the oracle's steals start at, against the words
// the ORG core 2 image computed; the passes it returns, against the image's. `bad` starts one ulp off.
int fadeWordsOff(bool bad, int& words) {
    int off = 0;
    words = 0;
    for (const auto& c : golden::steal::kCases) {
        s::AnalogVoices group;
        group.start(5, 60, 100, {}, s::AnalogSection::kStageRate);
        group.amp.y[5] = std::bit_cast<float>(c.y[0] + (bad ? 1u : 0u));
        off += group.fade(5) != c.fade;
        for (std::size_t p = 1; p < c.y.size(); ++p, ++words) {
            group.amp.pass(group.gate);
            off += std::bit_cast<std::uint32_t>(group.amp.y[5]) != c.y[p];
        }
    }
    return off;
}

// The stolen voice against the fade the firmware gives it, and the new one against the same key
// with no steal, started when the fade is over: the worst difference, over each voice's peak. And
// what the same measures give for a voice cut at once and a start one pass early: the calibrations.
// `dropped`: C's key up again during the fade, against C silent.
struct StealOff {
    float fade, start, cut, early, dropped;
};
StealOff stealOff() {
    const auto held = stealPassage(Steal::none, true), without = stealPassage(Steal::none, false);
    const auto stolen = stealPassage(Steal::silent, true);
    const auto voice = minus(held, without), left = minus(stolen, without);
    // the levels from the held one, a pass each: the fade's record and the release's
    s::AmpAdr adr;
    adr.noteOn(0, 127, 126);
    const auto word = [](int i) { return std::bit_cast<float>(golden::steal::kRecord[i]); };
    const s::AdrRecord steal{word(0), word(1), word(2)};
    std::vector<float> ratio{1.0f};
    s::AdrAction action = s::AdrAction::None, ignored;
    float fading = s::kHoldEnd, released = s::kHoldEnd;
    while (action != s::AdrAction::Restart) {
        released = s::adrStep(released, adr.rec[2], ignored);
        fading = s::adrStep(fading, steal, action);
        ratio.push_back(fading / released);
    }
    const int passes = int(ratio.size()) - 1;
    const auto section = std::make_unique<s::AnalogSection>();
    section->prepare();
    const int latency = int(section->latencyF());   // in frames at F; a pass is 2
    float off = 0.0f, cut = 0.0f;
    for (int i = 0; i < int(voice.size()); ++i) {
        const int pass = std::clamp((i - latency) / 2, 0, passes);
        off = std::max(off, std::fabs(left[std::size_t(i)] - voice[std::size_t(i)] * ratio[std::size_t(pass)]));
        if (i > 2 * latency) cut = std::max(cut, std::fabs(left[std::size_t(i)]));
    }
    const auto heard = minus(stealPassage(Steal::heard, true), stolen);
    const auto alone = minus(stealPassage(Steal::later, false, 2 * passes), without);
    const auto early = minus(stealPassage(Steal::later, false, 2 * (passes - 1)), without);
    const auto dropped = minus(stealPassage(Steal::tapped, true), stolen);
    std::printf("  the fade: %d passes from the held level\n", passes);
    return {off / peakOf(voice), peakOf(minus(heard, alone)) / peakOf(alone), cut / peakOf(voice),
            peakOf(minus(heard, early)) / peakOf(alone), peakOf(dropped)};
}

int idleAfterRelease(bool pedal) {
    s::AnalogSection one;
    one.prepare();
    s::AnalogSection::Settings set;
    set.adr.release = 0;
    one.set(set);
    one.setSustain(pedal);
    one.noteOn(60, 100);
    std::vector<float> scratch(64, 0.0f);
    one.render(scratch.data(), scratch.data(), 32);
    one.noteOff(60);
    for (int i = 0; i < 2000; ++i) one.render(scratch.data(), scratch.data(), 32);
    const int left = one.activeVoices();
    one.setSustain(false);
    for (int i = 0; i < 2000; ++i) one.render(scratch.data(), scratch.data(), 32);
    return left * 10 + one.activeVoices();
}

}  // namespace

int main(int argc, char** argv) {
    std::printf("AnalogSection\n");
    s::AnalogSection::Settings set;
    set.adr.attack = 13;
    set.filterAdr = {.attack = 20, .decay = 50, .release = 25};
    set.cutoffKnob = 70;
    set.resonance = 0.3f;
    set.envAmount = 40;
    set.kbdTrack = 2;
    set.velocity = true;
    constexpr int frames = 4000, key = 100;
    // ten voices: the eight lanes of the first group and two of the second
    const std::vector<int> notes = {67, 48, 55, 60, 64, 72, 43, 79, 52, 58};

    // the notes through the section, for every filter type
    for (const auto& [type, name] : kTypes) {
        set.filterType = type;
        const auto l = sectionNotes(set, notes, key, frames);
        double energy = 0;
        for (float x : l) energy += double(x) * x;
        const int off = wordsOff(l, byHand(set, notes, key, frames, Fault::none));
        std::printf("  %-5s ten notes: %d of %d frames off the stages by hand, rms %.4f\n", name, off, frames,
                    std::sqrt(energy / frames));
        check(off == 0 && energy > 0.0, "ten voices are the stages around the decimator, word for word");
    }
    // DRIVE 1..3 (ticket 20) on every type, the same; calibrated by the stages by hand one DRIVE
    // lower, which must miss
    {
        int worst = 0, lower = frames;
        for (const auto& [type, name] : kTypes)
            for (int drive = 1; drive <= 3; ++drive) {
                set.filterType = type;
                set.filterDrive = drive;
                const auto l = sectionNotes(set, notes, key, frames);
                worst = std::max(worst, wordsOff(l, byHand(set, notes, key, frames, Fault::none)));
                set.filterDrive = drive - 1;
                lower = std::min(lower, wordsOff(l, byHand(set, notes, key, frames, Fault::none)));
            }
        set.filterDrive = 0;
        std::printf("  DRIVE 1..3, every type: worst %d of %d frames off the stages by hand; one DRIVE lower, at least %d\n",
                    worst, frames, lower);
        check(worst == 0, "DRIVE 1..3 through the section are the stages by hand, word for word");
        check(lower > 0, "calibration: the stages by hand one DRIVE lower miss");
    }
    // VIBRATO (ticket 12): ON, DLY (its ramp under way) and WHEEL at half, ENV TO PITCH on, the
    // ten voices word for word against the stages by hand
    {
        auto vib = set;
        vib.filterType = s::FilterType::Lp24;
        vib.vibratoAmount = 50;
        vib.vibratoRate = 100;
        vib.vibratoDelay = 0;
        vib.osc = {.wave = 0, .shape = 0.5f, .envSteps = 20.0f, .envToPitch = true};
        constexpr int long_ = 12000;
        int worst = 0;
        for (const int mode : {s::AnalogSection::kVibOn, s::AnalogSection::kVibDly, s::AnalogSection::kVibWheel}) {
            vib.vibrato = mode;
            worst = std::max(worst, wordsOff(sectionNotes(vib, notes, key, long_, nullptr, 0.5f),
                                             byHand(vib, notes, key, long_, Fault::none, 0.5f)));
        }
        vib.vibrato = s::AnalogSection::kVibDly;
        const int noRamp = wordsOff(sectionNotes(vib, notes, key, long_), byHand(vib, notes, key, long_, Fault::noVibratoRamp));
        auto off = vib;
        off.vibrato = s::AnalogSection::kVibOff;
        vib.vibrato = s::AnalogSection::kVibOn;
        const int none = wordsOff(sectionNotes(vib, notes, key, long_), byHand(off, notes, key, long_, Fault::none));
        std::printf("  VIBRATO ON, DLY, WHEEL: worst %d of %d frames off; DLY without its ramp %d, ON against none %d\n",
                    worst, long_, noRamp, none);
        check(worst == 0, "VIBRATO: ON, DLY and WHEEL are the stages by hand, word for word");
        check(noRamp > 0 && none > 0, "calibration: the DLY ramp left out, and no vibrato, show");
        // the rate is the ARM's word over 0x30500, every byte against nd-matrix-1's capture
        int rateOff = 0;
        for (int k = 0; k < 128; ++k)
            rateOff += s::AnalogSection::vibratoHz(k) != double(nordvst::golden::synth_vibrato_rate::kWords[k]) / 0x30500;
        std::printf("  VIBRATO's RATE: %d of 128 bytes off the ARM's words\n", rateOff);
        check(rateOff == 0, "VIBRATO's rate reads the ARM's words, every byte");
    }
    // the LFO (ticket 13): FILTER, OSC CTRL and PITCH, each over TRIANGLE, SQUARE and S/H at a fast
    // rate, the ten voices word for word against the stages by hand; each against no LFO
    {
        auto lfo = set;
        lfo.filterType = s::FilterType::Lp24;
        lfo.osc = {.wave = firstOf("SHAPE"), .shape = 0.3f, .envSteps = 20.0f};
        lfo.lfoRate = 110;
        lfo.lfoAmount = 100;
        constexpr int long_ = 12000;
        int worst = 0, unmoved = long_;
        for (const int dest : {int(s::LfoDest::Filter), int(s::LfoDest::OscCtrl), int(s::LfoDest::Pitch)}) {
            for (const int wave : {0, 3, 4}) {
                lfo.lfoDest = dest;
                lfo.lfoWave = wave;
                const auto got = sectionNotes(lfo, notes, key, long_);
                worst = std::max(worst, wordsOff(got, byHand(lfo, notes, key, long_, Fault::none)));
                auto none = lfo;
                none.lfoDest = int(s::LfoDest::Off);
                unmoved = std::min(unmoved, wordsOff(got, byHand(none, notes, key, long_, Fault::none)));
            }
        }
        std::printf("  LFO FILTER, OSC CTRL, PITCH x TRI, SQUARE, S/H: worst %d of %d frames off; against none, least %d\n",
                    worst, long_, unmoved);
        check(worst == 0, "the LFO moves the cutoff, OSC CTRL and the pitch as the stages by hand, word for word");
        check(unmoved > 0, "calibration: each destination against no LFO shows");
    }
    // UNISON (ticket 12): SUPER 0, SUPER 1 and MULTI 2 at levels 1..3 through the section, the
    // stages by hand on the level words; no voice more than off; level 0's words against level 2
    {
        auto uni = set;
        uni.filterType = s::FilterType::Lp24;
        int worst = 0, active = 0, wrong = 0;
        for (const int wave : {firstOf("SUPER"), firstOf("SUPER") + 1, firstOf("MULTI") + 2, firstOf("SUB OSC"), firstOf("SHAPE"), firstOf("SHAPE SINE"), firstOf("SYNC"), firstOf("MISC") + 2, firstOf("PURE") + 1, firstOf("PURE") + 4, firstOf("PURE") + 6, firstOf("MISC"), s::selectedWave(s::kTypeFm, 0, 1)}) {
            uni.osc = {.wave = wave, .shape = 0.6f};
            for (int level = 1; level < s::kUnisonLevels; ++level) {
                uni.osc.unison = level;
                worst = std::max(worst, wordsOff(sectionNotes(uni, notes, key, 2000), byHand(uni, notes, key, 2000, Fault::none)));
            }
            auto off = uni;
            off.osc.unison = 0;
            uni.osc.unison = 2;
            wrong += wordsOff(sectionNotes(uni, notes, key, 2000), byHand(off, notes, key, 2000, Fault::none));
        }
        s::AnalogSection count;
        count.prepare();
        count.set(uni);
        for (const int n : notes) count.noteOn(n, key);
        peakNext(count, 256);
        active = count.activeVoices();
        std::printf("  UNISON 1..3 on SUPER 0, SUPER 1, MULTI 2 and a wave of each two-lane family: worst %d of 2000 frames off; level 0's words for 2: %d; "
                    "%d voices for %zu notes\n",
                    worst, wrong, active, notes.size());
        check(worst == 0 && wrong > 0, "UNISON plays the level words through the section (calibrated: level 0's differ)");
        check(active == int(notes.size()), "UNISON takes no extra voice");
    }
    // Stereo (ticket 17): at UNISON 1..3 the right channel is each voice's lane y through the
    // chain by hand, word for word, and not the left; at UNISON 0 it is the left, word for word
    // (calibrated: a step switched to the left lane only leaves the right silent there)
    {
        auto uni = set;
        uni.filterType = s::FilterType::Lp24;
        constexpr int kFrames = 2000;
        int worst = 0, same = kFrames, copyOff = 0, pannedOff = 0;
        for (const int wave : {firstOf("SUPER"), firstOf("SUPER") + 1, firstOf("MULTI") + 2, firstOf("SUB OSC"),
                               firstOf("SHAPE"), firstOf("SHAPE SINE"), firstOf("SYNC"), firstOf("MISC") + 2,
                               firstOf("PURE"), firstOf("PURE") + 3, firstOf("MISC") + 1, s::selectedWave(s::kTypeFm, 0, 1)}) {
            uni.osc = {.wave = wave, .shape = 0.6f};
            std::vector<float> r;
            for (int level = 1; level < s::kUnisonLevels; ++level) {
                uni.osc.unison = level;
                const auto l = sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &r);
                worst = std::max(worst, wordsOff(r, byHand(uni, notes, key, kFrames, Fault::none, 0.0f, true)));
                same = std::min(same, wordsOff(r, l));
            }
            uni.osc.unison = 0;
            const auto l = sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &r);
            copyOff += wordsOff(r, l);
            std::vector<float> rLeft;
            sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &rLeft, s::kLaneLeft);
            pannedOff += wordsOff(rLeft, l);
        }
        std::printf("  stereo: UNISON 1..3 right channel worst %d of %d frames off lane y by hand, at least %d off the "
                    "left; UNISON 0 right off the left %d (a left-only step's right %d)\n",
                    worst, kFrames, same, copyOff, pannedOff);
        check(worst == 0 && same > 0, "UNISON 1..3: the right channel is lane y, word for word, and differs from the left");
        check(copyOff == 0 && pannedOff > 0,
              "UNISON 0: the right channel is the left, word for word (calibrated: a left-only step's is not)");
    }
    // The arpeggiator's lane switch (D175, ticket 17): a step on the left lane only sounds on the
    // left as a centre step does, the right silent; a right-only step the mirror; at UNISON 0 and 2
    {
        auto uni = set;
        uni.filterType = s::FilterType::Lp24;
        uni.osc = {.wave = firstOf("SUPER"), .shape = 0.6f};
        constexpr int kFrames = 2000;
        int off = 0, calibration = 0;
        for (const int level : {0, 2}) {
            uni.osc.unison = level;
            std::vector<float> rBoth, rL, rR;
            const auto lBoth = sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &rBoth, s::kLanesBoth);
            const auto lL = sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &rL, s::kLaneLeft);
            const auto lR = sectionNotes(uni, notes, key, kFrames, nullptr, 0.0f, &rR, s::kLaneRight);
            const std::vector<float> silence(kFrames, 0.0f);
            off += wordsOff(lL, lBoth) + wordsOff(rL, silence) + wordsOff(rR, rBoth) + wordsOff(lR, silence);
            // the centre step sounds on the side each switch silences
            calibration += wordsOff(rL, rBoth) > 0 && wordsOff(lR, lBoth) > 0;
        }
        std::printf("  lane switch at UNISON 0 and 2: %d frames off (left-only and right-only against the centre "
                    "step and silence); the centre step differs from the silenced side %d / 2\n", off, calibration);
        check(off == 0 && calibration == 2,
              "a step's lane switch: its lane as the centre step's, the other silent (calibrated: the centre sounds there)");
    }
    // every stage the level tables list (osc_unison.h) is wired: UNISON 1 moves its oscillator's
    // words; calibrated on UNISON 0 against itself, which does not
    {
        const auto levelMoves = [](int wave, int level = 1) {
            s::Oscillator a, b;
            a.select(wave, 0);
            b.select(wave, level);
            bool moved = false;
            for (int c = 0; c < 64; ++c) {
                float ya[4], yb[4];
                a.process(ya, 0.0123f, 0.6f);
                b.process(yb, 0.0123f, 0.6f);
                for (int i = 0; i < 4; ++i) moved = moved || ya[i] != yb[i];
            }
            return moved;
        };
        namespace ow = s::osc_unison_words;
        int unwired = 0;
        for (int st = 0; st < ow::kStageCount; ++st) {
            int wave = -1;
            for (int i = 0; i < int(std::size(s::kWaves)); ++i)
                if (s::kWaves[i].firmwareCat == ow::kStages[st][0] && s::kWaves[i].firmwareWave == ow::kStages[st][1]) wave = i;
            unwired += wave < 0 || !levelMoves(wave);
        }
        std::printf("  UNISON 1 against 0, every stage the level tables list: %d of %d unwired\n", unwired, ow::kStageCount);
        check(unwired == 0 && ow::kStageCount == 30 && !levelMoves(s::waveAt(3, 1), 0),
              "every listed stage plays its level words (calibrated: at UNISON 0 it does not)");
    }
    // the WAVE tables (the WAVE type, SUPER 2..4), from the user's OS image (argv[1])
    const s::WaveBank bank = s::loadWaveBank(std::filesystem::path(argc > 1 ? argv[1] : "no/such/image"));
    // each wave picks its own stage, and plays through the section word for word
    {
        const s::WaveBank* tables = bank.available() ? &bank : nullptr;
        const int off = dispatchOff(false, tables), swapped = dispatchOff(true, tables);
        std::printf("  waves: %d of %zu on another stage (SUPER 2..4 %s); HALF SINE and PARABOLIC swapped: %d\n", off,
                    std::size(s::kWaves), tables ? "on their tables" : "silent: no image", swapped);
        check(off == 0, "each wave of waves.h plays its own stage");
        check(swapped == 2, "calibration: two waves on each other's stage show");
        set.filterType = s::FilterType::Lp24;
        set.osc.shape = 0.7f;
        int worst = 0, noiseWaves = 0, fromBoot = 2000;
        set.osc.bank = tables;   // byHand's oscillators read it as the section's do (SUPER 2..4)
        for (int w = 0; w < int(std::size(s::kWaves)); ++w) {
            set.osc.wave = w;
            const auto got = sectionNotes(set, notes, key, 2000, tables);
            worst = std::max(worst, wordsOff(got, byHand(set, notes, key, 2000, Fault::none)));
            // the noise stream (ticket 16): every voice from boot, the old restart, must show
            if (s::noiseStepsOf(w) > 0) {
                ++noiseWaves;
                fromBoot = std::min(fromBoot, wordsOff(got, byHand(set, notes, key, 2000, Fault::noStream)));
            }
        }
        set.osc.bank = nullptr;
        std::printf("  the noise waves' voices as one stream in slot order: %d waves; every voice from boot at least "
                    "%d of 2000 frames off\n", noiseWaves, fromBoot);
        check(noiseWaves == 3 && fromBoot > 0,
              "calibration: the noise voices restarted at the boot words (one noise for all) show");
        // the streams by core (ticket 16's layer trace): twenty voices, slots 0..15 on PNO core 2's
        // stream from 5 / 6, slots 16..19 on ORG core 1's from 1 / 2, word for word; calibrated by
        // the merged form's one stream at 3 / 4, and by slots 16..19 left on PNO core 2's stream
        {
            std::vector<int> twenty;
            for (int n = 0; n < 20; ++n) twenty.push_back(36 + 2 * n);
            int streamOff = 0, oneBoot = 0, oneCore = 0;
            const int keptWave = set.osc.wave;
            for (const int w : {firstOf("PURE") + 6, firstOf("MISC"), firstOf("MISC") + 1}) {
                set.osc.wave = w;
                const std::vector<int> steps(twenty.size(), s::noiseStepsOf(w));
                const auto got = sectionNotes(set, twenty, key, 1500);
                streamOff += wordsOff(got, byHand(set, twenty, key, 1500, Fault::none));
                const auto merged = streamByHand(steps, kOneBootForAll, 48);
                oneBoot += wordsOff(got, byHand(set, twenty, key, 1500, Fault::none, 0.0f, false, &merged)) > 0;
                const auto pnoOnly = streamByHand(steps, s::misc_words::kNoiseBoot, 48);
                oneCore += wordsOff(got, byHand(set, twenty, key, 1500, Fault::none, 0.0f, false, &pnoOnly)) > 0;
            }
            std::printf("  twenty noise voices on the cores' streams: %d of %d frames off; the merged form misses on %d "
                        "of 3 waves, slots 16..19 on PNO core 2's on %d of 3\n", streamOff, 3 * 1500, oneBoot, oneCore);
            check(streamOff == 0, "noise voices draw their core's stream, slot / 16, from its boot words, word for word");
            check(oneBoot == 3 && oneCore == 3,
                  "calibration: one stream at 3 / 4, and slots 16..19 on PNO core 2's stream, miss");
            set.osc.wave = keptWave;
        }
        {
            const int traceWords = traceOff(false), bad = traceOff(true);
            std::printf("  the streams against the firmware's layer trace: %d of 72 words off; MISC 0 stepped by 4: %d\n",
                        traceWords, bad);
            check(traceWords == 0, "NoiseStreams gives the trace's words, PNO core 2 and ORG core 2, A B C interleaved by slot");
            check(bad > 0, "calibration: MISC 0 stepped as PURE 6 misses the trace");
        }
        // UNISON on SUPER 2..4 (select's level words) at level 3, against the stage by hand
        if (tables) {
            int uniOff = 0, uniBad = 0;
            for (int fw = 2; fw <= 4; ++fw) {
                const int wave = firstOf("SUPER") + fw;
                s::Oscillator osc;
                osc.select(wave, 3);
                const auto table = bank.view(s::kWaves[wave].waveTable);
                s::Super24T<float> want(s::unisonWords(3, fw), table);
                s::Super24T<float> level0(s::unisonWords(0, fw), table);
                for (int call = 0; call < 200; ++call) {
                    float got[4], w[4], b[4];
                    osc.process(got, 0.0123f, 0.37f, tables);
                    want.process(w, 0.0123f, 0.37f);
                    level0.process(b, 0.0123f, 0.37f);
                    for (int k = 0; k < 4; ++k) {
                        uniOff += std::bit_cast<std::uint32_t>(got[k]) != std::bit_cast<std::uint32_t>(w[k]);
                        uniBad += std::bit_cast<std::uint32_t>(got[k]) != std::bit_cast<std::uint32_t>(b[k]);
                    }
                }
            }
            std::printf("  SUPER 2..4 at UNISON 3: %d words off its level words; against level 0's %d\n", uniOff, uniBad);
            check(uniOff == 0 && uniBad > 0, "SUPER 2..4 play UNISON's level words (calibrated: level 0's differ)");
        }
        set.osc.wave = 0;
        set.osc.shape = 0.5f;
        std::printf("  every wave, ten notes: worst %d of 2000 frames off\n", worst);
        check(worst == 0, "every wave through the section is its stage by hand, word for word");
    }
    // the WAVE type (ticket 08): every table through the section, from the user's OS image
    // (argv[1]); without it, WAVE is silent rather than a placeholder
    {
        set.filterType = s::FilterType::Lp24;
        set.osc.wave = s::selectedWave(s::kTypeWave, 3, 0);
        const auto silent = sectionNotes(set, notes, key, 1000);
        float peak = 0.0f;
        for (float x : silent) peak = std::max(peak, std::fabs(x));
        check(peak == 0.0f, "WAVE without a bank is silent, no placeholder table");
        if (!bank.available()) {
            std::printf("  WAVE type SKIPPED: %s\n", bank.error.c_str());
        } else {
            // the mapping, apart from the dispatch: ORGAN's first wave is table 0 (Second), the
            // compiled-in boot table, and BELLS/TINES's first is table 40 (Bell)
            const auto mapped = [&](int cat, const s::unison_words::BandTable& want, bool shifted) {
                s::Oscillator osc;
                s::WaveBankT<float> ref(want);
                int off = 0;
                for (int call = 0; call < 200; ++call) {
                    float got[4], w[4];
                    osc.select(s::selectedWave(s::kTypeWave, cat, shifted ? 1 : 0), 0);
                    osc.process(got, 0.0123f, 0.5f, &bank);
                    ref.process(w, 0.0123f, 0.5f);
                    for (int k = 0; k < 4; ++k) off += std::bit_cast<std::uint32_t>(got[k]) != std::bit_cast<std::uint32_t>(w[k]);
                }
                return off;
            };
            const int organ = mapped(3, s::unison_words::kBootTable, false), bell = mapped(0, bank.view(40), false);
            const int third = mapped(3, s::unison_words::kBootTable, true);
            std::printf("  WAVE mapping: ORGAN 1 against the boot table %d off, BELLS/TINES 1 against table 40 %d; "
                        "ORGAN 2 against the boot table %d\n", organ, bell, third);
            check(organ == 0 && bell == 0, "WAVE positions play their tables (Second, Bell)");
            check(third > 0, "calibration: the next wave on the boot table differs");
            int worst = 0, loud = 0;
            for (int i = 0; i < s::wave_bank::kTables; ++i) {
                set.osc.wave = s::kWaveCount + i;
                const auto l = sectionNotes(set, notes, key, 1000, &bank);
                set.osc.bank = &bank;   // byHand's oscillators read it as the section's do
                worst = std::max(worst, wordsOff(l, byHand(set, notes, key, 1000, Fault::none)));
                set.osc.bank = nullptr;
                float p = 0.0f;
                for (float x : l) p = std::max(p, std::fabs(x));
                loud += p > 1e-3f;
            }
            std::printf("  WAVE type, 46 tables, ten notes: worst %d of 1000 frames off; %d sound\n", worst, loud);
            check(worst == 0 && loud == s::wave_bank::kTables,
                  "every WAVE table through the section is its stage by hand, word for word, and sounds");
        }
        set.osc.wave = 0;
    }
    // the osc envelope, with VELOCITY, on the shape word (past 1, so clipped) and then on the pitch
    {
        set.filterType = s::FilterType::Lp24;
        set.oscAdr = {.attack = 20, .decay = 40, .release = 30};
        set.osc = {.wave = firstOf("SYNC"), .shape = 0.3f, .envSteps = 37.5f, .envToPitch = false, .envVelocity = true};
        const auto onShape = sectionNotes(set, notes, key, frames);
        const int shapeOff = wordsOff(onShape, byHand(set, notes, key, frames, Fault::none));
        const int shapeMissed = wordsOff(onShape, byHand(set, notes, key, frames, Fault::noOscEnv));
        set.osc.envSteps = -50.0f;   // down past 0, so clipped there
        const int lowOff = wordsOff(sectionNotes(set, notes, key, frames), byHand(set, notes, key, frames, Fault::none));
        set.osc.envToPitch = true;
        set.osc.envSteps = -25.0f;
        const auto onPitch = sectionNotes(set, notes, key, frames);
        const int pitchOff = wordsOff(onPitch, byHand(set, notes, key, frames, Fault::none));
        const int pitchMissed = wordsOff(onPitch, byHand(set, notes, key, frames, Fault::noOscEnv));
        // a high note pushed up the whole way: the phase increment past 1, wrap1's slow path
        set.osc.envSteps = 60.0f;
        const std::vector<int> high = {120, 127};
        const int highOff = wordsOff(sectionNotes(set, high, key, 2000), byHand(set, high, key, 2000, Fault::none));
        set.osc = {};
        set.oscAdr = {};
        std::printf("  osc envelope: shape %d (down %d), pitch %d of %d frames off; left out: %d, %d\n", shapeOff,
                    lowOff, pitchOff, frames, shapeMissed, pitchMissed);
        std::printf("  osc envelope, notes 120 and 127 pushed up 48 semitones: %d of 2000 frames off\n", highOff);
        check(shapeOff == 0 && lowOff == 0 && pitchOff == 0 && highOff == 0,
              "the osc envelope moves the shape word (both clips) or the pitch as by hand");
        check(shapeMissed > 0 && pitchMissed > 0, "calibration: the osc envelope left out shows on both routes");
    }
    // the same with denormals flushed, the plugin's audio-thread mode (ScopedNoDenormals)
    {
        const unsigned csr = _mm_getcsr();
        golden::flushDenormals();
        set.filterType = s::FilterType::Ladder;
        const int off = wordsOff(sectionNotes(set, notes, key, frames), byHand(set, notes, key, frames, Fault::none));
        _mm_setcsr(csr);
        std::printf("  LP M, denormals flushed: %d of %d frames off\n", off, frames);
        check(off == 0, "with FTZ / DAZ too, the voices are the stages by hand, word for word");
    }
    // the FM type (ticket 09): its mapping apart from the dispatch, then a spread of its waves
    // through the section
    {
        const auto mapped = [](int cat, int wave, int bank, int category, int bankWave) {
            s::Oscillator osc;
            s::FmStageT<float> ref;
            ref.select(bank, category, bankWave);
            osc.setNote(0, 64.0f);
            ref.setNote(0, 64.0f);
            int off = 0;
            for (int call = 0; call < 200; ++call) {
                float got[4], want[4];
                osc.select(s::selectedWave(s::kTypeFm, cat, wave), 0);
                osc.process(got, 0.0123f, 0.4f);
                ref.process(want, 0.0123f, 0.4f);
                for (int k = 0; k < 4; ++k) off += std::bit_cast<std::uint32_t>(got[k]) != std::bit_cast<std::uint32_t>(want[k]);
            }
            return off;
        };
        const int h = mapped(2, 3, 1, 2, 3), i = mapped(7, 40, 2, 2, 40), shifted = mapped(7, 40, 2, 3, 40), hWave = mapped(2, 3, 1, 2, 20);
        // the first FM wave, partial 0.5, on a fresh oscillator (its stage starts on another table)
        const int first = mapped(0, 0, 1, 0, 0);
        std::printf("  FM mapping: CAT 1 WAVE 1 first against FM-H A partial 0.5 %d off\n", first);
        check(first == 0, "the first FM wave selected builds its own table");
        std::printf("  FM mapping: CAT 3 WAVE 4 against FM-H C wave 3 %d off, CAT 8 WAVE 41 against FM-I C wave "
                    "40 %d; against FM-I D %d, FM-H C wave 20 %d\n", h, i, shifted, hWave);
        check(h == 0 && i == 0, "FM positions play their bank, category and wave");
        check(shifted > 0 && hWave > 0, "calibration: the next category, and another wave, differ");
        set.filterType = s::FilterType::Lp24;
        set.osc.shape = 0.4f;
        int worst = 0;
        for (int c = 0; c < s::kFmCategories; ++c)
            for (int w : {0, 1, 24, 60}) {
                set.osc.wave = s::selectedWave(s::kTypeFm, c, w);
                worst = std::max(worst, wordsOff(sectionNotes(set, notes, key, 1000),
                                                 byHand(set, notes, key, 1000, Fault::none)));
            }
        set.osc.wave = 0;
        set.osc.shape = 0.5f;
        std::printf("  FM type, 10 categories x 4 waves, ten notes: worst %d of 1000 frames off\n", worst);
        check(worst == 0, "the FM waves through the section are the stage by hand, word for word");
    }
    // calibration, on LP24: each term of the chain, left out or one call late, shows
    set.filterType = s::FilterType::Lp24;
    const auto l = sectionNotes(set, notes, key, frames);
    const int late = wordsOff(l, byHand(set, notes, key, frames, Fault::lateLevel));
    const int lateEnv = wordsOff(l, byHand(set, notes, key, frames, Fault::lateEnvelope));
    const int noKbd = wordsOff(l, byHand(set, notes, key, frames, Fault::noKbdTrack));
    const int noVel = wordsOff(l, byHand(set, notes, key, frames, Fault::noVelocity));
    const int rawKey = wordsOff(l, byHand(set, notes, key, frames, Fault::velocityAsKey));
    std::printf("  calibration: level late %d, envelope late %d, no KBD TRK %d, no VEL %d, the velocity as key byte %d\n",
                late, lateEnv, noKbd, noVel, rawKey);
    check(late > 0 && lateEnv > 0 && noKbd > 0 && noVel > 0 && rawKey > 0, "calibration: every term of the chain shows");
    // coefficients kept while a lane's index holds, rebuilt when the resonance or the type moves
    const int kept = keptCoefsOff(false), stale = keptCoefsOff(true);
    std::printf("  kept coefficients: %d of %d words off; the resonance frozen: %d\n", kept, 1200 * 16, stale);
    check(kept == 0, "a lane keeps its coefficients only while its index and resonance words hold");
    check(stale > 0, "calibration: a resonance change the coefficients miss shows");
    const int reused = reusedLaneOff(false), dirty = reusedLaneOff(true);
    std::printf("  reused lane: %d of %d words off; the old phase kept: %d\n", reused, 300 * 4, dirty);
    check(reused == 0, "a lane taken by a new note starts from rest, word for word");
    check(dirty > 0, "calibration: a phase left over shows");
    {   // OSC TYPE W2, SAW (wave2-port ticket 88)
        const int w2 = w2StageOff(W2Spoil::none), noTune = w2StageOff(W2Spoil::noTune),
                  levelRow = w2StageOff(W2Spoil::levelRow), phaseKept = w2StageOff(W2Spoil::phaseKept);
        std::printf("  W2 SAW through the voice: %d of %d words off; calibration: no tune %d, the FM level row %d, "
                    "the old phase kept %d\n", w2, 600 * 16, noTune, levelRow, phaseKept);
        check(w2 == 0, "W2 SAW: the voice plays w2::Oscillator at the voice's pitch, no level factor, OSC CTRL inert");
        check(noTune > 0 && levelRow > 0 && phaseKept > 0, "calibration: the tune, a level factor and a kept phase show");
        for (int dual : {0, 1, 2, 3}) {
            const int off = w2DualOff(dual, dual), other = w2DualOff(dual, (dual + 1) % 4),
                      swapped = w2DualOff(dual, dual, true);
            std::printf("  W2 SAW DUAL %d, both channels: %d of %d words off; calibration: the next mode's record %d, "
                        "the lanes swapped %d\n", dual, off, 600 * 3 * 2 * 4, other, swapped);
            check(off == 0, "DUAL plays w2::Oscillator's two lanes with the dual mode's record");
            check(other > 0 && (swapped > 0) == (dual > 0), "calibration: another mode, and swapped lanes, show");
        }
        for (const auto& [from, to] : {std::pair{0, 2}, {3, 0}, {1, 3}}) {
            const int off = w2DualOff(from, from, false, to), kept = w2DualOff(from, from, false, to, true);
            std::printf("  W2 SAW DUAL %d to %d on held notes: %d words off; calibration: the change missed %d\n", from, to,
                        off, kept);
            check(off == 0 && kept > 0, "a held note takes DUAL's new record, its lanes and filters going on");
        }
        {
            // through the section: DUAL 0 gives equal channels, and DUAL moves no other type
            s::AnalogSection::Settings w;
            w.osc.wave = s::kW2Saw;
            const auto stereo = [](const s::AnalogSection::Settings& set, std::vector<float>& right) {
                return sectionNotes(set, {60}, 100, 4000, nullptr, 0.0f, &right);
            };
            std::vector<float> r0, r1, a0, a1;
            const auto l0 = stereo(w, r0);
            w.osc.dual = 1;
            const auto l1 = stereo(w, r1);
            s::AnalogSection::Settings a;
            const auto plain = stereo(a, a0);
            a.osc.dual = 3;
            const auto dual = stereo(a, a1);
            check(wordsOff(l0, r0) == 0 && wordsOff(l1, r1) > 3000 && wordsOff(l1, l0) > 3000,
                  "DUAL 0 gives equal channels, DUAL 1 each channel its own lane");
            check(wordsOff(plain, dual) == 0 && wordsOff(a0, a1) == 0, "DUAL leaves the ANALOG type as it was, word for word");
        }
        // the Wave 2's own pitch: 331.615 frames at 2F for note 60 (wave2-firmware.md 2.2.79)
        const double c3 = w2Hz(48), c4 = w2Hz(60), c5 = w2Hz(72);
        std::printf("  W2 SAW through the section: note 48 %.3f Hz, 60 %.3f, 72 %.3f\n", c3, c4, c5);
        check(std::abs(c4 - 261.763) < 0.05, "W2 SAW plays note 60 at the Wave 2's 261.76 Hz");
        check(std::abs(c3 - 130.882) < 0.05 && std::abs(c5 - 523.527) < 0.1,
              "and notes 48 and 72 an octave away: the meter can read 130.9 Hz");
        const auto n = s::waveNames(s::kW2Saw);
        check(std::string_view(n.type) == "W2" && std::string_view(n.category) == "ANALOG" && n.wave == "Saw",
              "the display names W2 ANALOG's saw: type, category and wave");
        const auto image = s::w2::loadWaveTables(argc > 1 ? std::filesystem::path(argv[1]).parent_path().parent_path()
                                                                / "wave2" / "bank0_CODE.bin"
                                                          : std::filesystem::path("no/such/image"));
        const s::w2::WaveTableImage* analogTables = image.available() ? &image : nullptr;
        {   // W2 ANALOG's other bank 0 waves (ticket 93), each moving to the next on held notes; 41, 42 and 44
            // on the image's tables (ticket 94), silent without it
            int off = 0, other = 1 << 30, shaped = 0, modulated = 0;
            for (int at = 0; at < s::kW2AnalogWaves; ++at) {
                off += w2StageOff(W2Spoil::none, nullptr, at, analogTables);
                other = std::min(other, w2StageOff(W2Spoil::nextTable, nullptr, at, analogTables));
                shaped += w2StageOff(W2Spoil::noShape, nullptr, at, analogTables) > 0;
                modulated += w2StageOff(W2Spoil::noModulation, nullptr, at, analogTables) > 0;
            }
            const int trio = int(std::ranges::find(s::kW2Analog, 13) - std::begin(s::kW2Analog));
            const int unbound = w2StageOff(W2Spoil::unbound, nullptr, trio);
            std::printf("  W2 ANALOG, %d waves through the voice: %d words off; calibration: the next wave's words at least %d, "
                        "OSC CTRL left out moves %d, its modulations left out %d, wave 13 with no key on %d\n",
                        s::kW2AnalogWaves, off, other, shaped, modulated, unbound);
            check(off == 0, "every W2 ANALOG wave plays w2::Oscillator under its bank 0 words, OSC CTRL its control words, DUAL inert");
            // the shape word reaches every pair but those of waves that read none: 0..5 (sine, triangle, saw,
            // the pulses) and 38 to 39 (the noises): six pairs; without the image 41, 42 and 44 are silent and
            // the pairs from 41 to 44, and 44 to wave 0, read none either
            const int unshaped = analogTables != nullptr ? 6 : 10;
            check(other > 0 && shaped == s::kW2AnalogWaves - unshaped && modulated == shaped && unbound > 0,
                  "calibration: another wave's words, the shape word or its modulations left out, an unbound voice show");
            // the list is the table's waves whose routine is not the silence, every one of them
            std::vector<int> playable;
            for (int w = 0; w < s::w2::kBank0Waves; ++w) {
                s::w2::OscWords words;
                if (s::w2::bank0Wave(w, words) && words.routine != s::w2::Oscillator::Routine::Silent) playable.push_back(w);
            }
            check(std::ranges::equal(playable, s::kW2Analog), "W2 ANALOG lists every bank 0 wave of w2_bank0.h but the silent ones");
            check(s::waveNames(s::selectedWave(s::kTypeW2, 0, 99)).wave == "Super Bright Square" && s::waveNames(s::kFirstW2).wave == "Sine",
                  "the display names W2 ANALOG's first wave and its last, past the end");
        }
        {   // W2 FM (ticket 96): content/wave2/fm_words.bin beside the Stage's image; silent without it
            const auto fm = s::w2::loadFmBank(argc > 1 ? std::filesystem::path(argv[1]).parent_path().parent_path() / "wave2" / "fm_words.bin"
                                                       : std::filesystem::path("no/such/file"));
            check(w2FmOff(nullptr, s::kW2FmCat, 5, 0) == 0, "W2 FM without fm_words.bin is silent");
            if (!fm.available()) {
                std::printf("  SKIP W2 FM through the voice: %s\n", fm.error.c_str());
            } else {
                // B Harmonic partial 5 (bank 1 wave 69, the pair routine's variant 1), D Inharm +3 st (wave 527)
                const int off = w2FmOff(&fm, s::kW2FmCat + 1, 5, 69) + w2FmOff(&fm, s::kW2FmCat + 8, 15, 527)
                                + w2FmOff(&fm, s::kW2FmCat, 0, 0);
                const int other = w2FmOff(&fm, s::kW2FmCat + 1, 5, 70), offset = w2FmOff(&fm, s::kW2FmCat + 8, 15, 527, true);
                std::printf("  W2 FM through the voice: %d words off; calibration: the next wave's words %d, the key offset kept %d\n",
                            off, other, offset);
                check(off == 0, "W2 FM plays w2::Oscillator under its bank 1 wave's words, at the pitch sum");
                check(other > 0 && offset > 0, "calibration: the next wave's words, the key offset kept show");
                // The osc envelope on the FM index: ATTACK, DECAY and RELEASE set, keys released at
                // call 250 (A Harmonic's pair routine and B Harmonic's chain); against a reference
                // whose ENV AMT is 0, the envelope must show
                const s::AdrBytes env{.attack = 60, .decay = 80, .release = 70};
                const int envOff = w2FmOff(&fm, s::kW2FmCat, 0, 0, false, env, 250)
                                   + w2FmOff(&fm, s::kW2FmCat + 1, 5, 69, false, env, 250);
                const int noEnv = w2FmOff(&fm, s::kW2FmCat + 1, 5, 69, false, env, 250, 0.0f);
                std::printf("  W2 FM, osc envelope ATTACK 60 DECAY 80 RELEASE 70, key off at 250: %d words off; "
                            "calibration: a reference without ENV AMT %d\n", envOff, noEnv);
                check(envOff == 0, "W2 FM: the osc envelope's attack, decay and release move the FM index, word for word");
                check(noEnv > 0, "calibration: the same notes without the osc envelope on the index show");
            }
        }
        // WAVE TABLE (ticket 90): the Wave 2 image beside the Stage's (argv[1], content/firmware)
        s::AnalogSection::Settings t;
        t.osc.wave = s::selectedWave(s::kTypeW2, 1, 5);
        const auto silent = sectionNotes(t, {60}, 100, 4000);
        check(std::ranges::all_of(silent, [](float x) { return x == 0.0f; }), "WAVE TABLE without the image is silent");
        const auto missing = s::w2::loadWaveTables("no/such/image");
        check(!missing.available() && missing.error.find("absent") != std::string::npos, "a missing image: no table, and why");
        std::string why;
        check(!s::w2::WaveTableImage::read(std::vector<unsigned char>(4u << 20), &why).available() && !why.empty(),
              "another file of that size: no table, and why");
        if (!image.available()) {
            std::printf("  W2 WAVE TABLE: %s; only its silence is checked\n", image.error.c_str());
        } else {
            int off = 0, next = 1 << 30, loud = 0;
            float least = 1e9f, most = 0.0f;
            for (int k = 0; k < s::w2::kWaveTables; ++k) {
                off += w2StageOff(W2Spoil::none, &image, k);
                next = std::min(next, w2StageOff(W2Spoil::nextTable, &image, k));
                t.osc.wave = s::selectedWave(s::kTypeW2, 1, k);
                const auto x = sectionNotes(t, {60}, 100, 8000, nullptr, 0.0f, nullptr, s::kLanesBoth, &image);
                float p = 0.0f;
                for (float v : x) p = std::max(p, std::fabs(v));
                loud += p > 1e-3f, least = std::min(least, p), most = std::max(most, p);
            }
            t.osc.wave = s::kW2Saw;
            float sawPeak = 0.0f;
            for (float v : sectionNotes(t, {60}, 100, 8000)) sawPeak = std::max(sawPeak, std::fabs(v));
            const int unbound = w2StageOff(W2Spoil::unbound, &image, 5),
                      kept = w2StageOff(W2Spoil::tableKept, &image, 5), tune = w2StageOff(W2Spoil::noTune, &image, 5);
            std::printf("  W2 WAVE TABLE, 55 tables through the voice: %d words off; calibration: the next table at least %d, "
                        "no key on %d, the change on held notes missed %d, no tune %d\n", off, next, unbound, kept, tune);
            check(off == 0, "every table plays w2::Oscillator's 0x12406F on its record, OSC CTRL and DUAL inert");
            check(next > 0 && unbound > 0 && kept > 0 && tune > 0,
                  "calibration: another table, an unbound voice, a table change missed and the tune show");
            std::printf("  W2 WAVE TABLE note 60 peaks %.4f .. %.4f, SAW %.4f\n", least, most, sawPeak);
            // read unsigned, the tables peaked at 0.66 and over (wave2-firmware.md 2.2.80)
            check(loud == s::w2::kWaveTables && most < 0.5f, "every table sounds, its samples signed");
            const double a = w2Hz(60, &image, 24), b = w2Hz(72, &image, 24);
            std::printf("  W2 WAVE TABLE 25 through the section: note 60 %.3f Hz, 72 %.3f\n", a, b);
            check(std::abs(a - c4) < 0.05 && std::abs(b - c5) < 0.1, "a table plays the Saw's pitch");
        }
        const auto wt = s::waveNames(s::selectedWave(s::kTypeW2, 1, 99));
        check(s::selectedWave(s::kTypeW2, 1, 99) == s::kFirstW2Fm - 1 && std::string_view(wt.category) == "WAVE TABLE"
                  && wt.wave == "Table 55",
              "a position past WAVE TABLE's list reads its last, table 55");
        const auto fm = s::waveNames(s::selectedWave(s::kTypeW2, 99, 99));
        check(s::selectedWave(s::kTypeW2, 99, 99) == s::kSelectableWaves - 1 && std::string_view(fm.category) == "E Inharm"
                  && fm.wave == "+48 st" && s::w2FmWave(s::kSelectableWaves - 1) == 9 * 64 + 60,
              "a position past W2's lists reads their last, E Inharm +48 st (bank 1 wave 636)");
    }
    const int lone = loneLaneOff();
    std::printf("  one live lane among idle ones, its envelope moving: %d of %d words off\n", lone, 400 * 4);
    check(lone == 0, "a lane that alone rebuilds its coefficients reaches the registers");
    {
        const int sus = sustainLevelsOff(SustainRef::wave2);
        const int unmoved = sustainLevelsOff(SustainRef::unmoved);
        const int stage4 = sustainLevelsOff(SustainRef::stage4);
        std::printf("  amp SUSTAIN 32 then 0 and filter SUSTAIN 96 on one lane, OFF on another: %d of %d levels off, "
                    "SUSTAIN never moved: %d off; the Stage 4's ADRs: %d off\n", sus, 900 * 4, unmoved, stage4);
        check(sus == 0, "a SUSTAIN lane runs the Wave 2's envelopes, an OFF lane the Stage 4's ADRs (ticket 24)");
        check(unmoved > 0, "calibration: SUSTAIN moved under a held key shows");
        check(stage4 > 0, "calibration: the Stage 4's ADR misses the SUSTAIN lane");
    }
    {
        float peak = 0.0f, ignored = 0.0f;
        int retrigger = -1, unused = -1;
        const int on = transientLevelsOff(false, peak, retrigger), plain = transientLevelsOff(true, ignored, unused);
        std::printf("  TRANSIENT on one SUSTAIN lane, off on another: %d of %d levels off, peak %.4f, "
                    "retrigger at call %d; the fast attack ignored: %d off\n", on, 600 * 4, peak, retrigger, plain);
        check(retrigger > 0, "the retrigger falls inside the boost");
        check(on == 0, "TRANSIENT runs the Wave 2's fast attack on the amp envelope alone, a retrigger "
                       "mid-boost from 1 (ticket 68)");
        check(peak > 1.0f, "and its boost lifts the level above 1");
        check(plain > 0, "calibration: the plain attack misses the TRANSIENT lane");
    }
    {
        const int on = startFlagLevelsOff(false, false), ignored = startFlagLevelsOff(true, false),
                  ampOnly = startFlagLevelsOff(false, true);
        std::printf("  the key-on start flag on one SUSTAIN lane, off on another: %d of %d levels off; "
                    "the flag ignored: %d off; on the amp envelope alone: %d off\n", on, 300 * 4, ignored, ampOnly);
        check(on == 0, "the start flag starts the amp at 0.9 and the filter envelope at 1 (tickets 67, 72)");
        check(ignored > 0, "calibration: a start from 0 misses the flagged lane");
        check(ampOnly > 0, "calibration: the filter envelope's start from 1 shows");
    }
    {
        int count = 0, one = 0;
        const float rise = heldLevelRise(false, count), raised = heldLevelRise(true, one);
        std::printf("  %d held notes, every ADR and ADSR: the amp level rises by %g at most once it has fallen; SUSTAIN "
                    "raised under the key: by %g a pass\n", count, double(rise), double(raised));
        check(rise == 0.0f, "a held note's amp envelope never rises after its decay");
        check(raised > 0.0f, "calibration: SUSTAIN raised under the key shows");
    }
    {
        const int modes = oscModeLevelsOff(false), swapped = oscModeLevelsOff(true);
        std::printf("  OSC ENV MODE AD, AR and OFF on three lanes: %d of %d levels off; AD and AR swapped: %d\n",
                    modes, 700 * 3, swapped);
        check(modes == 0, "OSC ENV MODE runs the Wave 2's mod envelope, OFF the Stage 4's ADR (ticket 24)");
        check(swapped > 0, "calibration: AD and AR swapped miss");
    }
    {
        // INV ENV (ticket 24): the cutoff of level L inverted is the plain one of 1 - L
        s::AnalogVoices group;
        group.start(2, 60, 100, {}, s::AnalogSection::kStageRate);
        s::FilterSettings plain;
        plain.baseIndex = 60.0f;
        plain.envAmount = 90;
        s::FilterSettings inv = plain;
        inv.envInvert = true;
        int off = 0;
        for (const float l : {0.0f, 0.25f, 0.5f, 1.0f})
            off += std::bit_cast<std::uint32_t>(group.cutoffIndex(2, inv, l))
                   != std::bit_cast<std::uint32_t>(group.cutoffIndex(2, plain, 1.0f - l));
        const bool moves = group.cutoffIndex(2, inv, 0.0f) != group.cutoffIndex(2, plain, 0.0f);
        std::printf("  INV ENV: %d of 4 levels off 1 - level\n", off);
        check(off == 0 && moves, "INV ENV puts the filter envelope's 1 - level on the cutoff");
        s::AnalogSection::Settings st;
        st.envInvert = true;
        check(s::AnalogSection::filterFor(st).envInvert, "the section passes INV ENV to its filter settings");
    }
    const int latch = driveLatchOff(false), relatched = driveLatchOff(true);
    std::printf("  DRIVE moved mid-note: %d words off; the curve read live: %d\n", latch, relatched);
    check(latch == 0, "DRIVE's gains follow the panel at once, its curve the note-on's (ticket 20)");
    check(relatched > 0, "calibration: the curve read live misses");
    {
        const auto serial = played(0, false);
        const auto threads = played(3, false);
        const auto nudged = played(3, true);
        const int off = wordsOff(threads, serial), shown = wordsOff(nudged, serial);
        std::printf("  workers: 3 threads against none, %d of %zu frames off; a note nudged: %d\n", off,
                    serial.size(), shown);
        std::printf("  the passage's words: hash %016llx, against %016llx; nudged %016llx\n",
                    (unsigned long long)wordsHash(serial), (unsigned long long)kPassageWordsHash,
                    (unsigned long long)wordsHash(nudged));
        check(wordsHash(serial) == kPassageWordsHash && wordsHash(threads) == kPassageWordsHash,
              "the passage is word for word the section's baked words");
        check(wordsHash(nudged) != kPassageWordsHash, "calibration: the nudged passage misses the hash");
        check(off == 0, "the voice groups on worker threads are the same words as on one thread");
        check(shown > 0, "calibration: a note a semitone off shows");
    }
    // the noise waves (ticket 16): one generator stream for the section's voices, each voice's
    // place in it given before the groups render, so threads give the serial words
    {
        int off = 0, shown = 0;
        for (const int w : {firstOf("PURE") + 6, firstOf("MISC"), firstOf("MISC") + 1}) {
            const auto serial = played(0, false, w);
            off += wordsOff(played(3, false, w), serial);
            shown += wordsOff(played(3, true, w), serial) > 0;
        }
        std::printf("  the noise waves' passage: 3 threads against none, %d frames off; a note nudged shows on %d of 3\n",
                    off, shown);
        check(off == 0, "the noise stream gives the same words on worker threads as on one thread");
        check(shown == 3, "calibration: a note a semitone off shows");
    }
    {
        int threads = 0;
        const int off = poolModeOff(threads);
        std::printf("  worker pool: %d of 120 jobs in another floating-point mode, on %d threads\n", off, threads);
        check(off == 0 && threads > 1, "the workers run each job in the caller's FTZ / DAZ mode");
    }
    // the same under FTZ / DAZ, the plugin's audio-thread mode: the workers take the caller's
    {
        const unsigned csr = _mm_getcsr();
        golden::flushDenormals();
        const auto serial = played(0, false);
        const auto threads = played(3, false);
        _mm_setcsr(csr);
        const int off = wordsOff(threads, serial);
        std::printf("  workers under FTZ / DAZ: %d of %zu frames off\n", off, serial.size());
        check(wordsHash(serial) == kPassageWordsHash, "under FTZ / DAZ too, the passage is the baked words");
        check(off == 0, "under FTZ / DAZ too, worker threads give the words of one thread");
    }
    {
        int n = 0, nFlushed = 0, nBad = 0;
        const int off = decimatorOff(false, false, n), flushed = decimatorOff(false, true, nFlushed);
        const int bad = decimatorOff(true, false, nBad);
        std::printf("  decimator, eight frames a register: %d of %d words off Down::push, under FTZ / DAZ %d of %d; "
                    "a nudged input after silence: %d\n", off, 2 * n, flushed, 2 * nFlushed, bad);
        check(off == 0 && flushed == 0,
              "the decimator is Down::push word for word, through silence, -0, denormals and uneven slices");
        check(bad > 0, "calibration: a nudged input shows");
    }
    {
        s::AnalogSection section;
        section.prepare();
        check(section.latencyF() == 16.5, "the section's latency is the 2F decimator's 16.5 F frames");
    }

    {
        // a key down again takes no voice in poly; one KB HOLD holds takes one more, and they end together
        // (tests/golden/transpose_arm.h, kKeySteps)
        s::AnalogSection section;
        section.prepare();
        section.set(set);
        section.noteOn(60, 100), section.noteOn(60, 100);
        check(section.activeVoices() == 1, "a key down again takes no voice");
        section.noteOn(60, 100, true);
        check(section.activeVoices() == 2, "one KB HOLD holds, pressed again, takes one more");
        section.noteOff(60);
        check(!section.sounding(60), "and both are released together");
    }

    // the pool and the pedal
    s::AnalogSection pool;
    pool.prepare();
    pool.set(set);
    for (int n = 0; n < 49; ++n) pool.noteOn(30 + n, 100);
    const int stealing = pool.activeVoices();
    {
        std::vector<float> l(64), r(64);
        pool.render(l.data(), r.data(), 64);
    }
    std::printf("  49 held notes: %d voices, %d once the stolen one has faded out\n", stealing, pool.activeVoices());
    check(stealing == s::AnalogSection::kVoices + 1 && pool.activeVoices() == s::AnalogSection::kVoices,
          "49 held notes keep 48 voices, the stolen one until its fade ends");
    const int free = idleAfterRelease(false), pedal = idleAfterRelease(true);
    std::printf("  released: %d voice(s) left, then %d; under the pedal: %d, then %d once lifted\n", free / 10,
                free % 10, pedal / 10, pedal % 10);
    check(free / 10 == 0, "a released note falls idle");
    check(pedal / 10 == 1 && pedal % 10 == 0, "the pedal holds it until lifted");

    // A steal: the DSP fades the old voice out, then starts the new one
    {
        int words = 0;
        const int fade = fadeWordsOff(false, words), bad = fadeWordsOff(true, words);
        std::printf("  a stolen voice's levels: %d of %d words off the firmware's; from one ulp off: %d\n", fade, words, bad);
        check(fade == 0, "a steal's fade is the firmware's, word for word, and as long");
        check(bad > 0, "calibration: a level one ulp off shows");
        const StealOff off = stealOff();
        std::printf("  a stolen voice: %.4f off the firmware's fade (cut at once %.4f), its slot's new one %.6f off a "
                    "start after it (a pass early %.4f), %.6f left of one let go meanwhile\n",
                    off.fade, off.cut, off.start, off.early, off.dropped);
        // the decimator spreads the level's steps, 4 % a pass, over its kernel
        check(off.fade < 0.03f, "a stolen voice fades out on the firmware's record, not at once");
        check(off.start < 1e-4f, "the new voice starts when the stolen one has faded out");
        check(off.cut > 0.1f && off.early > 1e-2f, "calibration: a cut at once, and a start a pass early, show");
        check(off.dropped == 0.0f, "the new voice never sounds when its key is up by then");
    }

    // Several layers (ticket 19): two and three layers of SynthLayers, each with its own settings,
    // are each layer's section played alone, rendered into the same buffers in turn, word for word
    // (no voice stolen here); calibrated by a layer whose PAN the lone section lacks
    {
        s::AnalogSection::Settings layer[3] = {set, set, set};
        layer[0].filterType = s::FilterType::Lp24;
        layer[1].osc.wave = firstOf("SUB OSC");
        layer[1].octave = 1;
        layer[1].layerLevel = 90;
        layer[1].layerPan = -30;
        layer[2].osc.wave = firstOf("SHAPE");
        layer[2].osc.unison = 1;
        layer[2].adr.attack = 40;
        layer[2].layerLevel = 110;
        layer[2].layerPan = 45;
        // the same keys to `count` layers of `layers`, or to the lone sections `alone`
        const auto play = [&](int count, s::SynthLayers* layers, s::AnalogSection* alone, std::vector<float>& l,
                              std::vector<float>& r) {
            constexpr int kBlock = 300, kBlocks = 12;
            l.assign(kBlock * kBlocks, 0.0f);
            r.assign(kBlock * kBlocks, 0.0f);
            for (int b = 0; b < kBlocks; ++b) {
                for (int k = 0; k < count; ++k) {
                    s::AnalogSection& sec = layers != nullptr ? (*layers)[k] : alone[k];
                    if (b == 0)
                        for (int n : {48, 52, 55, 60}) sec.noteOn(n, 70 + 10 * k);
                    if (b == 6) sec.noteOff(52);
                }
                float* bl = l.data() + b * kBlock;
                float* br = r.data() + b * kBlock;
                if (layers != nullptr) layers->render(bl, br, kBlock);
                else
                    for (int k = 0; k < count; ++k) alone[k].render(bl, br, kBlock);
            }
        };
        // the lone sections of `settings`, played
        const auto aloneRun = [&](int count, const s::AnalogSection::Settings* settings, std::vector<float>& l,
                                  std::vector<float>& r) {
            auto alone = std::make_unique<s::AnalogSection[]>(3);
            for (int k = 0; k < 3; ++k) {
                alone[std::size_t(k)].prepare();
                alone[std::size_t(k)].set(settings[k]);
            }
            play(count, nullptr, alone.get(), l, r);
        };
        for (const int count : {2, 3}) {
            auto layers = std::make_unique<s::SynthLayers>();
            layers->prepare();
            for (int k = 0; k < 3; ++k) (*layers)[k].set(layer[k]);
            std::vector<float> ll, lr, al, ar;
            play(count, layers.get(), nullptr, ll, lr);
            aloneRun(count, layer, al, ar);
            const int off = wordsOff(ll, al) + wordsOff(lr, ar);
            s::AnalogSection::Settings unpanned[3] = {layer[0], layer[1], layer[2]};
            unpanned[1].layerPan = 0;
            aloneRun(count, unpanned, al, ar);
            const int calib = wordsOff(ll, al) + wordsOff(lr, ar);
            std::printf("  %d layers against %d sections alone: %d of %zu words off; layer B's PAN left out: %d\n", count,
                        count, off, ll.size() + lr.size(), calib);
            check(off == 0, count == 2 ? "two layers are each layer's section alone, word for word"
                                       : "three layers are each layer's section alone, word for word");
            check(calib > 0, "calibration: a layer's PAN left out shows");
        }
        // PAN's words (nd-matrix-1 synth-knob-laws.csv): unity at 0, 4/3 and 0 at the ends
        const auto c0 = s::AnalogSection::panGains(0), r60 = s::AnalogSection::panGains(60),
                   l60 = s::AnalogSection::panGains(-60), r30 = s::AnalogSection::panGains(30);
        check(c0[0] == 1.0f && c0[1] == 1.0f, "PAN 0 is 1 exactly on both channels");
        check(r60[0] == 0.0f && r60[1] == float(4.0 / 3.0) && l60[0] == float(4.0 / 3.0) && l60[1] == 0.0f
                  && r30[0] == float(0.5 * 3.5 / 3.0) && r30[1] == float(1.5 * 2.5 / 3.0),
              "PAN: L = (1 - x)(3 + x) / 3, R = (1 + x)(3 - x) / 3");
        // the layer's channels times those gains, after its gain: word for word
        {
            auto a = std::make_unique<s::AnalogSection>(), p = std::make_unique<s::AnalogSection>();
            auto panned = layer[2];
            panned.layerPan = 30;
            auto centred = panned;
            centred.layerPan = 0;
            a->prepare();
            p->prepare();
            a->set(centred);
            p->set(panned);
            a->noteOn(57, 100);
            p->noteOn(57, 100);
            std::vector<float> al(2000, 0.0f), ar(2000, 0.0f), pl(2000, 0.0f), pr(2000, 0.0f);
            a->render(al.data(), ar.data(), 2000);
            p->render(pl.data(), pr.data(), 2000);
            int off = 0;
            for (std::size_t i = 0; i < al.size(); ++i) off += pl[i] != al[i] * r30[0] || pr[i] != ar[i] * r30[1];
            check(off == 0, "PAN scales the layer's left and right after its gain, word for word");
        }
        // LFO GROUP (patch-nav ticket 18): layer B, its LFO restarted under way, sounds under GROUP as if it
        // had never left layer A's phase, word for word, in slices; alone, or at another RATE, on its own
        {
            s::AnalogSection::Settings moved = set;
            moved.lfoDest = int(s::LfoDest::Pitch), moved.lfoAmount = 100, moved.lfoRate = 80, moved.lfoWave = 0;
            const auto playB = [&](bool restarted, bool grouped, int rate) {
                auto layers = std::make_unique<s::SynthLayers>();
                layers->prepare();
                auto b = moved;
                b.lfoRate = rate;
                for (int k = 0; k < 3; ++k) (*layers)[k].set(k == 1 ? b : moved);
                std::vector<float> own(6000, 0.0f), others(6000, 0.0f);
                const bool before = grouped && rate == 80;   // at another RATE, GROUP goes on after the restart
                const auto run = [&](int from, int to) {
                    for (int done = from, step = 41; done < to; done += step, step = step % 397 + 41) {
                        layers->groupLfos(from == 0 ? before : grouped);
                        const int n = std::min(step, to - done);
                        layers->render({{{others.data(), others.data()}, {own.data() + done, others.data()}, {others.data(), others.data()}}}, n);
                    }
                };
                run(0, 2000);
                if (restarted) {
                    auto saw = b;
                    saw.lfoWave = 1;
                    (*layers)[1].set(saw);
                    layers->groupLfos(before);
                    (*layers)[1].set(b);
                }
                (*layers)[1].noteOn(57, 100);
                run(2000, 6000);
                return own;
            };
            const auto with = playB(false, true, 80);
            check(wordsOff(playB(true, true, 80), with) == 0, "LFO GROUP: a layer joins layer A's phase");
            check(wordsOff(playB(true, false, 80), with) > 0, "calibration: without GROUP its restart shows");
            check(wordsOff(playB(true, true, 30), playB(true, false, 30)) == 0, "a layer at another RATE keeps its own phase");
            auto a = std::make_unique<s::AnalogSection>(), b = std::make_unique<s::AnalogSection>();
            auto clocked = moved;
            clocked.lfoClock = true;   // S/H steps with the clock it reads, not with the phase alone
            a->set(moved), b->set(clocked);
            const bool apart = !b->sameLfo(*a);
            a->set(clocked);
            check(apart && b->sameLfo(*a), "MST CLK on one layer alone: not the same LFO, to join again once both have it");
        }
        // one pool for the layers: 17 keys on three layers hold 48 voices, the 17th key's three stolen
        {
            auto layers = std::make_unique<s::SynthLayers>();
            layers->prepare();
            for (int k = 0; k < 3; ++k) (*layers)[k].set(layer[k]);
            for (int n = 0; n < 17; ++n)
                for (int k = 0; k < 3; ++k) (*layers)[k].noteOn(40 + n, 100);
            std::vector<float> l(64), r(64);   // the stolen ones fade out
            layers->render(l.data(), r.data(), 64);
            const int held = (*layers)[0].activeVoices() + (*layers)[1].activeVoices() + (*layers)[2].activeVoices();
            std::printf("  three layers, 17 keys: %d voices held (%d, %d, %d)\n", held, (*layers)[0].activeVoices(),
                        (*layers)[1].activeVoices(), (*layers)[2].activeVoices());
            check(held == s::VoicePool::kSlots, "three layers share one pool of 48: the 17th key steals");
        }
        // the noise streams across layers (ticket 16's layer trace): A and C on PURE 6, B on MISC 0,
        // twelve keys on each from C4 E4 G4, the layers in turn at each key (slots A-C4 0, B-C4 1,
        // C-C4 2, A-E4 3, .. 35, so every core plays and each layer fills two groups): every layer's
        // voices take their blocks of their core's one stream in slot order, word for word against
        // each layer by hand on those words; calibrated by a stream per layer (each layer's voices as
        // a lone section's). Then 3 worker threads against none, calibrated by layer B's E4 at
        // another velocity.
        {
            const int pure6 = firstOf("PURE") + 6, misc0 = firstOf("MISC");
            s::AnalogSection::Settings noisy[3] = {set, set, set};
            for (int k = 0; k < 3; ++k) {
                noisy[k].osc.wave = k == 1 ? misc0 : pure6;
                noisy[k].layerLevel = 127;
                noisy[k].layerPan = 0;
            }
            const std::vector<int> keys = {60, 64, 67, 48, 50, 52, 53, 55, 57, 59, 62, 65};
            constexpr int kFrames = 3000;
            const auto layered = [&](int workers, bool nudge) {
                auto layers = std::make_unique<s::SynthLayers>();
                (*layers)[0].setWorkers(workers);
                layers->prepare();
                for (int k = 0; k < 3; ++k) (*layers)[k].set(noisy[k]);
                for (int n : keys)
                    for (int k = 0; k < 3; ++k) (*layers)[k].noteOn(n, nudge && k == 1 && n == 64 ? 60 : 100);
                std::vector<float> l(kFrames, 0.0f), r(kFrames, 0.0f);
                for (int done = 0, step = 41; done < kFrames; done += step, step = step % 397 + 41)
                    layers->render(l.data() + done, r.data() + done, std::min(step, kFrames - done));
                return l;
            };
            std::vector<int> slotSteps;
            for (std::size_t n = 0; n < keys.size(); ++n)
                for (int k = 0; k < 3; ++k) slotSteps.push_back(s::noiseStepsOf(noisy[k].osc.wave));
            const auto shared = streamByHand(slotSteps);
            // the layers' sum by hand, in the layers' order; `perLayer`: each on a stream of its own
            const auto byLayers = [&](bool perLayer) {
                std::vector<float> sum(kFrames, 0.0f);
                for (int k = 0; k < 3; ++k) {
                    std::vector<NoiseAt> words;
                    for (std::size_t n = 0; n < keys.size(); ++n) words.push_back(shared[3 * n + std::size_t(k)]);
                    const auto part = byHand(noisy[k], keys, 100, kFrames, Fault::none, 0.0f, false,
                                             perLayer ? nullptr : &words);
                    for (int i = 0; i < kFrames; ++i) sum[std::size_t(i)] += part[std::size_t(i)];
                }
                return sum;
            };
            const auto got = layered(0, false);
            const int off = wordsOff(got, byLayers(false)), perLayer = wordsOff(got, byLayers(true));
            const int threads = wordsOff(layered(3, false), got), nudged = wordsOff(layered(3, true), got);
            std::printf("  three noise layers on one stream: %d of %d frames off, a stream per layer %d; 3 threads "
                        "against none %d, a velocity nudged %d\n", off, kFrames, perLayer, threads, nudged);
            check(off == 0, "the layers' noise voices share their core's stream, in slot order, word for word");
            check(perLayer > 0, "calibration: a stream per layer misses");
            check(threads == 0, "the shared noise streams give the same words on worker threads as on one thread");
            check(nudged > 0, "calibration: a velocity nudged shows");
        }
    }

    // MONO, LEGATO and their priority
    {
        const int off = heldKeysOff(false, [](int priority) { return priority; });
        const int poly = heldKeysOff(true, [](int priority) { return priority; });
        const int turned = heldKeysOff(false, [](int priority) { return (priority + 1) % 3; });
        std::printf("  MONO and LEGATO: %d of %d steps on another note than the ARM's; in poly %d, the priorities turned %d\n", off,
                    int(std::size(nordvst::golden::held_keys::kMono)), poly, turned);
        check(off == 0, "MONO and LEGATO play the key LAST, LO or HI picks, those the pedal holds counted");
        check(poly > 0 && turned > 0, "calibration: a poly section, or another priority, does not");
        check(leftAfterSwitch(s::AnalogSection::kMono) == 0 && leftAfterSwitch(s::AnalogSection::kLegato) == 0,
              "chords held from before MONO or LEGATO end with their keys");
        check(voiceSwitchOff() == 0, "VOICE switched under held keys: the keys the Stage 4 leaves sounding");
        const float last = goneBackRatio(s::AnalogSection::kLast, false), lo = goneBackRatio(s::AnalogSection::kLo, false);
        const float lastOther = goneBackRatio(s::AnalogSection::kLast, true), loOther = goneBackRatio(s::AnalogSection::kLo, true);
        std::printf("  a note gone back to: LAST %.3f, LO %.3f of its level at the ARM's velocity; at the other key's %.3f, %.3f\n", last, lo, lastOther, loOther);
        check(std::abs(last - 1.0f) < 0.02f && std::abs(lo - 1.0f) < 0.02f, "a note gone back to plays at the velocity the ARM gives it");
        check(std::abs(lastOther - 1.0f) > 0.2f && std::abs(loOther - 1.0f) > 0.2f, "calibration: the other key's velocity shows");
        const float keep = overlapRatio(s::AnalogSection::kLegato), again = overlapRatio(s::AnalogSection::kMono);
        std::printf("  level after an overlapping key: LEGATO %.3f, MONO %.3f of before\n", keep, again);
        // MONO no longer drops here: its attack starts again from the voice's level (2026-12-02),
        // shown over a decayed note below
        check(keep > 0.9f && again > 0.9f, "LEGATO goes on over a new key, MONO does not fall to rest");
        const float monoUp = retriggerRatio(s::AnalogSection::kMono), legatoOn = retriggerRatio(s::AnalogSection::kLegato);
        const float monoDrop = worstDropAtKeys(s::AnalogSection::kMono), legatoDrop = worstDropAtKeys(s::AnalogSection::kLegato);
        std::printf("  over a decayed note: MONO %.3f, LEGATO %.3f of before; the deepest drop at a key: MONO %.1f dB, LEGATO %.1f dB\n",
                    monoUp, legatoOn, monoDrop, legatoDrop);
        check(monoUp > 1.2f && legatoOn < 1.05f, "MONO starts the attack again, LEGATO goes on");
        check(monoDrop > legatoDrop - 6.0f, "MONO's retrigger drops no deeper than LEGATO's key changes (no click)");
    }

    // OCTAVE SHIFT (ticket 12): the pitch moves, the key tracking stays the played key's. With
    // KBD TRK off, note 60 an octave up is note 72, word for word; with it on, it is not
    {
        auto oct = set;
        oct.filterType = s::FilterType::Lp24;
        oct.kbdTrack = 0;
        oct.octave = 1;
        const std::vector<int> up = {60, 48}, played = {72, 60};
        auto plain = oct;
        plain.octave = 0;
        const int same = wordsOff(sectionNotes(oct, up, key, 2000), sectionNotes(plain, played, key, 2000));
        oct.kbdTrack = plain.kbdTrack = 3;
        const int tracked = wordsOff(sectionNotes(oct, up, key, 2000), sectionNotes(plain, played, key, 2000));
        oct.octave = 0;
        const int unshifted = wordsOff(sectionNotes(oct, up, key, 2000), sectionNotes(plain, played, key, 2000));
        std::printf("  OCTAVE +1: notes 60, 48 against 72, 60: %d of 2000 frames off; KBD TRK on %d; no shift %d\n",
                    same, tracked, unshifted);
        check(same == 0, "OCTAVE SHIFT moves the pitch by its octaves, word for word");
        check(tracked > 0 && unshifted > 0, "calibration: KBD TRK follows the played key, and no shift shows");
    }

    // The LFO's seams (CallMods, ticket 13): a call's cutoff, shape and pitch offsets are the
    // FREQ index, the OSC CTRL word (clipped) and a vibrato moved by them, word for word
    {
        const int mods = modsOff(9.5f, 0.2f, 0.03f), clipped = modsOff(-4.0f, 0.45f, -0.02f, true, true);
        const int unmoved = modsOff(9.5f, 0.2f, 0.03f, false);
        std::printf("  LFO seams: %d and %d (shape clipped, ENV TO PITCH) of 12000 words off; references unmoved %d\n", mods, clipped,
                    unmoved);
        check(mods == 0 && clipped == 0, "the LFO's cutoff, shape and pitch offsets move the index, OSC CTRL and the pitch");
        check(unmoved > 0, "calibration: unmoved references show");
    }

    // GLIDE: the DSP's step, the increment dt x 2^g (ticket 12)
    {
        double end = 0.0, unused = 0.0;
        const double step = glideStepOff(0.0f, end), longer = glideStepOff(1.0f, unused);
        std::printf("  GLIDE against the DSP, %d glides: the step %.1e off, the end %.1e octaves; a semitone longer %.1e\n",
                    int(std::size(golden::glide::kGlides)), step, end, longer);
        // the DSP's integer step loses up to a unit: 1e-4 of the slowest here
        check(step < 2.0e-4 && end < 2.0e-5, "GLIDE steps the pitch as the DSP does");
        check(longer > 2.0e-2, "calibration: a glide taken for a semitone longer shows");
        const int fast = glideOff(40, false), slow = glideOff(100, false), still = glideOff(40, true);
        std::printf("  GLIDE an octave down, knobs 40 / 100: %d / %d of 12000 words off; the pitch held: %d\n", fast,
                    slow, still);
        check(fast == 0 && slow == 0, "GLIDE slews the oscillator's pitch, word for word");
        check(still > 0, "calibration: a pitch that does not glide shows");
        // a vibrato of -0 (a sine at its zero) scales by exactly 1, as +0 does: the shared factor
        // keeps every lane's word
        check(s::CallMods{}.with(-0.0f, 0.0f).factor == 1.0f && s::CallMods{}.with(-0.0f, 0.0f).factorD == 1.0,
              "VIBRATO's factor at -0 is 1 exactly");
        // the section: who glides, as the DSP does on the ARM's key words
        int others = 0;
        for (const auto& who : golden::glide::kWho) {
            s::AnalogSection::Settings set;
            set.glide = who.knob;
            set.voiceMode = who.first ? s::AnalogSection::kPoly : who.mode;
            s::AnalogSection a;
            a.prepare();
            a.set(set);
            a.noteOn(60, 100);
            peakNext(a, 2000);
            if (who.detached) a.noteOff(60);
            set.voiceMode = who.mode;
            a.set(set);
            a.noteOn(72, 100);
            others += (a.glideLeft() != 0.0f) != who.glides;
        }
        check(others == 0, "GLIDE: MONO but at 0, LEGATO over a held key, neither on the first key after poly");
        // a glide goes on once its key is up and its voice has ended: the next key starts where it has got to
        {
            s::AnalogSection::Settings g;
            g.voiceMode = s::AnalogSection::kMono;
            g.glide = 64;
            g.adr.release = 0;
            s::AnalogSection a;
            a.prepare();
            a.set(g);
            a.noteOn(60, 100);
            peakNext(a, 200);
            a.noteOn(72, 100);
            a.noteOff(60);
            peakNext(a, 200);
            a.noteOff(72);
            peakNext(a, 2800);   // 1500 passes since the key, two frames each
            const double perPass = double(s::AnalogSection::glideRate(64)) * s::AnalogVoices::glideSpanOf(1.0f);
            const double want = -1.0 + 1500.0 * perPass, got = a.glideLeft();
            std::printf("  a glide 1500 passes on, its voice ended (%d left): %.4f octaves off its note, %.4f by hand\n", a.activeVoices(), got, want);
            check(a.activeVoices() == 0 && std::abs(got - want) < 20.0 * perPass, "a glide goes on past its voice's end");
            a.noteOn(72, 100);
            check(std::abs(a.glideLeft() - got) < 1.0e-6, "and the next key starts from there");
        }
        // MONO turned back on its way: the third key glides from where the pitch has got to, at GLIDE 127
        // still about the first key's, not from the second key's, two octaves up
        {
            s::AnalogSection::Settings g;
            g.voiceMode = s::AnalogSection::kMono;
            g.glide = 127;
            const auto crossings = [&](bool back) {
                s::AnalogSection a;
                a.prepare();
                a.set(g);
                a.noteOn(48, 100);
                peakNext(a, 2000);
                if (back) a.noteOn(72, 100);
                peakNext(a, 200);
                if (back) a.noteOn(48, 100), a.noteOn(72, 100), a.noteOn(72, 100), a.noteOn(48, 100);
                std::vector<float> l(8000, 0.0f), r(8000, 0.0f);
                a.render(l.data(), r.data(), 8000);
                int n = 0;
                for (std::size_t i = 1; i < l.size(); ++i) n += l[i - 1] < 0.0f && l[i] >= 0.0f;
                return n;
            };
            const int held = crossings(false), back = crossings(true);
            std::printf("  MONO, a key and back at GLIDE 127: %d periods, the held key's %d\n", back, held);
            check(held > 0 && std::abs(back - held) <= held / 10 + 1, "MONO glides from where the pitch has got to");
        }
        // MONO's first note after a MODE switch glides from nothing: the same words as the same
        // history with GLIDE off
        {
            s::AnalogSection::Settings g;
            g.voiceMode = s::AnalogSection::kMono;
            s::AnalogSection a, fresh;
            for (s::AnalogSection* x : {&a, &fresh}) {
                x->prepare();
                g.glide = x == &a ? 60 : 0;
                x->set(g);
                x->noteOn(48, 100);
                peakNext(*x, 512);
                x->noteOff(48);
                x->setSamples(true);
                x->setSamples(false);
                x->noteOn(60, 100);
            }
            std::vector<float> la(2048, 0.0f), ra(2048, 0.0f), lb(2048, 0.0f), rb(2048, 0.0f);
            a.render(la.data(), ra.data(), 2048);
            fresh.render(lb.data(), rb.data(), 2048);
            const int off = wordsOff(la, lb);
            std::printf("  MONO's first note after a MODE switch: %d of 2048 frames off one with GLIDE off\n", off);
            check(off == 0, "a MODE switch forgets the last note MONO glides from");
        }
        // LEGATO over an OCTAVE change: the glide starts from the pitch sounding, an octave off
        // the new one, not an octave jump: at the slowest GLIDE the next frames are the held
        // note's within a little
        {
            s::AnalogSection::Settings g;
            g.voiceMode = s::AnalogSection::kLegato;
            g.glide = 127;
            s::AnalogSection a, held;
            for (s::AnalogSection* x : {&a, &held}) {
                x->prepare();
                x->set(g);
                x->noteOn(60, 100);
                peakNext(*x, 4096);
            }
            g.octave = 1;
            a.set(g);
            a.noteOn(60, 100);
            std::vector<float> la(1024, 0.0f), ra(1024, 0.0f), lb(1024, 0.0f), rb(1024, 0.0f);
            a.render(la.data(), ra.data(), 1024);
            held.render(lb.data(), rb.data(), 1024);
            double d = 0.0, e = 0.0;
            for (int i = 0; i < 1024; ++i) d += double(la[i] - lb[i]) * (la[i] - lb[i]), e += double(lb[i]) * lb[i];
            const double rel = std::sqrt(d / e);
            std::printf("  LEGATO over OCTAVE +1 at GLIDE 127: %.4f of the held note's level moved\n", rel);
            check(rel < 0.2, "LEGATO glides from the pitch sounding across an OCTAVE change");
        }
    }

    // the bench: 48 voices held, every filter type with its envelope moving, one second at F a
    // run, against the clock. All on this thread (no workers: the work, not the threads' wall
    // time), pinned, a warm-up round, then `runs` rounds over the cases (argv[2], 3 by default):
    // each case's median with its spread (bench.h); the worst type's median is the figure
    set.adr.release = 64;
    set.filterAdr = {.attack = 90, .decay = 90, .release = 64};   // the envelope still moving at the end
    // the osc envelope on the pitch, its costliest route (a 2^x per voice per call), still moving
    set.oscAdr = {.attack = 90, .decay = 90, .release = 64};
    // on SUPER 0 (sixteen saws a voice, unison.h) and FM Harmonic A (stage 1, fm.h), the two
    // costliest waves
    const int super0 = firstOf("SUPER");
    set.osc = {.wave = super0, .shape = 0.5f, .envSteps = 30.0f, .envToPitch = true, .envVelocity = true,
               .unison = 3};   // UNISON 3: both lanes of every voice and pair (ticket 12)
    // the LFO on the cutoff at full depth, fast (ticket 13): the index moves every call
    set.lfoDest = int(s::LfoDest::Filter);
    set.lfoAmount = 127;
    set.lfoRate = 110;
    double worst = 0.0;
    // and, at UNISON 3, every family whose two-lane form is ported (ticket 12): SUB OSC 0
    const int subOsc = firstOf("SUB OSC");
    const int shape0 = firstOf("SHAPE");
    const int shapeSine0 = firstOf("SHAPE SINE");
    const int sync1 = firstOf("SYNC");
    const int misc2 = firstOf("MISC") + 2;
    const auto waveName = [&](int wave) {
        if (wave == shape0) return "SHAPE 0";
        if (wave == misc2) return "MISC 2";
        if (wave == sync1) return "SYNC 1";
        if (wave == shapeSine0) return "SHAPE SINE 0";
        return wave >= s::kFirstFm ? "FM A" : wave == super0 ? "SUPER 0" : wave == subOsc ? "SUB OSC 0" : "?";
    };
    const int fmA = s::selectedWave(s::kTypeFm, 0, 1);
    const int runs = argc > 2 ? std::max(1, std::atoi(argv[2])) : 3;
    {
        struct Case {
            int wave, unison;
            const char* type;
            s::AnalogSection::Settings set;
            int active = 0;
        };
        std::vector<Case> cases;
        // FM A at UNISON 1 too: its second pass adds weights 4..7, all 0 there (fm.h)
        for (const auto [wave, unison] : {std::pair{super0, 3}, {fmA, 3}, {fmA, 1}, {subOsc, 3}, {shape0, 3},
                                          {shapeSine0, 3}, {sync1, 3}, {misc2, 3}})
            for (const auto& [type, name] : kTypes) {
                set.osc.wave = wave;
                set.osc.unison = unison;
                set.filterType = type;
                cases.push_back({wave, unison, name, set});
            }
        bench::Pinned pinned;
        const auto shares = bench::rounds(int(cases.size()), runs, [&](int i) {
            Case& c = cases[std::size_t(i)];
            s::AnalogSection sec;
            sec.setWorkers(0);
            sec.prepare();
            sec.set(c.set);
            for (int n = 0; n < s::AnalogSection::kVoices; ++n) sec.noteOn(30 + n, 100);
            std::vector<float> bl(512, 0.0f), br(512, 0.0f);
            const int perSecond = int(fx::sharc::kFirmwareRateHz);
            const auto t0 = std::chrono::steady_clock::now();
            for (int done = 0; done < perSecond; done += 452) sec.render(bl.data(), br.data(), 452);
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            c.active = sec.activeVoices();
            return 100.0 * t;
        });
        for (std::size_t i = 0; i < cases.size(); ++i) {
            const Case& c = cases[i];
            const bench::Spread& share = shares[i];
            worst = std::max(worst, share.median);
            std::printf("  bench %-5s %s%s: 48 voices at 2F, %.2f %% of one core (%.2f .. %.2f, %d runs)\n", c.type,
                        waveName(c.wave), c.unison == 1 ? ", UNISON 1" : "", share.median, share.lo, share.hi, runs);
            check(c.active == s::AnalogSection::kVoices, "the bench kept 48 voices sounding");
        }
        // three layers (ticket 19), each case on all three, 16 keys on each: the pool's 48 voices in
        // three sections, all on this thread
        const auto layered = bench::rounds(int(cases.size()), runs, [&](int i) {
            Case& c = cases[std::size_t(i)];
            auto layers = std::make_unique<s::SynthLayers>();
            (*layers)[0].setWorkers(0);   // the layers' shared workers
            layers->prepare();
            for (int k = 0; k < 3; ++k) {
                (*layers)[k].set(c.set);
                for (int n = 0; n < 16; ++n) (*layers)[k].noteOn(30 + n, 100);
            }
            std::vector<float> bl(512, 0.0f), br(512, 0.0f);
            const int perSecond = int(fx::sharc::kFirmwareRateHz);
            const auto t0 = std::chrono::steady_clock::now();
            for (int done = 0; done < perSecond; done += 452) layers->render(bl.data(), br.data(), 452);
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            c.active = (*layers)[0].activeVoices() + (*layers)[1].activeVoices() + (*layers)[2].activeVoices();
            return 100.0 * t;
        });
        double worstLayered = 0.0;
        bool full = true;
        for (std::size_t i = 0; i < cases.size(); ++i) {
            worstLayered = std::max(worstLayered, layered[i].median);
            full = full && cases[i].active == s::VoicePool::kSlots;
        }
        check(full, "the three-layer bench kept 48 voices sounding");
        std::printf("  bench three layers x 16 voices: worst %.2f %% of one core (median)\n", worstLayered);
    }
    std::printf("  bench worst: %.2f %% of one core (median)\n", worst);

    // the usage: 0, 1, 8, 16 and 48 voices held on LP24, on SUB OSC 0 (a cheap wave) and SUPER 0
    // (the costliest), the same envelopes moving; best of three runs of one second each, on the
    // audio thread's clock (48 voices also with no workers: all the work on one thread)
    const auto usage = [&](int wave, int voices, int workers) {
        set.osc.wave = wave;
        set.filterType = s::FilterType::Lp24;
        double best = 1e9;
        for (int run = 0; run < 3; ++run) {
            s::AnalogSection bench;
            bench.setWorkers(workers);
            bench.prepare();
            bench.set(set);
            for (int n = 0; n < voices; ++n) bench.noteOn(40 + n, 100);
            std::vector<float> bl(512, 0.0f), br(512, 0.0f);
            const int perSecond = int(fx::sharc::kFirmwareRateHz);
            const auto t0 = std::chrono::steady_clock::now();
            for (int done = 0; done < perSecond; done += 452) bench.render(bl.data(), br.data(), 452);
            best = std::min(best, 100.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
        return best;
    };
    for (const int wave : {firstOf("SUB OSC"), super0}) {
        const char* name = wave == super0 ? "SUPER 0" : "SUB OSC";
        for (const int voices : {0, 1, 8, 16, 48})
            std::printf("  usage %-7s LP24, %2d voices: %.2f %% of one core\n", name, voices, usage(wave, voices, 2));
        std::printf("  usage %-7s LP24, 48 voices, no workers: %.2f %% of one core\n", name, usage(wave, 48, 0));
    }

    // the trigger path (ticket 14's arp steps): MONO under LO, key 60 down, note 64 plays through
    // trigger and not through noteOn (LO / HI does not filter a step); untrigger releases it
    // without falling back to key 60 (noteOff would), and leaves key 64's state alone
    {
        s::AnalogSection::Settings mono;
        mono.voiceMode = s::AnalogSection::kMono;
        mono.priority = s::AnalogSection::kLo;
        // on the heap: main's frame is shared by every check (the merge of ticket 15 overflowed it)
        const auto pa = std::make_unique<s::AnalogSection>(), pb = std::make_unique<s::AnalogSection>(),
                   pc = std::make_unique<s::AnalogSection>();
        s::AnalogSection &a = *pa, &b = *pb, &c = *pc;
        for (s::AnalogSection* x : {&a, &b, &c}) {
            x->prepare();
            x->set(mono);
            x->noteOn(60, 100);
        }
        a.trigger(64, 100);
        b.noteOn(64, 100);
        const bool step = a.sounding(64), byNoteOn = b.sounding(64);
        a.untrigger(64);
        c.trigger(64, 100);
        c.noteOff(64);
        const bool after = a.sounding(60) || a.sounding(64), byKey = c.sounding(60);
        std::printf("  MONO, LO, key 60 down: 64 sounds by trigger %d, by noteOn %d; after untrigger something "
                    "sounds %d, after noteOff 60 sounds %d\n", step, byNoteOn, after, byKey);
        check(step && !after, "a triggered note sounds whatever LO / HI says, and untrigger ends it alone");
        check(!byNoteOn && byKey, "calibration: noteOn is outranked, and noteOff falls back to the key");
    }

    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
