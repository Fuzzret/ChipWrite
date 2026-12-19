// What the console players share: a clock that calls the music routine at a
// fixed rate, and removal of the constant offset the sound chips put out.
#pragma once
#include <algorithm>
#include <stdexcept>

#include "tune.hpp"

namespace cw {

constexpr double kRipSeconds = 150;  // rips do not say how long a song is

class ChipTune : public Tune {
public:
    ChipTune(int rate, int channels, double playsPerSecond)
        : Tune(rate, channels), plays_(std::clamp(playsPerSecond, 1.0, 1000.0)) {}

protected:
    virtual void play() = 0;                              // one call of the music routine
    virtual void chip(float* value, float* pan) = 0;      // one output sample

    void sample(double speed, float* value, float* pan) override {
        if (untilPlay_ <= 0) {
            play();
            untilPlay_ += rate_ / plays_ / std::max(speed, 0.05);
        }
        untilPlay_ -= 1;
        chip(value, pan);
        settle(value);
    }
    void settle(float* value) {  // removes the constant offset
        for (int c = 0; c < channels(); ++c) {
            const float in = value[c];
            out_[c] = in - in_[c] + 0.996f * out_[c];
            in_[c] = in;
            value[c] = out_[c];
        }
    }

private:
    double plays_, untilPlay_ = 0;
    std::array<float, kTuneChannels> in_{}, out_{};
};

// Up to `length` bytes of header text.
inline std::string headerText(const std::vector<uint8_t>& data, size_t at, size_t length) {
    std::string out;
    for (size_t i = at; i < at + length && i < data.size() && data[i]; ++i)
        out += data[i] >= 32 && data[i] < 127 ? char(data[i]) : ' ';
    return out;
}

}  // namespace cw
