// Five-band equalizer for the final mix.
#pragma once
#include <array>

namespace cw {

constexpr int kBands = 5;
constexpr float kBandHz[kBands] = {80, 250, 1000, 4000, 12000};

class Equalizer {
public:
    void clear();
    // gains in dB; a band at 0 is skipped, so a flat setting changes nothing.
    void process(float* stereo, int frames, const std::array<float, kBands>& gains, int sampleRate);

private:
    struct State { float x1 = 0, x2 = 0, y1 = 0, y2 = 0; };
    std::array<std::array<State, 2>, kBands> state_{};
};

}  // namespace cw
