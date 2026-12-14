#include "eq.hpp"

#include <algorithm>
#include <cmath>

namespace cw {

void Equalizer::clear() { state_ = {}; }

void Equalizer::process(float* stereo, int frames, const std::array<float, kBands>& gains, int rate) {
    for (int band = 0; band < kBands; ++band) {
        if (std::abs(gains[band]) < 0.05f) continue;
        // Peaking filter from the Audio EQ Cookbook, about 1.5 octaves wide.
        const double w = 6.283185307179586 * std::min<double>(kBandHz[band], rate * 0.45) / rate;
        const double a = std::pow(10.0, gains[band] / 40.0), alpha = std::sin(w) / 2.0;
        const double a0 = 1 + alpha / a;
        const float b0 = float((1 + alpha * a) / a0), b1 = float(-2 * std::cos(w) / a0);
        const float b2 = float((1 - alpha * a) / a0), a2 = float((1 - alpha / a) / a0);
        for (int side = 0; side < 2; ++side) {
            State& s = state_[band][side];
            for (int n = 0; n < frames; ++n) {
                const float x = stereo[2 * n + side];
                float y = b0 * x + b1 * s.x1 + b2 * s.x2 - b1 * s.y1 - a2 * s.y2;
                if (std::abs(y) < 1e-20f) y = 0;  // denormals are slow
                s.x2 = s.x1;
                s.x1 = x;
                s.y2 = s.y1;
                s.y1 = y;
                stereo[2 * n + side] = y;
            }
        }
    }
}

}  // namespace cw
