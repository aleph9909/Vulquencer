#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fm2::eg {

using Stages = std::array<uint8_t, 4>;
struct Envelope {
    Stages rates{}, levels{};
};
using Operators = std::array<Envelope, 6>;

enum AmpControl { Attack, Hold, Transient, Knee, Body, Sustain, Release, ampCount };
enum Macro { Onset, Length, Punch, Snap, CarrierBody, Texture, Tail, macroCount };
enum PitchControl { Peak, Bend, Held, Home, RiseTime, BendTime, SettleTime, ReturnTime, pitchCount };
enum Preset { Choose, Impulse, Decay, DualDecay, Adsr, Swell, Reverse };

constexpr int timeMaximum = 460;  // Position zero is the unavailable display.
constexpr int neutralMacro = 100;

constexpr int milliseconds(int position)
{
    if (position <= 100) return std::max(0, position - 1);
    const int decade = (position - 101) / 90;
    constexpr int multipliers[] = {10, 100, 1000, 10000};
    return (10 + (position - 101) % 90) * multipliers[decade];
}

inline int timePosition(double ms)
{
    int lo = 1, hi = timeMaximum;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (ms > (milliseconds(mid) + milliseconds(mid + 1)) * 0.5) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

constexpr int levelPercent(int level) { return (100 * level + 49) / 99; }
constexpr int nativeLevel(int percent) { return (99 * percent + 50) / 100; }

// Reference DX7 timing model: Dexed/MSFA env.cc, nominal output level 99,
// unscaled note rate and zero velocity offset. Falling segments traverse
// logarithmic level at constant speed. Rising segments first jump to the
// hardware threshold, then slow at each successive doubling.
inline double logLevel(int level)
{
    constexpr int lowLevels[] = {0, 5, 9, 13, 17, 20, 23, 25, 27, 29,
                                 31, 33, 35, 37, 39, 41, 42, 43, 45, 46};
    const int scaled = level < 20 ? lowLevels[level] : level + 28;
    return std::max(16, (scaled / 2) * 64 - 192) / 256.0;
}

inline double ampDistance(int start, int end)
{
    double from = logLevel(start);
    const double to = logLevel(end);
    if (from >= to) return from - to;
    from = std::max(from, 1716 / 256.0);
    double distance = 0;
    while (from < to) {
        const double next = std::min(to, std::floor(from) + 1);
        distance += (next - from) / (16 - std::floor(from));
        from = next;
    }
    return distance;
}

inline double ampTime(double distance, int rate, bool hold)
{
    if (hold) {
        // Fit to the equal-level dwell measured on Yamaha TF1s in MSFA.
        return rate <= 76 ? 40000 * std::exp2(-rate / 6.35) : (99 - rate) * (10.0 / 23);
    }
    const int q = rate * 41 / 64;
    return distance * (16777216.0 * 1000 / 44100) / ((4 + (q % 4)) * (4 << (q / 4)));
}

// Calibration data from Dexed/MSFA pitchenv.cc, Copyright 2012 Google Inc.
// Licensed under Apache-2.0 (see vendor/msfa-LICENSE).
inline constexpr uint8_t pitchRates[] = {
    1, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12,
    12, 13, 13, 14, 14, 15, 16, 16, 17, 18, 18, 19, 20, 21, 22, 23, 24,
    25, 26, 27, 28, 30, 31, 33, 34, 36, 37, 38, 39, 41, 42, 44, 46, 47,
    49, 51, 53, 54, 56, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76, 79, 82,
    85, 88, 91, 94, 98, 102, 106, 110, 115, 120, 125, 130, 135, 141, 147,
    153, 159, 165, 171, 178, 185, 193, 202, 211, 232, 243, 254, 255
};
inline constexpr int8_t pitchLevels[] = {
    -128, -116, -104, -95, -85, -76, -68, -61, -56, -52, -49, -46, -43,
    -41, -39, -37, -35, -33, -32, -31, -30, -29, -28, -27, -26, -25, -24,
    -23, -22, -21, -20, -19, -18, -17, -16, -15, -14, -13, -12, -11, -10,
    -9, -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
    10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
    28, 29, 30, 31, 32, 33, 34, 35, 38, 40, 43, 46, 49, 53, 58, 65, 73,
    82, 92, 103, 115, 127
};
static_assert(std::size(pitchRates) == 100 && std::size(pitchLevels) == 100);

inline double pitchTime(int from, int to, int rate)
{
    return std::abs(pitchLevels[to] - pitchLevels[from]) * (21300.0 / 32) / pitchRates[rate];
}

template <typename Time>
uint8_t closestRate(double ms, int current, Time time)
{
    int best = current;
    double error = std::abs(time(best) - ms);
    for (int rate = 0; rate <= 99; ++rate) {
        const double candidate = std::abs(time(rate) - ms);
        if (candidate < error) {
            best = rate;
            error = candidate;
        }
    }
    return uint8_t(best);
}

template <typename Time>
uint8_t editRate(int position, int current, Time time)
{
    const int displayed = timePosition(time(current));
    if (position == displayed) return uint8_t(current);
    const auto best = closestRate(milliseconds(position), current, time);
    if (std::abs(position - displayed) != 1 || timePosition(time(best)) != displayed) return best;

    // The MPC wheel moves by one displayed step. Cross a hardware rate
    // plateau so the next wheel tick starts from a different visible value.
    const int direction = position < displayed ? 1 : -1;
    for (int next = current + direction; next >= 0 && next <= 99; next += direction)
        if (timePosition(time(next)) != displayed) return uint8_t(next);
    return best;
}

constexpr uint8_t startLevel(const Envelope& env, int stage)
{
    if (stage != 3) return env.levels[(stage + 3) % 4];
    // Estimate release from sustain, or from an earlier moving stage on a
    // one-shot shape whose sustain already equals its release target.
    for (int i = 2; i >= 0; --i)
        if (env.levels[i] != env.levels[3]) return env.levels[i];
    return env.levels[3];
}

inline double ampStageTime(const Envelope& env, int stage)
{
    const auto from = startLevel(env, stage), to = env.levels[stage];
    return ampTime(ampDistance(from, to), env.rates[stage], from == to);
}

inline int ampStage(const Envelope& env, AmpControl control)
{
    const bool plateau = env.levels[0] == env.levels[1];
    if (control == Hold) return plateau ? 1 : -1;
    if (control == Transient) return plateau ? -1 : 1;
    const int stage = control == Attack ? 0 : control == Body ? 2 : 3;
    return startLevel(env, stage) == env.levels[stage] ? -1 : stage;
}

inline int ampValue(const Envelope& env, AmpControl control)
{
    if (control == Knee || control == Sustain) return levelPercent(env.levels[control == Knee ? 1 : 2]);
    const int stage = ampStage(env, control);
    return stage < 0 ? 0 : timePosition(ampStageTime(env, stage));
}

inline void editAmp(Envelope& env, AmpControl control, int value)
{
    if (value == ampValue(env, control)) return;
    if (control == Knee || control == Sustain) {
        env.levels[control == Knee ? 1 : 2] = nativeLevel(value);
        return;
    }
    const int stage = ampStage(env, control);
    if (stage < 0) return;
    const double distance = ampDistance(startLevel(env, stage), env.levels[stage]);
    env.rates[stage] = editRate(value, env.rates[stage], [&](int rate) {
        return ampTime(distance, rate, control == Hold);
    });
}

inline int pitchValue(const Envelope& env, int control)
{
    if (control < RiseTime) return env.levels[control];
    const int stage = control - RiseTime;
    const auto from = startLevel(env, stage), to = env.levels[stage];
    return from == to ? 0 : timePosition(pitchTime(from, to, env.rates[stage]));
}

inline void editPitch(Envelope& env, int control, int value)
{
    if (control < RiseTime) {
        env.levels[control] = uint8_t(value);
        return;
    }
    const int stage = control - RiseTime;
    const auto from = startLevel(env, stage), to = env.levels[stage];
    if (from != to)
        env.rates[stage] = editRate(value, env.rates[stage], [&](int rate) { return pitchTime(from, to, rate); });
}

inline Envelope kickDrop()
{
    // Home doubles as the key-down start. Start at the peak immediately
    // and let key-up return slowly while the operator envelopes fade.
    Envelope env{{99, 99, 99, 99}, {66, 50, 50, 66}};
    env.rates[1] = closestRate(45, 99, [&](int rate) { return pitchTime(66, 50, rate); });
    env.rates[3] = closestRate(600, 99, [&](int rate) { return pitchTime(50, 66, rate); });
    return env;
}

inline Envelope preset(Preset which)
{
    struct Shape { Stages levels; std::array<int, 4> time; };
    constexpr Shape shapes[] = {
        {{99, 65, 0, 0}, {0, 7, 18, 12}},      // Impulse
        {{99, 99, 0, 0}, {0, 0, 260, 60}},     // Decay
        {{99, 83, 0, 0}, {0, 25, 320, 75}},    // Dual Decay
        {{99, 99, 84, 0}, {9, 0, 190, 180}},   // ADSR
        {{99, 99, 87, 0}, {450, 0, 280, 270}}, // Swell
        {{65, 83, 99, 0}, {40, 160, 380, 18}}, // Reverse-like rise
    };
    const auto& shape = shapes[which - Impulse];
    Envelope env{{99, 99, 99, 99}, shape.levels};
    for (int stage = 0; stage < 4; ++stage) {
        const auto from = startLevel(env, stage), to = env.levels[stage];
        const double distance = ampDistance(from, to);
        env.rates[stage] = closestRate(shape.time[stage], 99, [&](int rate) {
            return ampTime(distance, rate, from == to);
        });
    }
    return env;
}

// Output-bus bits in Yamaha's 32 routing diagrams, ordered OP1 through OP6.
// Cross-checked against the MSFA routing flags (stored in reverse order).
inline constexpr uint8_t carrierMasks[] = {
    0x05, 0x05, 0x09, 0x09, 0x15, 0x15, 0x05, 0x05,
    0x05, 0x09, 0x09, 0x05, 0x05, 0x05, 0x05, 0x01,
    0x01, 0x01, 0x19, 0x0b, 0x1b, 0x1d, 0x1b, 0x1f,
    0x1f, 0x0b, 0x0b, 0x25, 0x17, 0x27, 0x1f, 0x3f
};
using MacroValues = std::array<int, macroCount>;

inline Envelope applyMacros(const Envelope& base, const MacroValues& values, bool carrier)
{
    const auto amount = [&](Macro m) { return (values[m] - neutralMacro) / 50.0; };
    Envelope env = base;
    const auto peak = base.levels[0], knee = base.levels[1], sustain = base.levels[2];
    if (peak > knee && knee >= sustain && amount(Punch) != 0) {
        const int drop = int(std::lround((peak - knee) * std::exp2(amount(Punch))));
        const int minimum = sustain + (knee > sustain ? 1 : 0);
        env.levels[1] = uint8_t(std::clamp(peak - drop, minimum, int(peak) - 1));
    }

    std::array<double, 4> scale{};
    scale.fill(amount(Length));
    scale[0] -= amount(Onset);
    scale[3] += amount(Tail);
    if (!carrier && peak > knee) scale[1] -= amount(Snap);
    const int decay = knee > sustain ? 2 : peak > knee ? 1 : -1;
    if (decay >= 0) scale[decay] += amount(carrier ? CarrierBody : Texture);

    for (int stage = 0; stage < 4; ++stage) {
        const auto from = startLevel(env, stage), to = env.levels[stage];
        if (stage == 3 && from == to) continue;
        if (!scale[stage] && base.levels[stage] == to && startLevel(base, stage) == from) continue;
        const double distance = ampDistance(from, to);
        const double requested = ampStageTime(base, stage) * std::exp2(scale[stage]);
        env.rates[stage] = closestRate(requested, base.rates[stage], [&](int rate) {
            return ampTime(distance, rate, from == to);
        });
    }
    return env;
}

} // namespace fm2::eg
