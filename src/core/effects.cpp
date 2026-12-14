#include "effects.hpp"

#include <algorithm>
#include <cmath>

namespace cw {

Effects::Effects(int sampleRate) : rate_(sampleRate) {
    // Mutually prime-ish delays in seconds; the right side is slightly longer.
    static constexpr double kComb[4] = {0.0297, 0.0371, 0.0411, 0.0437};
    static constexpr double kPass[2] = {0.0050, 0.0017};
    for (int side = 0; side < 2; ++side) {
        for (int i = 0; i < 4; ++i) combs_[side][i].data.assign(size_t((kComb[i] + side * 0.0005) * rate_), 0.0f);
        for (int i = 0; i < 2; ++i) passes_[side][i].data.assign(size_t((kPass[i] + side * 0.0001) * rate_), 0.0f);
        chorus_[side].assign(size_t(rate_ * 0.03), 0.0f);
    }
}

void Effects::clear() {
    for (auto& side : combs_)
        for (auto& line : side) { std::fill(line.data.begin(), line.data.end(), 0.0f); line.at = 0; line.store = 0; }
    for (auto& side : passes_)
        for (auto& line : side) { std::fill(line.data.begin(), line.data.end(), 0.0f); line.at = 0; }
    for (auto& c : chorus_) std::fill(c.begin(), c.end(), 0.0f);
    chorusAt_ = 0;
    lfo_ = 0;
    tail_ = 0;
}

void Effects::process(float* out, const float* reverbSend, const float* chorusSend, int frames) {
    float peak = 0;
    const size_t size = chorus_[0].size();
    for (int n = 0; n < frames; ++n) {
        lfo_ += 0.8 / rate_;
        lfo_ -= std::floor(lfo_);
        for (int side = 0; side < 2; ++side) {
            const float in = reverbSend[2 * n + side];
            float wet = 0;
            for (auto& c : combs_[side]) {
                const float y = c.data[c.at];
                c.store += (y - c.store) * 0.6f;  // damping
                c.data[c.at] = in + c.store * 0.79f;
                c.at = (c.at + 1) % c.data.size();
                wet += y;
            }
            wet *= 0.22f;
            for (auto& p : passes_[side]) {
                const float y = p.data[p.at];
                p.data[p.at] = wet + y * 0.5f;
                p.at = (p.at + 1) % p.data.size();
                wet = y - wet * 0.5f;
            }

            // Chorus: a short delay that sweeps, a quarter turn apart between the sides.
            auto& line = chorus_[side];
            line[chorusAt_] = chorusSend[2 * n + side];
            const double delay = (0.012 + 0.004 * std::sin((lfo_ + side * 0.25) * 6.283185307179586)) * rate_;
            double at = double(chorusAt_) - delay;
            if (at < 0) at += double(size);
            const size_t i = size_t(at);
            const float t = float(at - double(i));
            wet += (line[i % size] * (1 - t) + line[(i + 1) % size] * t) * 0.8f;

            out[2 * n + side] += wet;
            peak = std::max(peak, std::abs(wet) + std::abs(in));
        }
        chorusAt_ = (chorusAt_ + 1) % size;
    }
    tail_ = peak > 3e-4f ? rate_ / 10 : std::max(0, tail_ - frames);
}

}  // namespace cw
