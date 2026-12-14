#include "consoles.hpp"

#include <algorithm>
#include <cmath>

namespace cw {
namespace {

constexpr double kTau = 6.283185307179586;

std::array<Sample, kSampleCount> buildSamples() {
    // Loudness of harmonics 1 to 10.
    static constexpr double kPartials[kSampleCount][10] = {
        {1, .50, .33, .18, .12, .09, .05, .04, .02, .02},  // piano
        {1, 0, 0, .35, 0, 0, 0, 0, 0, .10},                // mallet
        {1, .80, .60, .50, 0, .30, 0, .25, 0, 0},          // organ
        {1, .65, .20, .40, .25, .05, .15, .05, .05, 0},    // guitar
        {1, .45, .20, .08, .04, 0, 0, 0, 0, 0},            // bass
        {1, .55, .40, .28, .20, .16, .12, .10, .07, .05},  // strings
        {1, .90, .80, .60, .45, .30, .20, .14, .10, .06},  // brass
        {1, .10, .70, .15, .45, .10, .25, .05, .10, 0},    // reed
        {1, .15, .06, .02, 0, 0, 0, 0, 0, 0},              // flute
        {1, .50, .35, .25, .20, .15, .12, .08, .05, .03},  // lead
        {1, .25, .30, .08, .12, .03, .05, 0, 0, 0},        // pad
        {1, 0, .50, 0, 0, .35, 0, 0, .25, 0},              // bell
    };
    std::array<Sample, kSampleCount> out{};
    for (int s = 0; s < kSampleCount; ++s) {
        double peak = 0, v[kSampleLength];
        for (int i = 0; i < kSampleLength; ++i) {
            v[i] = 0;
            for (int h = 0; h < 10; ++h)  // spread the phases for a less buzzy shape
                v[i] += kPartials[s][h] * std::sin(kTau * (h + 1) * i / kSampleLength + h * h * 0.7);
            peak = std::max(peak, std::abs(v[i]));
        }
        for (int i = 0; i < kSampleLength; ++i) out[s][i] = float(v[i] / peak);
    }
    return out;
}

constexpr Patch kPatches[kPatchCount] = {
    // alg fb    {multiple, level, sustain, decay} x 4
    {4, .08f, {{1, .28f, .15f, .7f}, {1, 1, 1, 1}, {7, .10f, 0, .15f}, {1, .7f, 1, 1}}},      // piano
    {4, .00f, {{7, .22f, .05f, .3f}, {1, 1, 1, 1}, {3, .18f, 0, .5f}, {2, .5f, 1, 1}}},       // chromatic
    {7, .10f, {{.5f, .5f, 1, 1}, {1, .8f, 1, 1}, {2, .5f, 1, 1}, {4, .3f, 1, 1}}},            // organ
    {3, .15f, {{3, .25f, .2f, .3f}, {1, .2f, .3f, .5f}, {1, .2f, .4f, .4f}, {1, 1, 1, 1}}},   // guitar
    {0, .12f, {{.5f, .20f, .4f, .2f}, {1, .25f, .2f, .25f}, {1, .30f, .3f, .3f}, {1, 1, 1, 1}}},  // bass
    {2, .16f, {{1, .18f, .8f, .6f}, {2, .10f, .7f, .8f}, {1, .14f, .8f, .5f}, {1, 1, 1, 1}}},  // strings
    {5, .14f, {{1, .22f, .6f, .3f}, {1, .8f, 1, 1}, {2, .35f, 1, 1}, {1, .5f, 1, 1}}},        // ensemble
    {4, .18f, {{1, .32f, .7f, .15f}, {1, 1, 1, 1}, {1, .28f, .6f, .2f}, {1, .8f, 1, 1}}},     // brass
    {3, .14f, {{2, .12f, .8f, .5f}, {1, .10f, .8f, .5f}, {3, .12f, .7f, .4f}, {1, 1, 1, 1}}},  // reed
    {6, .02f, {{2, .06f, .5f, .2f}, {1, 1, 1, 1}, {2, .10f, 1, 1}, {4, .04f, 1, 1}}},         // pipe
    {4, .22f, {{1, .35f, .8f, .5f}, {1, 1, 1, 1}, {2, .25f, .7f, .6f}, {1, .6f, 1, 1}}},      // lead
    {5, .06f, {{1, .14f, .7f, 1.5f}, {1, .8f, 1, 1}, {2, .4f, 1, 1}, {3, .2f, 1, 1}}},        // pad
    {2, .24f, {{5, .15f, .4f, 1}, {1.5f, .2f, .5f, 1}, {2, .2f, .4f, .8f}, {1, 1, 1, 1}}},    // effects
    {3, .12f, {{5, .20f, .1f, .2f}, {2, .18f, .2f, .3f}, {1, .22f, .2f, .3f}, {1, 1, 1, 1}}},  // ethnic
    {4, .00f, {{3.5f, .35f, .05f, .12f}, {1, 1, 1, 1}, {1.41f, .25f, 0, .1f}, {1, .5f, 1, 1}}},  // percussive
    {0, .35f, {{7, .5f, .6f, .9f}, {3.5f, .3f, .5f, .8f}, {1.5f, .3f, .5f, .7f}, {1, 1, 1, 1}}},  // sfx
};

}  // namespace

const Sample& sample(int id) {
    static const auto samples = buildSamples();
    return samples[std::clamp(id, 0, int(kSampleCount) - 1)];
}

const Patch& patch(int id) { return kPatches[std::clamp(id, 0, kPatchCount - 1)]; }

void operatorLevels(const Patch& p, double age, float levels[4]) {
    for (int i = 0; i < 4; ++i) {
        const Operator& o = p.op[i];
        levels[i] = o.level * float(o.sustain + (1 - o.sustain) * std::exp(-age * 3 / std::max(o.decay, 0.01f)));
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
        s.phase[i] += step * p.op[i].multiple;
        s.phase[i] -= std::floor(s.phase[i]);
    }
    // The DAC had nine bits.
    return std::round(std::clamp(out / std::sqrt(float(carriers)), -1.0f, 1.0f) * 255) / 255;
}

}  // namespace cw
