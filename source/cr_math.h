#pragma once
// The float functions of <cmath> for the ports. Off Apple they are the platform's own, whose words
// the goldens hold (the UCRT's). Apple's sinf / exp2f / tanf leave the correctly rounded float on a
// few inputs in a hundred, where the UCRT's mostly do not: there each is computed in double and
// rounded once to float, which is the nearest to the goldens a Mac gets (tanhf stays a few words off
// them: fx_delay_test's ANALOG).

#include <cmath>

namespace nordvst::crm {

#if defined(__APPLE__)
inline float exp2(float x) { return float(std::exp2(double(x))); }
inline float exp(float x) { return float(std::exp(double(x))); }
inline float log(float x) { return float(std::log(double(x))); }
inline float sin(float x) { return float(std::sin(double(x))); }
inline float cos(float x) { return float(std::cos(double(x))); }
inline float tan(float x) { return float(std::tan(double(x))); }
inline float tanh(float x) { return float(std::tanh(double(x))); }
#else
inline float exp2(float x) { return std::exp2(x); }
inline float exp(float x) { return std::exp(x); }
inline float log(float x) { return std::log(x); }
inline float sin(float x) { return std::sin(x); }
inline float cos(float x) { return std::cos(x); }
inline float tan(float x) { return std::tan(x); }
inline float tanh(float x) { return std::tanh(x); }
#endif

}  // namespace nordvst::crm
