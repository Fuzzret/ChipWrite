#include "consoles.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace cw {
namespace {

constexpr double kTau = 6.283185307179586;

// What a recording is made from.
struct Tone {
    double partial[10];  // loudness of harmonics 1 to 10; higher ones follow the last
    double tail;         // loudness of the 11th on, relative to a falling 1/n
    double bright;       // how much stronger the overtones are at the start
    double settle;       // seconds until they have calmed down
    double strike;       // noise of the hammer, pick or breath at the start
    double breath;       // noise that stays
    double formant, body;  // a resonance in Hz, and how strong it is
    double spread;       // cents between the players of an ensemble, 0 for one
};

constexpr Tone kTones[kSampleCount] = {
    // piano, mallet, organ, guitar
    {{1, .50, .33, .18, .14, .10, .06, .05, .03, .03}, .20, 1.10, .16, .20, 0, 0, 0, 1.5},
    {{1, .02, .02, .30, .01, 0, 0, 0, .02, .08}, 0, 1.40, .05, .30, 0, 0, 0, 0},
    {{1, .80, .55, .50, .04, .28, .02, .25, 0, .06}, 0, .10, .03, .06, 0, 0, 0, 2},
    {{1, .62, .30, .36, .22, .08, .12, .06, .05, .03}, .25, 1.60, .09, .28, 0, 2400, .5, 0},
    // bass, strings, brass, reed
    {{1, .60, .32, .18, .10, .06, .04, .03, .02, .01}, .10, 2.20, .07, .16, 0, 0, 0, 0},
    {{1, .58, .42, .32, .24, .19, .15, .12, .10, .08}, .75, .25, .20, .05, .010, 2800, .8, 9},
    {{1, .92, .82, .66, .52, .38, .28, .20, .14, .10}, .60, .70, .10, .05, 0, 1500, .9, 0},
    {{1, .16, .72, .20, .48, .14, .28, .09, .14, .05}, .45, .35, .06, .09, .012, 1300, .8, 0},
    // flute, lead, pad, bell
    {{1, .22, .09, .03, .01, 0, 0, 0, 0, 0}, 0, .50, .05, .18, .030, 0, 0, 0},
    {{1, .50, .34, .25, .20, .17, .14, .12, .11, .10}, 1.0, .30, .12, 0, 0, 0, 0, 6},
    {{1, .36, .30, .14, .14, .06, .07, .03, .02, .01}, 0, .40, .30, 0, 0, 0, 0, 11},
    {{1, .04, .44, .03, .02, .32, .01, .01, .22, .01}, 0, 1.00, .12, .16, 0, 0, 0, 3},
    // choir, driven guitar
    {{1, .46, .30, .16, .10, .07, .05, .04, .03, .03}, .25, 0, .1, 0, .020, 900, 1.6, 10},
    {{1, .75, .85, .50, .60, .36, .42, .26, .30, .20}, 1.5, .30, .10, .10, 0, 1900, .8, 5},
};

constexpr int kZones = 4;
constexpr int kPeriods[kZones] = {512, 128, 32, 8};  // samples per cycle: 62.5, 250, 1000 and 4000 Hz

Sample record(const Tone& tone, int period, uint32_t seed) {
    auto random = [&seed] {  // -1..1
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return (seed & 0xFFFF) / 32767.5 - 1;
    };
    Sample out;
    out.root = kSampleRate / period;
    std::vector<double> sum(2 * kSampleLength, 0.0);
    const int harmonics = std::min(64, int(9500 / out.root));
    const int players = tone.spread > 0 ? 3 : 1;
    for (int h = 1; h <= harmonics; ++h) {
        double level = h <= 10 ? tone.partial[h - 1] : tone.tail / h;
        if (tone.formant > 0) {
            const double away = std::log2(h * out.root / tone.formant);
            level *= 1 + tone.body * std::exp(-away * away * 2);
        }
        if (level <= 0) continue;
        for (int player = 0; player < players; ++player) {
            // Whole cycles in the loop, so that it joins without a click.
            const double off = std::exp2((player - players / 2) * tone.spread / 1200);
            const double turns = std::round(double(h) * kSampleLength / period * off);
            const double angle = kTau * turns / kSampleLength;
            const double share = level / (players > 1 ? (player == players / 2 ? 1.4 : 2.2) : 1);
            const double phase = h * h * 0.7 + player * (random() + 1) * 2;
            // The sine by recurrence, and the extra brightness of the start on top.
            const double turn = 2 * std::cos(angle);
            double now = std::sin(phase), before = std::sin(phase - angle);
            double extra = share * tone.bright * std::min(h - 1, 12) / 3;
            const double fall = std::exp(-(1 + 0.12 * h) / (tone.settle * kSampleRate));
            for (int i = 0; i < 2 * kSampleLength; ++i) {
                double gain = share;
                if (i < kSampleLength && extra > 0) {
                    const double left = 1 - double(i) / kSampleLength;
                    gain += extra * left * left;
                    extra *= fall;
                }
                sum[size_t(i)] += now * gain;
                const double next = turn * now - before;
                before = now;
                now = next;
            }
        }
    }
    double energy = 0;
    for (int i = kSampleLength; i < 2 * kSampleLength; ++i) energy += sum[size_t(i)] * sum[size_t(i)];
    const double scale = 0.36 / std::sqrt(energy / kSampleLength);
    // Noise that also repeats with the loop.
    std::vector<double> noise(kSampleLength);
    double low = 0, lower = 0;
    for (int round = 0; round < 2; ++round) {
        uint32_t again = seed;
        for (double& v : noise) {
            again ^= again << 13;
            again ^= again >> 17;
            again ^= again << 5;
            low += ((again & 0xFFFF) / 32767.5 - 1 - low) * 0.55;
            lower += (low - lower) * 0.12;
            v = low - lower;
        }
    }
    out.data.resize(2 * kSampleLength);
    for (int i = 0; i < 2 * kSampleLength; ++i) {
        const double struck = i < 4000 ? tone.strike * std::exp(-i / (0.007 * kSampleRate)) : 0;
        out.data[size_t(i)] = float(sum[size_t(i)] * scale + noise[size_t(i % kSampleLength)] * (struck + tone.breath));
    }
    return out;
}

using Recordings = std::array<std::array<Sample, kZones>, kSampleCount>;

Recordings recordAll() {
    Recordings out;
    for (int id = 0; id < kSampleCount; ++id)
        for (int zone = 0; zone < kZones; ++zone)
            out[size_t(id)][size_t(zone)] = record(kTones[id], kPeriods[zone], 0x9E3779B9u + uint32_t(id * 8 + zone));
    return out;
}

enum PatchId {
    kFmPiano, kFmElectric, kFmClav, kFmMallet, kFmTubular, kFmOrgan, kFmReedOrgan, kFmGuitar, kFmMuted, kFmDrive,
    kFmBass, kFmSlap, kFmSynthBass, kFmStrings, kFmPluck, kFmEnsemble, kFmChoir, kFmBrass, kFmSynthBrass, kFmReed,
    kFmPipe, kFmSquare, kFmSaw, kFmPad, kFmGlass, kFmEthnic, kFmWood, kFmEffect
};

constexpr Patch kPatches[] = {
    // alg fb    {multiple, level, sustain, decay, detune} x 4
    {4, .08f, {{1, .26f, .12f, .8f}, {1, 1, 1, 1, -2}, {3, .12f, .02f, .25f}, {1, .75f, 1, 1, 3}}},          // piano
    {4, .02f, {{1, .20f, .25f, 1.2f}, {1, 1, 1, 1, -3}, {14, .10f, .01f, .18f}, {1, .6f, 1, 1, 3}}},          // electric
    {3, .16f, {{3, .26f, .15f, .3f}, {1, .22f, .3f, .4f, 2}, {5, .10f, .1f, .2f}, {1, 1, 1, 1}}},             // clavinet
    {4, .00f, {{4, .16f, .02f, .12f}, {1, 1, 1, 1}, {10, .10f, 0, .06f}, {4, .28f, .1f, .25f}}},              // mallet
    {4, .00f, {{3.5f, .20f, .35f, 1.4f}, {1, 1, 1, 1, -2}, {1.41f, .16f, .2f, .9f}, {2, .5f, 1, 1, 4}}},      // tubular
    {7, .06f, {{.5f, .55f, 1, 1}, {1, .85f, 1, 1, 2}, {2, .5f, 1, 1, -3}, {4, .28f, 1, 1, 2}}},               // organ
    {5, .10f, {{1, .13f, 1, 1}, {1, .8f, 1, 1, -4}, {2, .5f, 1, 1, 4}, {3, .35f, 1, 1}}},                     // reed organ
    {3, .14f, {{3, .20f, .12f, .25f}, {1, .20f, .25f, .5f, 2}, {1, .16f, .3f, .5f, -2}, {1, 1, 1, 1}}},       // guitar
    {3, .10f, {{3, .24f, .02f, .07f}, {1, .24f, .05f, .10f}, {2, .10f, .05f, .1f}, {1, 1, 1, 1}}},            // muted guitar
    {1, .30f, {{1, .24f, .9f, 1}, {2, .14f, .8f, 1, 4}, {1, .30f, .85f, 1, -4}, {1, 1, 1, 1}}},               // driven guitar
    {2, .10f, {{1, .16f, .3f, .25f}, {2, .10f, .1f, .12f}, {.5f, .20f, .4f, .4f}, {1, 1, 1, 1}}},             // bass
    {2, .16f, {{1, .26f, .2f, .16f}, {5, .14f, .02f, .06f}, {.5f, .24f, .35f, .3f}, {1, 1, 1, 1}}},           // slap bass
    {4, .26f, {{1, .32f, .3f, .22f}, {1, 1, 1, 1, -4}, {.5f, .24f, .4f, .3f}, {1, .7f, 1, 1, 4}}},            // synth bass
    {2, .16f, {{1, .17f, .85f, .6f}, {3, .05f, .8f, .8f, 5}, {1, .13f, .85f, .5f, -3}, {1, 1, 1, 1}}},        // strings
    {4, .04f, {{2, .22f, .02f, .10f}, {1, 1, 1, 1}, {3, .14f, .02f, .08f}, {2, .35f, 1, 1, 3}}},              // plucked strings
    {5, .14f, {{1, .19f, .75f, .5f}, {1, .85f, 1, 1, -6}, {2, .32f, 1, 1, 5}, {1, .7f, 1, 1, 6}}},            // ensemble
    {4, .03f, {{2, .07f, .9f, 1}, {1, 1, 1, 1, -5}, {3, .06f, .8f, 1}, {1, .8f, 1, 1, 6}}},                   // choir
    {4, .18f, {{1, .30f, .65f, .22f}, {1, 1, 1, 1, -2}, {1, .24f, .55f, .3f}, {1, .8f, 1, 1, 3}}},            // brass
    {5, .24f, {{1, .32f, .5f, .4f}, {1, .9f, 1, 1, -7}, {1, .8f, 1, 1, 7}, {2, .3f, 1, 1}}},                  // synth brass
    {3, .10f, {{2, .13f, .85f, .4f}, {1, .10f, .8f, .5f}, {3, .10f, .75f, .4f}, {1, 1, 1, 1}}},               // reed
    {6, .02f, {{2, .05f, .5f, .2f}, {1, 1, 1, 1}, {2, .12f, 1, 1, 2}, {3, .05f, .6f, .3f}}},                  // pipe
    {4, .00f, {{2, .30f, .9f, .6f}, {1, 1, 1, 1, -3}, {2, .22f, .8f, .5f}, {1, .7f, 1, 1, 4}}},               // square lead
    {5, .28f, {{1, .26f, .85f, .6f}, {1, .9f, 1, 1, -5}, {1, .8f, 1, 1, 5}, {2, .25f, 1, 1}}},                // saw lead
    {5, .06f, {{1, .12f, .6f, 1.8f}, {1, .85f, 1, 1, -6}, {2, .4f, 1, 1, 4}, {1, .7f, 1, 1, 6}}},             // pad
    {4, .02f, {{3, .14f, .4f, 1.6f}, {1, 1, 1, 1, -4}, {7, .08f, .2f, 1.0f}, {2, .45f, 1, 1, 5}}},            // glass
    {3, .12f, {{5, .16f, .1f, .2f}, {2, .15f, .2f, .3f}, {1, .20f, .2f, .3f, 3}, {1, 1, 1, 1}}},              // ethnic
    {4, .00f, {{3.5f, .28f, .02f, .06f}, {1, 1, 1, 1}, {1.41f, .20f, 0, .05f}, {2, .4f, 1, 1}}},              // percussive
    {0, .30f, {{7, .40f, .6f, .9f}, {3.5f, .25f, .5f, .8f}, {1.5f, .25f, .5f, .7f}, {1, 1, 1, 1}}},           // effects
};

constexpr uint8_t kPrograms[128] = {
    kFmPiano, kFmPiano, kFmElectric, kFmPiano, kFmElectric, kFmElectric, kFmClav, kFmClav,
    kFmTubular, kFmMallet, kFmTubular, kFmTubular, kFmMallet, kFmMallet, kFmTubular, kFmPluck,
    kFmOrgan, kFmOrgan, kFmOrgan, kFmOrgan, kFmReedOrgan, kFmReedOrgan, kFmReedOrgan, kFmReedOrgan,
    kFmGuitar, kFmGuitar, kFmElectric, kFmGuitar, kFmMuted, kFmDrive, kFmDrive, kFmGlass,
    kFmBass, kFmBass, kFmSlap, kFmBass, kFmSlap, kFmSlap, kFmSynthBass, kFmSynthBass,
    kFmStrings, kFmStrings, kFmStrings, kFmStrings, kFmStrings, kFmPluck, kFmPluck, kFmMallet,
    kFmEnsemble, kFmEnsemble, kFmEnsemble, kFmPad, kFmChoir, kFmChoir, kFmChoir, kFmSynthBrass,
    kFmBrass, kFmBrass, kFmBrass, kFmBrass, kFmBrass, kFmBrass, kFmSynthBrass, kFmSynthBrass,
    kFmReed, kFmReed, kFmReed, kFmReed, kFmReed, kFmReed, kFmReed, kFmReed,
    kFmPipe, kFmPipe, kFmPipe, kFmPipe, kFmPipe, kFmPipe, kFmPipe, kFmPipe,
    kFmSquare, kFmSaw, kFmPipe, kFmSquare, kFmSaw, kFmChoir, kFmSaw, kFmSynthBass,
    kFmGlass, kFmPad, kFmSynthBrass, kFmChoir, kFmStrings, kFmGlass, kFmPad, kFmPad,
    kFmGlass, kFmPad, kFmGlass, kFmGlass, kFmSaw, kFmEffect, kFmGlass, kFmSaw,
    kFmEthnic, kFmEthnic, kFmEthnic, kFmPluck, kFmMallet, kFmReed, kFmStrings, kFmReed,
    kFmTubular, kFmWood, kFmTubular, kFmWood, kFmWood, kFmWood, kFmWood, kFmEffect,
    kFmEffect, kFmEffect, kFmEffect, kFmPipe, kFmSquare, kFmEffect, kFmEffect, kFmEffect,
};

// Bit n is set if operator n + 1 is heard rather than bending another.
constexpr int kCarriers[8] = {8, 8, 8, 8, 10, 14, 14, 15};

}  // namespace

const Sample& sample(int id, double hz) {
    static const Recordings recordings = recordAll();
    const int zone = hz < 125 ? 0 : hz < 500 ? 1 : hz < 2300 ? 2 : 3;
    return recordings[size_t(std::clamp(id, 0, int(kSampleCount) - 1))][size_t(zone)];
}

float readSmooth(const Sample& s, double at) {
    const int i = int(at);
    const float t = float(at - i);
    auto value = [&s](int k) {  // the loop joins on to its own start
        return s.data[size_t(k >= 2 * kSampleLength ? k - kSampleLength : std::max(k, 0))];
    };
    const float a = value(i - 1), b = value(i), c = value(i + 1), d = value(i + 2);
    return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
}

float readStepped(const Sample& s, double at, double step) {
    auto level = [&s](int k) {
        const float v = s.data[size_t(2 * (k >= kSampleLength ? k - kSampleLength / 2 : std::max(k, 0)))];
        return std::round(std::clamp(v, -1.0f, 1.0f) * 127) / 127;
    };
    // The average since the last output sample, so the steps themselves do not alias.
    const double to = at / 2, from = to - std::min(step / 2, 32.0);
    if (to - from < 1e-6) return level(int(to));
    float sum = 0;
    for (double x = from; x < to;) {
        const double edge = std::floor(x), next = std::min(edge + 1, to);
        sum += level(int(edge)) * float(next - x);
        x = next;
    }
    return sum / float(to - from);
}

const Patch& patch(int id) { return kPatches[std::clamp(id, 0, int(std::size(kPatches)) - 1)]; }

int patchFor(int program) { return kPrograms[program & 127]; }

void operatorLevels(const Patch& p, double age, float bright, float levels[4]) {
    for (int i = 0; i < 4; ++i) {
        const Operator& o = p.op[i];
        levels[i] = o.level * float(o.sustain + (1 - o.sustain) * std::exp(-age * 3 / std::max(o.decay, 0.01f)));
        if (!(kCarriers[p.algorithm & 7] >> i & 1)) levels[i] *= bright;
    }
}

float fm4(const Patch& p, FmState& s, const float levels[4], double step) {
    auto op = [&](int i, float modulation) {
        const float v = float(std::sin(kTau * (s.phase[i] + modulation)));
        return v * levels[i];
    };
    // Operator 1 feeds back on itself.
    const float a = op(0, (s.last[0] + s.last[1]) * 0.5f * p.feedback);
    s.last[1] = s.last[0];
    s.last[0] = levels[0] > 0 ? a / levels[0] : 0;

    float out = 0;
    int carriers = 1;
    switch (p.algorithm) {
        case 0: out = op(3, op(2, op(1, a))); break;
        case 1: out = op(3, op(2, a + op(1, 0))); break;
        case 2: out = op(3, a + op(2, op(1, 0))); break;
        case 3: out = op(3, op(1, a) + op(2, 0)); break;
        case 4: out = op(1, a) + op(3, op(2, 0)); carriers = 2; break;
        case 5: out = op(1, a) + op(2, a) + op(3, a); carriers = 3; break;
        case 6: out = op(1, a) + op(2, 0) + op(3, 0); carriers = 3; break;
        default: out = a + op(1, 0) + op(2, 0) + op(3, 0); carriers = 4; break;
    }
    for (int i = 0; i < 4; ++i) {
        s.phase[i] += step * p.op[i].multiple * (1 + p.op[i].detune * 0.00057779);  // cents
        s.phase[i] -= std::floor(s.phase[i]);
    }
    return std::clamp(out / std::sqrt(float(carriers)), -1.2f, 1.2f);
}

}  // namespace cw
