#include "engines.hpp"

#include <algorithm>
#include <cmath>

namespace cw {
namespace {

constexpr double kTau = 6.283185307179586;

// General MIDI families, eight programs each.
enum Family { kPiano, kMallet, kOrganF, kGuitar, kBassF, kStringsF, kEnsemble, kBrassF,
              kReedF, kPipe, kLead, kPad, kEffect, kEthnic, kPercussive, kSoundEffect };

bool sustains(int family) {
    return family == kOrganF || (family >= kStringsF && family <= kEffect);
}

float noise(unsigned& n) {  // -1..1
    n ^= n << 13;
    n ^= n >> 17;
    n ^= n << 5;
    return float(n & 0xFFFF) / 32767.5f - 1.0f;
}

// Smooths the jump of a naive saw or pulse, which would otherwise alias.
float blep(double t, double dt) {
    if (t < dt) { t /= dt; return float(t + t - t * t - 1); }
    if (t > 1 - dt) { t = (t - 1) / dt; return float(t * t + t + t + 1); }
    return 0;
}

float saw(double phase, double step) { return float(2 * phase - 1) - blep(phase, step); }

void advance(double& phase, double step) {
    phase += step;
    phase -= std::floor(phase);
}

// Drawbar pitches relative to the note: 16', 5 1/3', 8', 4', 2 2/3', 2', 1 3/5', 1 1/3', 1'.
constexpr double kDrawbar[9] = {0.5, 1.5, 1, 2, 3, 4, 5, 6, 8};

}  // namespace

const char* engineName(Engine engine) {
    static const char* const kNames[kEngineCount] = {"SCC", "FM", "ANALOG", "PHASE", "PLUCK", "ORGAN"};
    return kNames[int(engine)];
}

Instrument engineInstrument(Engine engine, int program) {
    const int family = (program & 127) / 8;
    Instrument i;
    if (sustains(family)) {
        const bool slow = family == kPad || family == kEnsemble || family == kStringsF;
        i.attack = slow ? 0.08f : family == kOrganF || family == kLead ? 0.005f : 0.03f;
        i.decay = 0.4f;
        i.sustain = family == kOrganF ? 1.0f : 0.75f;
        i.release = family == kPad ? 0.5f : slow ? 0.25f : 0.1f;
        i.vibrato = family == kStringsF || family == kReedF || family == kPipe ? 0.08f : 0.0f;
    } else {
        i.attack = 0.002f;
        i.decay = family == kPercussive || family == kMallet ? 1.2f : family == kPiano ? 3.0f : 2.0f;
        i.sustain = family == kBassF ? 0.3f : 0.0f;
        i.release = 0.15f;
    }
    if (engine == Engine::Pluck && !sustains(family)) {  // the string decays by itself
        i.decay = 6.0f;
        i.release = 0.2f;
    }
    if (engine == Engine::Organ) {  // keys are gates, with a little fall on struck sounds
        i.attack = std::min(i.attack, 0.03f);
        i.release = std::min(i.release, 0.2f);
    }
    return i;
}

void prepare(EngineBlock& k, EngineState& s) {
    const int family = k.program / 8, variant = k.program % 8;
    const bool held = sustains(family);
    const double hz = k.step * k.rate;
    const EngineParams& user = *k.params;
    switch (k.engine) {
        case Engine::Analog: {
            // The filter opens with velocity, then settles towards the family's tone.
            const double open = family == kBassF ? 6 : family == kPad ? 5 : family == kBrassF ? 9 : 12;
            const double settle = held ? 0.6 : 0.2;
            const double speed = family == kBrassF ? 0.25 : held ? 0.8 : 0.4;
            const double sweep = settle + (1 - settle) * std::exp(-k.age / speed);
            const double cutoff = std::min((hz * open * sweep * (0.5 + k.velocity) + 200) * user.cutoff, k.rate * 0.4);
            k.a = float(std::tan(kTau / 2 * cutoff / k.rate));                // filter coefficient
            k.b = (family == kLead || family == kEffect ? 0.6f : 1.3f) * (1 - 0.9f * user.resonance);  // damping
            k.c = family == kReedF || family == kOrganF || (family == kLead && variant % 2 == 0) ? 1.0f : 0.0f;  // square
            break;
        }
        case Engine::Phase: {
            // How far the bend point sits from the middle; 0 is a pure sine.
            const double peak = family == kMallet ? 0.6 : family == kPad ? 0.7 : 0.9;
            const double settle = held ? 0.65 : 0.1;
            const double amount = peak * (settle + (1 - settle) * std::exp(-k.age / (held ? 0.6 : 0.35)));
            const double bright = amount * (0.5 + 0.5 * k.velocity) * std::clamp(2000.0 / (hz + 1), 0.2, 1.0);
            k.a = float(0.5 - 0.47 * std::min(bright * user.depth, 1.0));       // bend point
            k.b = family == kBrassF || family == kReedF || family == kEnsemble  // resonant sweep
                      ? float(1 + 7 * bright * user.depth) : 0.0f;
            break;
        }
        case Engine::Pluck: {
            const double preset = family == kBassF || family == kPad ? 0.35 : family == kGuitar ? 0.6 : 0.75;
            const double brightness = std::clamp(preset + user.brightness - 0.5, 0.05, 1.0);
            const double t60 = (held ? 8.0 : family == kPercussive ? 0.6 : family == kBassF ? 3.0 : 4.0) * user.ring;
            k.a = float(0.5 * (1 - brightness * (0.6 + 0.4 * k.velocity)));    // loop smoothing
            double delay = 1.0 / std::max(k.step, 1e-6) - k.a;
            while (delay > k.stringSize - 2) delay /= 2;                       // very low notes rise an octave
            k.delay = std::max(2.0, delay);
            k.b = float(std::pow(10.0, -3.0 / std::max(1.0, t60 * hz)));       // loss per period
            k.c = held ? 0.06f : 0.0f;                                         // bowing or blowing
            if (!s.plucked) {
                s.plucked = true;
                std::fill(k.string, k.string + k.stringSize, 0.0f);
                const int length = int(std::ceil(k.delay)) + 1;
                float smooth = 0, mean = 0;
                for (int i = 0; i < length; ++i) {
                    smooth += (noise(s.noise) - smooth) * float(brightness);
                    k.string[i] = smooth;
                    mean += smooth / length;
                }
                for (int i = 0; i < length; ++i) k.string[i] -= mean;
                s.write = length;
            }
            break;
        }
        case Engine::Organ: {
            static constexpr float kRegistration[16][9] = {
                {0, 0, 8, 4, 2, 1, 0, 0, 0}, {0, 0, 8, 0, 0, 6, 0, 0, 3}, {8, 8, 8, 6, 0, 0, 0, 0, 0},
                {0, 0, 8, 5, 3, 2, 1, 0, 0}, {4, 0, 8, 3, 0, 0, 0, 0, 0}, {0, 0, 8, 6, 5, 4, 3, 2, 1},
                {3, 0, 8, 6, 4, 3, 2, 1, 0}, {0, 0, 7, 8, 8, 6, 4, 2, 1}, {0, 0, 8, 2, 6, 1, 3, 0, 1},
                {0, 0, 8, 2, 1, 0, 0, 0, 0}, {0, 0, 8, 4, 5, 3, 3, 2, 2}, {4, 2, 8, 4, 2, 2, 0, 0, 1},
                {2, 0, 6, 0, 8, 0, 4, 0, 6}, {0, 4, 8, 2, 4, 0, 2, 0, 0}, {0, 0, 8, 0, 0, 0, 6, 0, 4},
                {0, 6, 2, 0, 5, 0, 7, 0, 8}};
            float total = 0;
            for (int i = 0; i < 9; ++i) {
                float level = k.step * kDrawbar[i] >= 0.45 ? 0.0f
                              : user.customDrawbars ? float(user.drawbars[i]) : kRegistration[family][i];
                if (!held && i > 2) level *= float(std::exp(-k.age * 4));       // bright strike
                k.partial[i] = level;
                total += level;
            }
            for (float& p : k.partial) p /= std::max(total * 0.6f, 8.0f);
            break;
        }
        default: break;
    }
}

float engineSample(const EngineBlock& k, EngineState& s) {
    switch (k.engine) {
        case Engine::Analog: {
            const double second = k.step * 1.006;
            float x = saw(s.phase, k.step), y = saw(s.phase2, second);
            if (k.c > 0) {  // two saws half a cycle apart make a square
                x = 0.7f * (x - saw(std::fmod(s.phase + 0.5, 1.0), k.step));
                y = 0.7f * (y - saw(std::fmod(s.phase2 + 0.5, 1.0), second));
            }
            advance(s.phase, k.step);
            advance(s.phase2, second);
            const float high = ((x + y) * 0.5f - (k.b + k.a) * s.band - s.low) / (1 + k.b * k.a + k.a * k.a);
            const float band = k.a * high + s.band;
            const float low = k.a * band + s.low;
            s.band = k.a * high + band;
            s.low = k.a * band + low;
            return low;
        }
        case Engine::Phase: {
            const double p = s.phase;
            advance(s.phase, k.step);
            if (k.b > 0)  // a windowed cosine whose pitch gives the formant
                return float((1 - p) * (1 - std::cos(kTau * p * k.b)) - 0.5 * (1 - p));
            const double bent = p < k.a ? 0.5 * p / k.a : 0.5 + 0.5 * (p - k.a) / (1 - k.a);
            return float(-0.75 * std::cos(kTau * bent));
        }
        case Engine::Pluck: {
            const int size = k.stringSize;
            double at = s.write - k.delay;
            if (at < 0) at += size;
            const int i = int(at);
            const float t = float(at - i);
            const float out = k.string[i % size] * (1 - t) + k.string[(i + 1) % size] * t;
            const float filtered = out * (1 - k.a) + s.low * k.a;
            s.low = out;
            float next = filtered * k.b;
            if (k.c > 0) next += noise(s.noise) * k.c * (1 - k.b + 0.02f);
            k.string[s.write] = std::clamp(next, -1.0f, 1.0f);
            s.write = (s.write + 1) % size;
            return out;
        }
        case Engine::Organ: {
            float out = 0;
            for (int i = 0; i < 9; ++i)
                if (k.partial[i] > 0)  // phase runs at the 16' pitch, so every bar stays continuous
                    out += k.partial[i] * float(std::sin(kTau * s.phase * kDrawbar[i] * 2));  // whole turns per cycle
            s.phase += k.step * 0.5;
            s.phase -= std::floor(s.phase);
            return out;
        }
        default: return 0;
    }
}

}  // namespace cw
