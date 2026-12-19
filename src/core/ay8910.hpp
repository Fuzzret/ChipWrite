// The AY-3-8910 and its relatives: three squares, shared noise and envelope.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace cw {

class Ay8910 {
public:
    void write(int reg, uint8_t v) {
        if (reg < 0 || reg > 15) return;
        regs_[reg] = v;
        if (reg == 13) {  // any write starts the envelope again
            envelope_ = 0;
            done_ = false;
            rising_ = v & 4;
        }
    }

    void render(float* value, double clock, int rate) {  // one output sample
        const int noisePeriod = std::max(1, regs_[6] & 31);
        for (noiseClock_ += clock / (16.0 * noisePeriod) / rate; noiseClock_ >= 1; noiseClock_ -= 1) {
            const uint32_t bit = (noise_ ^ (noise_ >> 3)) & 1;
            noise_ = noise_ >> 1 | bit << 16;
        }
        const int period = std::max(1, regs_[11] | regs_[12] << 8);
        for (envelopeClock_ += clock / (8.0 * period) / rate; envelopeClock_ >= 1; envelopeClock_ -= 1) step();
        const int shape = rising_ ? envelope_ : 31 - envelope_;
        for (int c = 0; c < 3; ++c) {
            const int tone = std::max(1, regs_[2 * c] | (regs_[2 * c + 1] & 15) << 8);
            phase_[c] += clock / (16.0 * tone) / rate;
            phase_[c] -= std::floor(phase_[c]);
            const bool high = (phase_[c] < 0.5 || (regs_[7] >> c & 1)) && ((noise_ & 1) || (regs_[7] >> (c + 3) & 1));
            const int level = regs_[8 + c] & 16 ? shape : (regs_[8 + c] & 15) * 2 + 1;
            value[c] = high && level > 1 ? float(std::pow(2.0, (level - 31) / 4.0)) : 0.0f;
        }
    }

private:
    void step() {
        if (done_ || ++envelope_ < 32) return;
        const int shape = regs_[13];
        if (!(shape & 8)) {  // one sweep, then silence
            done_ = true;
            rising_ = true;
            envelope_ = 0;
        } else if (shape & 1) {  // hold
            done_ = true;
            if (shape & 2) rising_ = !rising_;
            envelope_ = 31;
        } else {
            envelope_ = 0;
            if (shape & 2) rising_ = !rising_;
        }
    }
    std::array<uint8_t, 16> regs_{};
    std::array<double, 3> phase_{};
    uint32_t noise_ = 1;
    double noiseClock_ = 0, envelopeClock_ = 0;
    int envelope_ = 0;
    bool done_ = true, rising_ = true;
};

}  // namespace cw
