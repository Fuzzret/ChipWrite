// A click on every beat, mixed over the playing song. Never exported.
#pragma once
#include "midi.hpp"

namespace cw {

// Beats (quarter notes) from the start of the song, and back to seconds.
double beatsAt(const Song& song, double seconds);
double secondsAt(const Song& song, double beats);

class Metronome {
public:
    // `stereo` covers the song from `from` seconds on, at `speed`.
    void mix(float* stereo, int frames, const Song& song, double from, double speed, int rate);

private:
    void click(float* stereo, int frames, int rate);
    double phase_ = 0, level_ = 0, pitch_ = 0;
};

}  // namespace cw
