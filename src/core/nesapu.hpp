// The sound channels inside the NES: two pulses, triangle, noise and samples.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>

#include "smooth.hpp"

namespace cw {

inline constexpr uint8_t kNesLengths[32] = {10, 254, 20, 2,  40, 4,  80, 6,  160, 8,  60, 10, 14, 12, 26, 14,
                              12, 16,  24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
inline constexpr int kNesNoise[16] = {4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
inline constexpr int kNesDmc[16] = {428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54};

struct NesEnvelope {
    int volume = 0, decay = 0, divider = 0;
    bool constant = false, loop = false, start = false;
    void write(uint8_t v) { volume = v & 15; constant = v & 16; loop = v & 32; }
    void clock() {
        if (start) { start = false; decay = 15; divider = volume; return; }
        if (divider) { --divider; return; }
        divider = volume;
        if (decay) --decay;
        else if (loop) decay = 15;
    }
    int level() const { return constant ? volume : decay; }
};

// How much of the last output sample a pulse was high, so its edges do not alias.
inline float highPart(double phase, double step, double width) {
    auto until = [width](double x) { const double turns = std::floor(x); return turns * width + std::min(x - turns, width); };
    return step > 1e-9 ? float((until(phase) - until(phase - step)) / step) : phase < width ? 1.0f : 0.0f;
}

struct NesPulse {
    NesEnvelope envelope;
    int duty = 0, timer = 0, length = 0, sweepPeriod = 0, sweepShift = 0, sweepCount = 0;
    bool sweep = false, negate = false, reload = false, enabled = false;
    double phase = 0;
    int target(bool first) const {
        const int change = timer >> sweepShift;
        return negate ? timer - change - (first ? 1 : 0) : timer + change;
    }
};

class NesApu {
public:
    double clock = 1789773;                     // NTSC
    std::function<uint8_t(uint16_t)> memory;    // where the sample channel reads

    void write(uint16_t at, uint8_t v) {
        if (at < 0x4008) {
            NesPulse& p = pulse_[(at >> 2) & 1];
            switch (at & 3) {
                case 0: p.duty = v >> 6; p.envelope.write(v); break;
                case 1:
                    p.sweep = v & 0x80;
                    p.sweepPeriod = (v >> 4) & 7;
                    p.negate = v & 8;
                    p.sweepShift = v & 7;
                    p.reload = true;
                    break;
                case 2: p.timer = (p.timer & 0x700) | v; break;
                default:
                    p.timer = (p.timer & 0xFF) | (v & 7) << 8;
                    if (p.enabled) p.length = kNesLengths[v >> 3];
                    p.envelope.start = true;
                    p.phase = 0;
            }
            return;
        }
        switch (at) {
            case 0x4008: triangleControl_ = v & 0x80; linearValue_ = v & 0x7F; break;
            case 0x400A: triangleTimer_ = (triangleTimer_ & 0x700) | v; break;
            case 0x400B:
                triangleTimer_ = (triangleTimer_ & 0xFF) | (v & 7) << 8;
                if (triangleEnabled_) triangleLength_ = kNesLengths[v >> 3];
                linearReload_ = true;
                break;
            case 0x400C: noiseEnvelope_.write(v); break;
            case 0x400E: noiseShort_ = v & 0x80; noisePeriod_ = v & 15; break;
            case 0x400F:
                if (noiseEnabled_) noiseLength_ = kNesLengths[v >> 3];
                noiseEnvelope_.start = true;
                break;
            case 0x4010: dmcLoop_ = v & 0x40; dmcRate_ = v & 15; break;
            case 0x4011: dmcLevel_ = v & 127; break;
            case 0x4012: dmcStart_ = v; break;
            case 0x4013: dmcSize_ = v; break;
            case 0x4015:
                for (int i = 0; i < 2; ++i) {
                    pulse_[i].enabled = v & (1 << i);
                    if (!pulse_[i].enabled) pulse_[i].length = 0;
                }
                triangleEnabled_ = v & 4;
                noiseEnabled_ = v & 8;
                if (!triangleEnabled_) triangleLength_ = 0;
                if (!noiseEnabled_) noiseLength_ = 0;
                if (!(v & 16)) dmcLeft_ = 0;
                else if (!dmcLeft_) restartSample();
                break;
            default: break;
        }
    }

    uint8_t status() const {
        return uint8_t((pulse_[0].length > 0) | (pulse_[1].length > 0) << 1 | (triangleLength_ > 0) << 2 |
                       (noiseLength_ > 0) << 3 | (dmcLeft_ > 0) << 4);
    }

    void render(float* value, int rate) {  // one output sample of the five channels
        frame_ += 240.0 / rate;
        while (frame_ >= 1) {
            frame_ -= 1;
            quarter();
        }
        for (int i = 0; i < 2; ++i) {
            NesPulse& p = pulse_[i];
            const double by = clock / (16.0 * (p.timer + 1)) / rate;
            p.phase += by;
            p.phase -= std::floor(p.phase);
            static const double kDuty[4] = {0.125, 0.25, 0.5, 0.75};
            const bool silent = !p.length || p.timer < 8 || p.target(i == 0) > 0x7FF;
            value[i] = silent ? 0 : highPart(p.phase, by, kDuty[p.duty]) * p.envelope.level() / 15.0f;
        }
        double triangleStep = 0;
        if (triangleLength_ && linear_ && triangleTimer_ >= 2) {
            triangleStep = clock / (triangleTimer_ + 1) / rate;
            trianglePhase_ += triangleStep;
            trianglePhase_ -= std::floor(trianglePhase_ / 32) * 32;
        }
        auto height = [](int step) { step &= 31; return (step < 16 ? 15 - step : step - 16) / 15.0f; };
        value[2] = stairAverage(height, trianglePhase_ - triangleStep, trianglePhase_);  // held when stopped

        noiseClock_ += clock / kNesNoise[noisePeriod_] / rate;
        float sum = 0;
        int count = 0;
        for (; noiseClock_ >= 1; noiseClock_ -= 1, ++count) {
            const int bit = (shift_ ^ (shift_ >> (noiseShort_ ? 6 : 1))) & 1;
            shift_ = uint16_t(shift_ >> 1 | bit << 14);
            sum += shift_ & 1 ? 0 : 1;
        }
        const float noise = count ? sum / count : (shift_ & 1 ? 0.0f : 1.0f);
        value[3] = noiseLength_ ? noise * noiseEnvelope_.level() / 15.0f * 0.7f : 0;

        dmcClock_ += clock / kNesDmc[dmcRate_] / rate;
        for (; dmcClock_ >= 1; dmcClock_ -= 1) sampleBit();
        value[4] = dmcLevel_ / 127.0f;
    }

private:
    void quarter() {
        const bool half = (quarters_++ & 1) == 0;
        for (auto& p : pulse_) p.envelope.clock();
        noiseEnvelope_.clock();
        if (linearReload_) linear_ = linearValue_;
        else if (linear_) --linear_;
        if (!triangleControl_) linearReload_ = false;
        if (!half) return;
        for (int i = 0; i < 2; ++i) {
            NesPulse& p = pulse_[i];
            if (p.length && !p.envelope.loop) --p.length;
            if (!p.sweepCount && p.sweep && p.sweepShift && p.timer >= 8 && p.target(i == 0) <= 0x7FF)
                p.timer = std::max(0, p.target(i == 0));
            if (!p.sweepCount || p.reload) { p.sweepCount = p.sweepPeriod; p.reload = false; }
            else --p.sweepCount;
        }
        if (triangleLength_ && !triangleControl_) --triangleLength_;
        if (noiseLength_ && !noiseEnvelope_.loop) --noiseLength_;
    }

    void sampleBit() {
        if (!dmcBits_) {
            if (!dmcLeft_ && dmcLoop_) restartSample();
            if (!dmcLeft_) return;
            dmcByte_ = memory ? memory(dmcAddress_) : 0;
            dmcAddress_ = dmcAddress_ == 0xFFFF ? 0x8000 : dmcAddress_ + 1;
            --dmcLeft_;
            dmcBits_ = 8;
        }
        if (dmcByte_ & 1) { if (dmcLevel_ <= 125) dmcLevel_ += 2; }
        else if (dmcLevel_ >= 2) dmcLevel_ -= 2;
        dmcByte_ >>= 1;
        --dmcBits_;
    }
    void restartSample() {
        dmcAddress_ = uint16_t(0xC000 + dmcStart_ * 64);
        dmcLeft_ = dmcSize_ * 16 + 1;
    }

    NesPulse pulse_[2];
    int triangleTimer_ = 0, triangleLength_ = 0, linear_ = 0, linearValue_ = 0;
    bool triangleControl_ = false, linearReload_ = false, triangleEnabled_ = false;
    double trianglePhase_ = 0;  // in steps, of which there are 32
    NesEnvelope noiseEnvelope_;
    int noisePeriod_ = 0, noiseLength_ = 0;
    bool noiseShort_ = false, noiseEnabled_ = false;
    uint16_t shift_ = 1;
    double noiseClock_ = 0, dmcClock_ = 0, frame_ = 0;
    int dmcRate_ = 0, dmcLevel_ = 0, dmcBits_ = 0, dmcByte_ = 0, dmcStart_ = 0, dmcSize_ = 0, dmcLeft_ = 0;
    uint16_t dmcAddress_ = 0xC000;
    bool dmcLoop_ = false;
    int quarters_ = 0;
};

}  // namespace cw
