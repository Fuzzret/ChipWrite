// Original instrument and drum definitions. Nothing here comes from GXSCC.
#pragma once
#include <array>
#include <cstdint>

namespace cw {

// Gba is no longer offered; it stays so saved numbers keep their meaning, and plays as Snes.
enum class InstrumentSet { Full, Pulse, Chip, Famicom, Amiga, Snes, Genesis, GameBoy, Gba, X16, SoundFont, Triangle, Custom,
                           Commodore64, PcEngine, MasterSystem };  // Chip: one square-ish voice, no shaping
enum class DrumSet { Standard, Noise, Famicom, Amiga, Snes, Genesis, GameBoy, Gba, X16, Commodore64, PcEngine, MasterSystem };
DrumSet matchingDrums(InstrumentSet set);  // the kit of the same machine, else Standard

// How many notes a machine could sound at once.
struct Hardware {
    int main = 0;       // tone channels; 0: no real machine, so no limit
    int second = 0;     // channels of a second kind, which only some sounds use
    int drums = 0;      // drum channels of their own, or with `shared` the most drums may take
    bool shared = false;  // drums play on the tone channels
};
Hardware hardware(InstrumentSet set);
struct Instrument;
bool usesSecond(InstrumentSet set, const Instrument& instrument);  // which kind it plays on

using Wave = std::array<int8_t, 32>;

enum WaveId {
    kSquare, kPulse25, kPulse12, kTriangle, kSaw, kSoftSaw, kSine, kOrgan,
    kBright, kHollow, kStrings, kReed, kBell, kBass, kBrass, kChoir, kNesTriangle, kGbBass, kGbOrgan, kGbBell, kGbSaw,
    kPcePiano, kPceBell, kPceOrgan, kPceGuitar, kPceBass, kPceStrings, kPceBrass, kPceReed, kPceChoir, kWaveCount
};
constexpr int kCustomWave = kWaveCount;  // the waveform drawn by the user

// Where a voice's signal comes from.
enum class Osc { Table, PsgPulse, PsgSaw, PsgTriangle, Sampled, Fm4 };

struct Instrument {
    int wave = kSquare;
    float attack = 0.004f;    // seconds
    float decay = 0.3f;       // seconds to reach the sustain level
    float sustain = 0.6f;     // 0..1; 0 means the note dies away while held
    float release = 0.08f;    // seconds
    float vibrato = 0;        // built-in depth in semitones
    int transpose = 0;
    // drums only
    float pitch = 0;          // Hz of the tone part, 0 for none
    float pitchEnd = 0;       // the tone sweeps towards this
    float noise = 0;          // 0..1 share of noise
    float noiseHz = 0;        // noise clock; higher is brighter
    // FM mode only: a sine modulator driving a sine carrier
    float ratio = 1;          // modulator / carrier frequency
    float index = 0;          // modulation depth in radians at note-on
    float indexSustain = 1;   // share of the depth that remains
    float indexDecay = 0.3f;  // seconds
    float feedback = 0;
    bool halfSine = false;    // carrier with the negative half cut off
    // console and computer sets
    Osc osc = Osc::Table;
    float duty = 0.5f;        // PsgPulse width
    float pwm = 0;            // how far the width sweeps
    float pwmRate = 0.9f;     // sweeps a second
    float ring = 0;           // multiplied by a square this many times the pitch, as on the C64
    float cutoff = 0;         // resonant low-pass in Hz, 0 for none
    float cutoffEnd = 0;      // the filter moves here over `decay`
    float resonance = 0;      // 0..1
    int steps = 0;            // volume steps, 0 for smooth
    float stepDb = 0;         // if set, each step is this many dB, as the ear hears them
    bool lfsr = false;        // noise from a shift register, as on the NES
    bool shortNoise = false;  // its short, metallic loop
    float click = 0;          // seconds of noise before the tone starts
    bool stepped = false;     // samples played without smoothing
    // How the console sets shape a note: levels curve rather than fall in a
    // straight line, vibrato fades in, waves are free of aliasing.
    bool natural = false;
    int strikeWave = -1;      // waveform of the first moment
    float strikeTime = 0;     // seconds it lasts
    int above = 0;            // a second triangle this many semitones up
    float aboveMix = 0;       // and its share of the sound
    int source = 0;           // sample or FM patch number
    int user = -1;            // program in the user's instrument pack
    float chorus = 0;         // second sample voice, detuned by this many semitones
    float hold = 0;           // output sample rate in Hz, 0 for full rate
};

const Wave& wave(int id);
Instrument melodic(InstrumentSet set, int program);
Instrument percussion(DrumSet set, int key);
Instrument fmMelodic(int program);
// FM rhythm has one bass drum, snare, tom, hi-hat and cymbal at a time.
int rhythmGroup(int key);
const char* programName(int program);

}  // namespace cw
