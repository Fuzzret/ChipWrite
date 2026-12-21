// Sound sources for the Super Nintendo and Genesis styled sets. Original data.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace cw {

// Looped recordings, built from harmonics when first needed: a bright start that
// settles into a loop. The SNES set plays them clean, the Amiga one in 8 bits.
constexpr int kSampleLength = 16384;  // of the start, and of the loop after it
constexpr double kSampleRate = 32000;
enum SampleId {
    kSmPiano, kSmMallet, kSmOrgan, kSmGuitar, kSmBass, kSmStrings, kSmBrass, kSmReed,
    kSmFlute, kSmLead, kSmPad, kSmBell, kSmChoir, kSmDrive, kSampleCount
};
struct Sample {
    std::vector<float> data;  // the start, then the loop
    double root = 0;          // Hz at which it was recorded
};
// The recording to use for a note of this pitch; there is one every two octaves.
const Sample& sample(int id, double hz);
// Its value at a position, which must have been kept in range by wrapSample().
float readSmooth(const Sample& s, double at);               // cubic interpolation
float readStepped(const Sample& s, double at, double step);  // 8 bits at half the rate, held between
inline void wrapSample(double& at) {
    while (at >= 2 * kSampleLength) at -= kSampleLength;
}

// Genesis style: four sine operators wired in one of eight ways.
struct Operator {
    float multiple;  // frequency relative to the note
    float level;     // modulators: depth in cycles; carriers: loudness
    float sustain;   // share of the level that remains
    float decay;     // seconds
    float detune = 0;  // cents
};
struct Patch {
    int algorithm;   // 0..7, numbered as on the YM2612
    float feedback;  // operator 1 into itself
    Operator op[4];
};
const Patch& patch(int id);
int patchFor(int program);  // the patch for a General MIDI program

struct FmState {
    double phase[4] = {};
    float last[2] = {};  // operator 1's two previous outputs
};
// One output sample in -1..1. `levels` are the operators' current levels.
float fm4(const Patch& p, FmState& state, const float levels[4], double step);
// `bright` scales the modulators: hard and low notes have more overtones.
void operatorLevels(const Patch& p, double age, float bright, float levels[4]);

}  // namespace cw
