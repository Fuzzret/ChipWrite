#include "metronome.hpp"

#include <algorithm>
#include <cmath>

namespace cw {

double beatsAt(const Song& song, double seconds) {
    double beats = 0, from = 0, bpm = 120;
    for (const Tempo& t : song.tempos) {
        if (t.time >= seconds) break;
        beats += (t.time - from) * bpm / 60;
        from = t.time;
        bpm = t.bpm;
    }
    return beats + (seconds - from) * bpm / 60;
}

double secondsAt(const Song& song, double beats) {
    double before = 0, from = 0, bpm = 120;
    for (const Tempo& t : song.tempos) {
        const double here = before + (t.time - from) * bpm / 60;
        if (here >= beats) break;
        before = here;
        from = t.time;
        bpm = t.bpm;
    }
    return from + (beats - before) * 60 / bpm;
}

void Metronome::click(float* stereo, int frames, int rate) {
    const double fall = std::exp(-1.0 / (0.012 * rate));
    for (int i = 0; i < frames && level_ > 1e-4; ++i, level_ *= fall) {
        phase_ = std::fmod(phase_ + pitch_ / rate, 1.0);
        const float v = float(std::sin(phase_ * 6.283185307179586) * level_);
        for (int side = 0; side < 2; ++side) stereo[2 * i + side] = std::clamp(stereo[2 * i + side] + v, -1.0f, 1.0f);
    }
}

void Metronome::mix(float* stereo, int frames, const Song& song, double from, double speed, int rate) {
    if (speed <= 0) return;
    int done = 0;
    double beat = std::ceil(beatsAt(song, from) - 1e-6);
    for (int guard = 0; guard < 64; ++guard, ++beat) {  // absurd tempos do not stall the sound
        const int at = int(std::max(0.0, (secondsAt(song, beat) - from) / speed * rate));
        if (at >= frames) break;
        click(stereo + 2 * done, at - done, rate);
        done = at;
        phase_ = 0;
        level_ = 0.35;
        pitch_ = std::fmod(beat, 4.0) == 0 ? 1760 : 1175;
    }
    click(stereo + 2 * done, frames - done, rate);
}

}  // namespace cw
