// Stepped and sharp-edged waves without aliasing. A jump that falls between two
// output samples is spread over both, instead of landing on whichever is nearer.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

#include "instruments.hpp"

namespace cw {

// A falling saw (1 to -1) integrated twice, over phases of any size.
inline double sawTwice(double phase) {
    const double x = phase - std::floor(phase);
    return x * (x * (0.5 - x / 3) - 1.0 / 6);
}

// The saw as heard through a triangular window two samples wide.
inline double smoothSaw(double phase, double step) {
    if (step < 1e-6) return 1 - 2 * (phase - std::floor(phase));
    return (sawTwice(phase + step) - 2 * sawTwice(phase) + sawTwice(phase - step)) / (step * step);
}

// A pulse from -1 to 1, less its constant offset: narrow ones would thump otherwise.
inline double smoothPulse(double phase, double step, double width) {
    return smoothSaw(phase, step) - smoothSaw(phase - width, step);
}

// The same window over a 32-step waveform.
class SmoothWave {
public:
    explicit SmoothWave(const Wave& wave) {
        double mean = 0;
        for (int v : wave) mean += v / 32.0;
        for (int i = 0; i < 32; ++i) level_[size_t(i)] = (wave[size_t(i)] - mean) / 127;
        double sum = 0, average = 0;
        for (size_t i = 0; i < 32; ++i) {
            once_[i] = sum;
            average += (sum + level_[i] / 64) / 32;
            sum += level_[i] / 32;
        }
        double total = 0;
        for (size_t i = 0; i < 32; ++i) {
            once_[i] -= average;
            twice_[i] = total;
            total += once_[i] / 32 + level_[i] / 2048;
        }
    }
    double at(double phase, double step) const {
        if (step < 1e-6) return level_[size_t((phase - std::floor(phase)) * 32) & 31];
        return (twice(phase + step) - 2 * twice(phase) + twice(phase - step)) / (step * step);
    }

private:
    double twice(double phase) const {
        const double x = (phase - std::floor(phase)) * 32;
        const size_t i = size_t(x) & 31;
        const double t = (x - std::floor(x)) / 32;
        return twice_[i] + t * (once_[i] + t * level_[i] / 2);
    }
    std::array<double, 32> level_{}, once_{}, twice_{};  // the wave, and its integrals
};

// The average of a stepped signal between two places counted in steps.
// `level` gives the height of a step, whose number may be negative.
template <class F>
float stairAverage(F level, double from, double to) {
    if (to - from < 1e-9) return float(level(int(std::floor(to))));
    double sum = 0;
    for (double at = from; at < to;) {
        const double edge = std::floor(at), next = std::min(edge + 1, to);
        sum += level(int(edge)) * (next - at);
        at = next;
    }
    return float(sum / (to - from));
}

}  // namespace cw
