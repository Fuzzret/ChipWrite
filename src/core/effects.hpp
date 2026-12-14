// Reverb and chorus fed by per-channel sends (MIDI CC91 and CC93).
#pragma once
#include <array>
#include <vector>

namespace cw {

class Effects {
public:
    explicit Effects(int sampleRate);
    void clear();
    // Adds the wet signal to `out`. All three buffers are stereo.
    void process(float* out, const float* reverbSend, const float* chorusSend, int frames);
    bool ringing() const { return tail_ > 0; }

private:
    struct Line {
        std::vector<float> data;
        size_t at = 0;
        float store = 0;
    };
    int rate_;
    std::array<std::array<Line, 4>, 2> combs_;
    std::array<std::array<Line, 2>, 2> passes_;
    std::array<std::vector<float>, 2> chorus_;
    size_t chorusAt_ = 0;
    double lfo_ = 0;
    int tail_ = 0;
};

}  // namespace cw
