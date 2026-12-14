// The melodic engines beyond wavetable and FM: analog, phase distortion,
// plucked string and additive organ. Drums still come from the drum set.
#pragma once
#include <cstddef>

#include "instruments.hpp"

namespace cw {

enum class Engine { Wavetable, Fm, Analog, Phase, Pluck, Organ };
constexpr int kEngineCount = 6;
const char* engineName(Engine engine);  // short, for the status line

// User controls for the added engines. The defaults are the designed sound.
struct EngineParams {
    float cutoff = 1;          // analog filter, multiplies the cut-off
    float resonance = 0;       // analog filter, 0..1
    float brightness = 0.5f;   // plucked string, 0..1
    float ring = 1;            // plucked string decay time multiplier
    float depth = 1;           // phase distortion amount multiplier
    bool customDrawbars = false;
    int drawbars[9] = {8, 8, 8, 0, 0, 0, 0, 0, 0};  // 0..8
};

// What one voice remembers between samples.
struct EngineState {
    double phase = 0, phase2 = 0;
    float low = 0, band = 0;
    bool plucked = false;
    int write = 0;
    unsigned noise = 0x9E3779B9u;
};

// Envelope and vibrato for a General MIDI program.
Instrument engineInstrument(Engine engine, int program);

// Settings that hold for one render block.
struct EngineBlock {
    Engine engine;
    int program;
    double step;           // cycles per sample
    double age;            // seconds since note-on
    float velocity;
    int rate;
    float* string;         // delay line for Engine::Pluck
    int stringSize;
    const EngineParams* params;
    // filled by prepare()
    float a = 0, b = 0, c = 0;
    double delay = 0;
    float partial[9] = {};
};

void prepare(EngineBlock& block, EngineState& state);
float engineSample(const EngineBlock& block, EngineState& state);

}  // namespace cw
