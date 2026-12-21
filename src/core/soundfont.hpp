// SoundFont 2 loading: presets flattened into playable regions.
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace cw {

constexpr int kGenerators = 61;  // the settings a SoundFont sound has, by number

// Lets a controller, or how a key is played, change one of the settings.
struct Modulator {
    uint16_t source = 0, amountSource = 0;
    uint8_t target = 0, transform = 0;
    int16_t amount = 0;
};
// What a source gives, 0 to 1 or -1 to 1, for a value of 0 to 1.
float modulatorCurve(uint16_t source, float value);

struct Region {
    int keyLow = 0, keyHigh = 127, velLow = 0, velHigh = 127;
    uint32_t start = 0, end = 0, loopStart = 0, loopEnd = 0;  // indexes into samples
    int loopMode = 0;            // 0 none, 1 loop, 3 loop until release
    float sampleRate = 44100;
    float rootKey = 60;          // includes the sample's pitch correction
    float tune = 0;              // semitones
    float keyScale = 1;          // semitones per key
    float gain = 1;
    float pan = 0;               // -1 left .. 1 right
    float delay = 0, attack = 0.001f, hold = 0, decay = 0.001f, release = 0.001f;  // seconds
    float sustain = 1;           // amplitude
    float cutoff = 0;            // Hz, 0 for none
    int exclusive = 0;
    int fixedKey = -1, fixedVelocity = -1;  // played whatever the key or velocity
    std::array<int16_t, kGenerators> gen{};  // every setting, in the file's own units
    std::vector<Modulator> modulators;
    // The modulators every sound has unless its font changes them, as a share of the usual.
    float byVelocity = 1, byWheel = 1, byPressure = 1, toReverb = 1, toChorus = 1;
};

struct Preset {
    int bank = 0, program = 0;
    std::string name;
    std::vector<Region> regions;
};

struct SoundFont {
    std::string name;
    std::vector<float> samples;
    std::vector<Preset> presets;

    // Exact bank and program, else the usual fallbacks; null if there are none.
    const Preset* find(int bank, int program, bool drums) const;
};

// Throws std::runtime_error on anything that is not a usable .sf2 or .sf3 file.
std::shared_ptr<const SoundFont> parseSoundFont(const std::vector<uint8_t>& data);
std::shared_ptr<const SoundFont> loadSoundFont(const std::string& utf8Path);

}  // namespace cw
