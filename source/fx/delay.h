#pragma once
// DELAY, one layer's unit: prepare / set / processBlock. The cadence is the
// rack's.
//
// Two sources, kept apart.
//
// VERIFIED, firmware: the laws that turn the panel into numbers. They come
// from nd-matrix-1 crates/nord-core/src/fx (PolyForm Noncommercial 1.0.0):
//   - TEMPO (kDlyRateClkDiv, 14 bits): fw_delay_time.rs. The handler
//     0xC010C514 searches the threshold table for a fractional index k, a
//     time in ms; the tap word is min(61438, floor(43.402339 k)) and an input
//     echoes word + 2 frames later at F. That is 20 ms to 1.416 s.
//   - tempo sync (kDlyClkEnable, MST CLK): fw_delay_sync.rs, ported below as
//     delay_law::syncWord: TEMPO picks one of 17 divisions of the Master
//     Clock, whose names are the firmware's own list (pointers 0xC02C093C,
//     OS v1.66). ASSUMED there: that the synced time reaches the unit on the
//     free one's scale. A host's tempo outside 30..240 bpm takes the bound
//     (masterClockRate's range).
//   - MIX (kDlyMix): send min(1, (v / 64)^2), dry min(1, (2 - v / 64)^2),
//     tap at unity (fw_map.rs delay_send / delay_dry, engine unit_to_ui).
//   - FEEDBACK (kDlyFbkAmt): v / 127 (fw_map.rs delay_feedback).
//
// ASSUMED, engine, not firmware: everything that makes the sound of the line.
// The firmware's line routine is not decoded: nd-matrix-1 ports 0x1206B0 as
// FwDelay but never wires it, and the ring variant 0x120AB5 is not ported.
// So the line, its interpolated read, ping-pong, the HP / LP / BP filters,
// ANALOG (an 80 ms slew of the read position and a tanh in the loop) and the
// feedback effects CHOR, VIBE, ENS, FLAM and SPACE are nd-matrix-1's engine
// delay (delay.rs process_delay, process_delay_fx, target_delay_samples, with
// mod.rs read_ring_interpolated and DELAY_LINE_LEN, types.rs DFX_*), ported
// in its order of operations with its firmware-law branches on
// (firmware_fx.delay_time and delay_laws). Every rate, depth, corner, slew
// and mix inside them is the engine's guess, not a measurement; the user
// allowed this one exception to the firmware-only rule. Also the engine's:
// the 0.95 ceiling on the feedback and the +-4 clamp of what the line stores.
//
// This project's own choices, also ASSUMED: switching on clears the line and
// every state of the unit and snaps the read position to TEMPO, which is what
// a fresh nd-matrix-1 chain after a program load (snap_delay_time) holds.
// Moving a knob, the effect or the filter while on keeps the line, as the
// engine does. Switched off, the unit passes the signal through. The line is
// not cleared by stores, which would be 1 MB on the audio thread: it counts
// the samples written since the switch-on, and a read of one not yet written
// reads zero, which is what a cleared line holds. The effect rings, about
// 40 KB, are still cleared by stores.
//
// Departures from the engine, which follow the Stage 4's manual (v1.6x, pp. 50
// and 51); neither is read from the firmware:
//   - the FILTER and ANALOG's saturation are on every repeat, the first one
//     included ("all delay taps are passed through" the filter; a distortion
//     "with each tap"). The engine's output left before them, so at FEEDBACK 0
//     neither did anything. What the line stores is the engine's.
//   - ENS's taps hear both channels, the mono sum the engine means them to: it
//     wrote that sum into a slot it then restored to the left input.
// Engine behaviour kept as it is, though it may not be the hardware's:
// without ANALOG a TEMPO move jumps the read position at once, which clicks.
//
// The rate: the laws are times at F = 43 402.34 Hz; the rack runs the unit
// there (rack.h). Below 44 kHz it runs at the host rate: the time law then
// scales by fs / F, as the engine's echo_samples_at, and the engine's filters
// and effect rates are computed at that rate.
//
// No allocation after construction: the line is the engine's 131 072 frames
// (3.0 s at F; the law needs 61 440), allocated with the unit.

#include "fx/delay_table.h"
#include "fx/sharc.h"
#include "cr_math.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

namespace nordvst::fx {

// The firmware's time laws (VERIFIED, see above): v is the 14-bit TEMPO value.
namespace delay_law {

inline constexpr int kMaxRate = 16383;
inline constexpr double kSamplesPerIndex = 43.402339;   // F / 1000 as the ARM rounds it
inline constexpr double kMaxSamples = 61438.0;
inline constexpr float kEchoLatency = 2.0f;             // input to first echo beyond the word

// The fractional table index k of v, a time in ms (0xC010C514, f64).
inline double index(int v) {
    constexpr int kTop = 16256, kCoarse = 46, kCoarseFloor = 28;
    const auto& t = delay_table::kThreshold;
    // the handler's coarse stride lands on its floor entry only for this table
    static_assert(delay_table::kLen == 1501 && (delay_table::kLen - 1 - kCoarseFloor) % kCoarse == 0);
    static_assert(delay_table::kThreshold[20] == kTop);
    if (v >= kTop) return 20.0;
    if (v <= 0) return 1500.0;
    int i = delay_table::kLen - 1;
    while (i != kCoarseFloor && v > t[i - kCoarse]) i -= kCoarse;
    while (v > t[i]) --i;
    if (v == t[i]) return double(i);
    return double(i) + double(t[i] - v) / double(t[i] - t[i + 1]);
}

// TEMPO's v of taps `ms` apart (0xC01824CC, VERIFIED run, OS v1.66): the table read the other way, whatever
// MST CLK says; nothing past the longest time.
inline std::optional<int> tapped(double ms) {
    const long at = std::lround(ms);
    return at < delay_table::kLen ? std::optional<int>(delay_table::kThreshold[at]) : std::nullopt;
}

// The tap word c[0x15] of a time in ms: min(61438, floor(K ms)), an integer.
inline float wordFromMs(double ms) { return float(std::min(std::floor(kSamplesPerIndex * ms), kMaxSamples)); }

// The free running tap word of v.
inline float word(int v) { return wordFromMs(index(v)); }

// Tempo sync: the division v picks, 0 .. 16, and its name.
inline int division(int v) { return delay_table::kDivision[std::clamp(v >> 7, 0, 127)]; }
inline constexpr const char* kDivisionNames[17] = {"1/2",  "1/4D",  "1/2T", "1/4S",  "1/4",  "1/8D",  "1/4T", "1/8S", "1/8",
                                                   "1/16D", "1/8T", "1/16S", "1/16", "1/16T", "1/32", "1/32T", "1/64"};

// The word of v at the Master Clock's bpm.
inline float syncWord(int v, double bpm) {
    const int n = division(v);
    const double ratio = double(std::bit_cast<float>(delay_table::kRatioBits[n]));
    // f64 arithmetic, then the handler's round trip through f32
    return wordFromMs(double(float(ratio * 4.0 * 60000.0 / std::clamp(bpm, 30.0, 240.0))));
}

} // namespace delay_law

class Delay {
public:
    static constexpr int kNone = 0, kChorus = 1, kVibe = 2, kEnsemble = 3, kFlam = 4, kSpace = 5;
    static constexpr int kEffects = 6;
    static constexpr int kFilterNone = 0, kHp = 1, kLp = 2, kBp = 3;
    static constexpr int kFilters = 4;
    static constexpr int kBlockFrames = 4;   // the rack's call

    Delay() { prepare(sharc::kFirmwareRateHz); }

    // The rate the unit runs at: F from the rack, or the host rate below
    // 44 kHz. Starts afresh if on. Above 92 kHz the longest times would not
    // fit the line and are cut to it, as in the engine.
    void prepare(double rate) {
        fs_ = std::max(float(rate), 8000.0f);
        invFs_ = 1.0f / fs_;
        slew_ = std::min(invFs_ / 0.080f, 1.0f);
        hpA_ = std::clamp(kTau * 280.0f * invFs_, 0.005f, 0.35f);
        lpA_ = std::clamp(kTau * 2200.0f * invFs_, 0.02f, 0.75f);
        retarget();
        if (on_) reset();
    }

    // ON; TEMPO, the 14-bit kDlyRateClkDiv 0..16383; FEEDBACK
    // and MIX 0..127; the feedback effect (kNone .. kSpace) and its
    // variation; the filter (kFilterNone, kHp, kLp, kBp); PING PONG; ANALOG;
    // under MST CLK the Master Clock's bpm, 0 for the free running TEMPO.
    void set(bool on, int tempo14, int feedback, int mix, int effect, bool variation, int filter, bool pingPong,
             bool analog, double clockBpm = 0.0, int taps = 0) {
        tempo14 = std::clamp(tempo14, 0, delay_law::kMaxRate);
        feedback = std::clamp(feedback, 0, 127);
        mix = std::clamp(mix, 0, 127);
        effect = std::clamp(effect, 0, kEffects - 1);
        filter = std::clamp(filter, 0, kFilters - 1);
        if (on == on_ && tempo14 == tempo_ && feedback == feedback_ && mix == mix_ && effect == effect_ &&
            variation == variation_ && filter == filter_ && pingPong == pingPong_ && analog == analog_ &&
            clockBpm == clockBpm_ && taps == taps_)
            return;   // set every block
        const bool switchedOn = on && !on_;
        // the time depends on TEMPO and the clock alone (prepare covers the rate)
        const bool retime = tempo14 != tempo_ || clockBpm != clockBpm_;
        on_ = on;
        effect_ = effect;
        variation_ = variation;
        filter_ = filter;
        pingPong_ = pingPong;
        analog_ = analog;
        feedback_ = feedback;
        mix_ = mix;
        tempo_ = tempo14;
        clockBpm_ = clockBpm;
        fb_ = std::min(float(feedback) / 127.0f, 0.95f);   // delay_feedback, then the engine's ceiling
        // the engine's unit value back to the UI value, then delay_send / delay_dry
        const float v = float(mix) / 127.0f * 127.0f;
        const float s = v / 64.0f, d = 2.0f - v / 64.0f;
        send_ = std::min(s * s, 1.0f);
        dry_ = std::min(d * d, 1.0f);
        if (retime || switchedOn) retarget();
        if (taps != taps_) smoothed_ = target_;   // a tap bends nothing, even in ANALOG (manual p. 50)
        taps_ = taps;
        if (switchedOn) reset();
    }

    // kBlockFrames stereo frames, [l0, r0, l1, r1, ...], in place.
    void processBlock(float* frames) {
        if (!on_) return;
        for (int f = 0; f < kBlockFrames; ++f) frame(frames + 2 * f);
    }

private:
    static constexpr float kTau = 6.28318530717958647692f;
    static constexpr float kPi = 3.14159265358979323846f;
    static constexpr int kLineLen = 131072;   // DELAY_LINE_LEN
    static constexpr int kFxLen = 4096;       // DFX_BUF_LEN
    static constexpr int kApLen = 512;
    static constexpr int kApLengths[4] = {151, 233, 173, 257};   // DFX_AP_LENGTHS, [L0, L1, R0, R1]

    // target_delay_samples, the firmware branches: free running, and synced.
    void retarget() {
        const float word = clockBpm_ > 0.0 ? delay_law::syncWord(tempo_, clockBpm_) : delay_law::word(tempo_);
        const float echo = (word + delay_law::kEchoLatency) * (fs_ / float(sharc::kFirmwareRateHz));
        target_ = std::clamp(echo, 1.0f, float(kLineLen - 8));
        if (written_ == 0) smoothed_ = target_;   // nothing in the line to bend yet
    }

    void reset() {
        written_ = 0;
        fxL_.fill(0.0f);
        fxR_.fill(0.0f);
        for (auto& a : ap_) a.fill(0.0f);
        apIdx_ = {};
        lp_ = {};
        hp_ = {};
        write_ = 0;
        fxIdx_ = 0;
        phase_ = 0.0f;
        smoothed_ = target_;
    }

    // read_ring_interpolated, split into the position and the read so the
    // line's two channels share one position.
    struct Tap {
        int i0, i1;
        float frac;
        float read(const float* buf) const { return buf[i0] + frac * (buf[i1] - buf[i0]); }
        // The same over a line whose samples from `written` on were never
        // written since the switch-on: they read as the zero a clear stores.
        float read(const float* buf, int written) const {
            const float a = i0 < written ? buf[i0] : 0.0f, b = i1 < written ? buf[i1] : 0.0f;
            return a + frac * (b - a);
        }
    };
    static Tap tapAt(int cap, int write, float delay) {
        const float d = std::clamp(delay, 1.0f, float(cap - 2));
        // rem_euclid: write - d already lies in (-cap, cap), so its fmod is
        // the identity; pos + cap may round to cap itself, hence the % below
        float pos = float(write) - d;
        if (pos < 0.0f) pos += float(cap);
        const int whole = int(pos);   // floor, pos >= 0
        const int i0 = whole % cap;
        return {i0, (i0 + 1) % cap, pos - float(whole)};
    }
    static float readRing(const float* buf, int cap, int write, float delay) {
        return tapAt(cap, write, delay).read(buf);
    }

    // wrap_pos
    static float wrap(float x, float m) {
        if (x >= 0.0f && x < m) return x;
        if (x >= m && x < 2.0f * m) return x - m;
        return std::fmod(x, m);
    }

    // process_delay
    void frame(float* io) {
        const float l = io[0], r = io[1];
        if (analog_)
            smoothed_ += (target_ - smoothed_) * slew_;
        else
            smoothed_ = target_;
        const float readDelay = std::clamp(smoothed_, 1.0f, float(kLineLen - 4));
        const Tap tap = tapAt(kLineLen, write_, readDelay);
        const float tapL = tap.read(lineL_.data(), written_);
        const float tapR = tap.read(lineR_.data(), written_);
        // the feedback effect, the filter and the saturation act on every repeat, heard and fed back
        float rep[2] = {tapL, tapR};
        effect(rep[0], rep[1]);
        if (filter_ != kFilterNone) {
            for (int ch = 0; ch < 2; ++ch) {
                float& sig = rep[ch];
                hp_[ch] += hpA_ * (sig - hp_[ch]);
                const float hpOut = sig - hp_[ch];
                if (filter_ == kHp) {
                    sig = hpOut;
                    continue;
                }
                const float lpIn = filter_ == kBp ? hpOut : sig;
                lp_[ch] += lpA_ * (lpIn - lp_[ch]);
                sig = lp_[ch];
            }
        }
        if (analog_) {
            rep[0] = crm::tanh(rep[0] * 1.15f);
            rep[1] = crm::tanh(rep[1] * 1.15f);
        }

        if (pingPong_) {
            const float monoIn = 0.5f * (l + r) * send_;
            lineL_[std::size_t(write_)] = std::clamp(monoIn + rep[1] * fb_, -4.0f, 4.0f);
            lineR_[std::size_t(write_)] = std::clamp(rep[0] * fb_, -4.0f, 4.0f);
        } else {
            lineL_[std::size_t(write_)] = std::clamp(l * send_ + rep[0] * fb_, -4.0f, 4.0f);
            lineR_[std::size_t(write_)] = std::clamp(r * send_ + rep[1] * fb_, -4.0f, 4.0f);
        }
        write_ = (write_ + 1) % kLineLen;
        if (written_ < kLineLen) ++written_;   // write_ starts at 0: the written run is [0, written_)

        io[0] = l * dry_ + rep[0];   // the tap at unity
        io[1] = r * dry_ + rep[1];
    }

    // process_delay_fx, on one repeat in place.
    void effect(float& l, float& r) {
        if (effect_ == kNone) return;
        const int w = fxIdx_;
        fxL_[std::size_t(w)] = l;
        fxR_[std::size_t(w)] = r;
        const float mono = 0.5f * (l + r);
        const bool var = variation_;
        if (effect_ == kChorus || effect_ == kVibe || effect_ == kEnsemble) {
            float rate, base, depth;
            if (effect_ == kChorus && !var) rate = 0.8f, base = 12.0f, depth = 3.5f;
            else if (effect_ == kChorus) rate = 1.1f, base = 14.0f, depth = 7.0f;
            else if (effect_ == kVibe) rate = 3.2f, base = 4.0f, depth = 2.5f;
            else rate = 0.55f, base = 9.0f, depth = 3.0f;
            phase_ = wrap(phase_ + kTau * rate * invFs_, kTau);
            const float ph = phase_;
            const auto tap = [&](const std::array<float, kFxLen>& buf, float p) {
                const float d = (base + depth * crm::sin(p)) * 0.001f * fs_;
                return readRing(buf.data(), kFxLen, w, d);
            };
            if (effect_ == kChorus) {
                // opposite LFO polarity per channel; the variation is deeper and
                // blends the cross channel
                const float wl = tap(fxL_, ph);
                const float wr = tap(fxR_, ph + kPi);
                const float cl = var ? 0.5f * (wl + 0.3f * wr) : 0.5f * wl;
                const float cr = var ? 0.5f * (wr + 0.3f * wl) : 0.5f * wr;
                l = 0.5f * l + cl * 1.2f;
                r = 0.5f * r + cr * 1.2f;
            } else if (effect_ == kVibe) {
                // 100 % wet; the variation is mono
                if (var) {
                    const float m = tap(fxL_, ph);
                    const float m2 = tap(fxR_, ph);
                    l = r = 0.5f * (m + m2);
                } else {
                    l = tap(fxL_, ph);
                    r = tap(fxR_, ph + kPi / 2.0f);
                }
            } else {
                // three modulated taps 120 degrees apart, read from the mono sum
                fxL_[std::size_t(w)] = mono;
                const float t0 = tap(fxL_, ph);
                const float t1 = tap(fxL_, ph + kTau / 3.0f);
                const float t2 = tap(fxL_, ph + 2.0f * kTau / 3.0f);
                if (var) {
                    const float v = (t0 + t1 + t2) / 3.0f;
                    l = r = 0.4f * mono + 0.6f * v;
                } else {
                    l = 0.4f * mono + 0.6f * (0.6f * t0 + 0.4f * t1);
                    r = 0.4f * mono + 0.6f * (0.6f * t2 + 0.4f * t1);
                }
            }
        } else if (effect_ == kFlam) {
            // the right channel 20 ms late (variation 40 ms)
            r = readRing(fxR_.data(), kFxLen, w, (var ? 0.040f : 0.020f) * fs_);
        } else {
            // SPACE: two Schroeder all-passes per channel; 50 % wet (variation 100 %)
            constexpr float g = 0.55f;
            float y[2] = {l, r};
            for (int ch = 0; ch < 2; ++ch) {
                for (int stage = 0; stage < 2; ++stage) {
                    const int k = ch * 2 + stage;
                    const int i = apIdx_[std::size_t(k)] % kApLengths[k];
                    const float delayed = ap_[std::size_t(k)][std::size_t(i)];
                    const float out = -g * y[ch] + delayed;
                    ap_[std::size_t(k)][std::size_t(i)] = y[ch] + g * out;
                    apIdx_[std::size_t(k)] = (i + 1) % kApLengths[k];
                    y[ch] = out;
                }
            }
            const float wet = var ? 1.0f : 0.5f;
            l = l * (1.0f - wet) + y[0] * wet;
            r = r * (1.0f - wet) + y[1] * wet;
        }
        fxIdx_ = (w + 1) % kFxLen;
    }

    // settings
    bool on_ = false;
    int tempo_ = 0, feedback_ = 0, mix_ = 0, effect_ = kNone, filter_ = kFilterNone;
    double clockBpm_ = 0.0;
    int taps_ = 0;
    bool variation_ = false, pingPong_ = false, analog_ = false;
    float fb_ = 0.0f, send_ = 0.0f, dry_ = 1.0f;
    // rate terms, set by prepare
    float fs_ = 0.0f, invFs_ = 0.0f, slew_ = 0.0f, hpA_ = 0.0f, lpA_ = 0.0f, target_ = 1.0f;
    // state
    std::vector<float> lineL_ = std::vector<float>(kLineLen), lineR_ = std::vector<float>(kLineLen);
    int written_ = 0;   // samples written since the switch-on, up to kLineLen
    std::array<float, kFxLen> fxL_{}, fxR_{};
    std::array<std::array<float, kApLen>, 4> ap_{};
    std::array<int, 4> apIdx_{};
    std::array<float, 2> lp_{}, hp_{};
    int write_ = 0, fxIdx_ = 0;
    float phase_ = 0.0f, smoothed_ = 1.0f;
};

} // namespace nordvst::fx
