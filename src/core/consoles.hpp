// Sound sources for the Super Nintendo and Genesis styled sets. Original data.
#pragma once
#include <array>

namespace cw {

// SNES style: short looped "samples" built from harmonics at startup.
constexpr int kSampleLength = 128;
using Sample = std::array<float, kSampleLength>;
enum SampleId {
    kSmPiano, kSmMallet, kSmOrgan, kSmGuitar, kSmBass, kSmStrings, kSmBrass, kSmReed,
    kSmFlute, kSmLead, kSmPad, kSmBell, kSampleCount
};
const Sample& sample(int id);

// Genesis style: four sine operators wired in one of eight ways.
struct Operator {
    float multiple;  // frequency relative to the note
    float level;     // modulators: depth in cycles; carriers: loudness
    float sustain;   // share of the level that remains
    float decay;     // seconds
};
struct Patch {
    int algorithm;   // 0..7, numbered as on the YM2612
    float feedback;  // operator 1 into itself
    Operator op[4];
};
constexpr int kPatchCount = 16;  // one per General MIDI group of eight
const Patch& patch(int id);

struct FmState {
    double phase[4] = {};
    float last[2] = {};  // operator 1's two previous outputs
};
// One output sample in -1..1. `levels` are the operators' current levels.
float fm4(const Patch& p, FmState& state, const float levels[4], double step);
void operatorLevels(const Patch& p, double age, float levels[4]);

}  // namespace cw
