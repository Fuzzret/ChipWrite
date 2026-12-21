// Sound chips that some NES and Famicom cartridges added. Levels are relative
// to one of the console's own pulse channels at full volume.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "ay8910.hpp"
#include "nesapu.hpp"

namespace cw {

// Konami: two pulses with eight widths, and a saw.
class Vrc6 {
public:
    void write(uint16_t at, uint8_t v) {
        if (at == 0x9003) {
            control_ = v;
            return;
        }
        const int voice = (at >> 12) - 9, reg = at & 0xFFF;
        if (voice >= 0 && voice < 3 && reg < 3) regs_[voice][reg] = v;
    }
    void render(float* value, double cycles) {
        const int faster = control_ & 4 ? 8 : control_ & 2 ? 4 : 0;
        for (int i = 0; i < 3; ++i) {
            const auto& r = regs_[i];
            value[i] = 0;
            if (!(r[2] & 0x80)) { phase_[i] = 0; continue; }
            const int period = (r[1] | (r[2] & 15) << 8) >> faster;
            const double by = control_ & 1 ? 0 : cycles / ((i < 2 ? 16.0 : 14.0) * (period + 1));
            phase_[i] += by;
            phase_[i] -= std::floor(phase_[i]);
            if (i < 2) {
                const float high = r[0] & 0x80 ? 1.0f : highPart(phase_[i], by, (((r[0] >> 4) & 7) + 1) / 16.0);
                value[i] = high * (r[0] & 15) / 15.0f;
            } else {
                auto height = [&r](int step) { return float(((r[0] & 63) * ((step % 7 + 7) % 7) & 255) >> 3) / 15.0f; };
                value[i] = stairAverage(height, (phase_[i] - by) * 7, phase_[i] * 7);
            }
        }
    }

private:
    std::array<std::array<uint8_t, 3>, 3> regs_{};
    std::array<double, 3> phase_{};
    int control_ = 0;
};

// Famicom Disk System: one 64-step wave, bent by a second, hidden one.
class FdsSound {
public:
    uint8_t read(uint16_t at) const {
        if (at < 0x4080) return uint8_t(wave_[at & 63] | 0x40);
        if (at == 0x4090) return uint8_t(volume_.gain | 0x40);
        if (at == 0x4092) return uint8_t(bend_.gain | 0x40);
        return 0x40;
    }
    void write(uint16_t at, uint8_t v) {
        if (at < 0x4080) {
            if (hold_) wave_[at & 63] = v & 63;
            return;
        }
        switch (at) {
            case 0x4080: volume_.write(v); break;
            case 0x4082: pitch_ = (pitch_ & 0xF00) | v; break;
            case 0x4083:
                pitch_ = (pitch_ & 0xFF) | (v & 15) << 8;
                stopped_ = v & 0x80;
                frozen_ = v & 0x40;
                if (stopped_) phase_ = 0;
                break;
            case 0x4084: bend_.write(v); break;
            case 0x4085: bias_ = v & 0x40 ? (v & 127) - 128 : v & 127; break;
            case 0x4086: bendPitch_ = (bendPitch_ & 0xF00) | v; break;
            case 0x4087:
                bendPitch_ = (bendPitch_ & 0xFF) | (v & 15) << 8;
                bendStopped_ = v & 0x80;
                if (bendStopped_) bendPhase_ = std::floor(bendPhase_);
                break;
            case 0x4088:
                if (bendStopped_) {  // fills two steps and moves on
                    const int step = int(bendPhase_) & 62;
                    table_[step] = table_[step + 1] = v & 7;
                    bendPhase_ = (step + 2) & 63;
                }
                break;
            case 0x4089: hold_ = v & 0x80; loud_ = v & 3; break;
            case 0x408A: speed_ = v; break;
            default: break;
        }
    }
    void render(float* value, double cycles) {
        if (!frozen_ && !stopped_ && speed_) {
            volume_.run(cycles, speed_);
            bend_.run(cycles, speed_);
        }
        if (!bendStopped_ && bendPitch_) {
            const int before = int(bendPhase_);
            bendPhase_ += cycles * bendPitch_ / 65536;
            for (int i = before; i < int(bendPhase_); ++i) {
                static constexpr int kMoves[8] = {0, 1, 2, 4, 0, -4, -2, -1};
                const int move = table_[i & 63];
                bias_ = move == 4 ? 0 : bias_ + kMoves[move];
                if (bias_ > 63) bias_ -= 128;
                if (bias_ < -64) bias_ += 128;
            }
            bendPhase_ = std::fmod(bendPhase_, 64.0);
        }
        if (!stopped_ && !hold_) phase_ = std::fmod(phase_ + cycles * bent() / 65536, 64.0);
        static constexpr float kLoud[4] = {1, 2 / 3.0f, 0.5f, 0.4f};
        const float target = wave_[int(phase_) & 63] / 63.0f * float(std::min(volume_.gain, 32)) / 32 * kLoud[loud_] * 2.0f;
        low_ += (target - low_) * 0.25f;  // the disk adapter muffles it
        value[0] = low_;
    }

private:
    struct Envelope {
        int gain = 0, speed = 0;
        bool fixed = true, up = false;
        double clock = 0;
        void write(uint8_t v) {
            fixed = v & 0x80;
            up = v & 0x40;
            speed = v & 63;
            clock = 0;
            if (fixed) gain = speed;
        }
        void run(double cycles, int master) {
            if (fixed) return;
            for (clock += cycles / (8.0 * (speed + 1) * master); clock >= 1; clock -= 1) {
                if (up && gain < 32) ++gain;
                if (!up && gain > 0) --gain;
            }
        }
    };
    double bent() const {  // the chip's own rounding
        int t = bias_ * bend_.gain;
        const int rest = t & 15;
        t >>= 4;
        if (rest && !(t & 0x80)) t += bias_ < 0 ? -1 : 2;
        while (t >= 192) t -= 256;
        while (t < -64) t += 256;
        return std::max(0.0, pitch_ + pitch_ * t / 64.0);
    }
    std::array<uint8_t, 64> wave_{}, table_{};
    Envelope volume_, bend_;
    int pitch_ = 0, bendPitch_ = 0, bias_ = 0, loud_ = 0, speed_ = 0xE8;
    bool hold_ = false, stopped_ = true, frozen_ = false, bendStopped_ = true;
    double phase_ = 0, bendPhase_ = 0;
    float low_ = 0;
};

// Nintendo's MMC5: two more pulses and raw samples, plus a multiplier.
class Mmc5Sound {
public:
    uint8_t read(uint16_t at) const {
        if (at == 0x5205) return uint8_t(a_ * b_);
        if (at == 0x5206) return uint8_t(a_ * b_ >> 8);
        if (at == 0x5015) return uint8_t((pulse_[0].length > 0) | (pulse_[1].length > 0) << 1);
        return at >= 0x5C00 && at < 0x5FF6 ? ram_[at - 0x5C00] : 0;
    }
    void write(uint16_t at, uint8_t v) {
        if (at >= 0x5C00) { ram_[at & 0x3FF] = v; return; }
        if (at == 0x5205) a_ = v;
        if (at == 0x5206) b_ = v;
        if (at == 0x5011 && v) raw_ = v;
        if (at == 0x5015)
            for (int i = 0; i < 2; ++i) {
                pulse_[i].enabled = v >> i & 1;
                if (!pulse_[i].enabled) pulse_[i].length = 0;
            }
        if (at >= 0x5008) return;
        NesPulse& p = pulse_[(at >> 2) & 1];
        switch (at & 3) {
            case 0: p.duty = v >> 6; p.envelope.write(v); break;
            case 2: p.timer = (p.timer & 0x700) | v; break;
            case 3:
                p.timer = (p.timer & 0xFF) | (v & 7) << 8;
                if (p.enabled) p.length = kNesLengths[v >> 3];
                p.envelope.start = true;
                p.phase = 0;
                break;
            default: break;
        }
    }
    void render(float* value, double cycles, int rate) {
        for (frame_ += 240.0 / rate; frame_ >= 1; frame_ -= 1)
            for (auto& p : pulse_) {
                p.envelope.clock();
                if (p.length && !p.envelope.loop) --p.length;
            }
        for (int i = 0; i < 2; ++i) {
            NesPulse& p = pulse_[i];
            static constexpr double kDuty[4] = {0.125, 0.25, 0.5, 0.75};
            const double by = cycles / (16.0 * (p.timer + 1));
            p.phase += by;
            p.phase -= std::floor(p.phase);
            value[i] = !p.length ? 0 : highPart(p.phase, by, kDuty[p.duty]) * p.envelope.level() / 15.0f;
        }
        value[2] = raw_ / 127.0f;
    }

private:
    NesPulse pulse_[2];
    std::array<uint8_t, 1024> ram_{};
    int a_ = 0, b_ = 0, raw_ = 0;
    double frame_ = 0;
};

// Namco: up to eight voices playing 4-bit waves out of the chip's own memory.
class N163Sound {
public:
    uint8_t address = 0;  // bit 7: move on after each access

    uint8_t read() {
        const uint8_t v = ram_[address & 127];
        advance();
        return v;
    }
    void write(uint8_t v) {
        ram_[address & 127] = v;
        advance();
    }
    void render(float* value, double cycles) {
        const int voices = ((ram_[127] >> 4) & 7) + 1;
        clock_ += cycles / 15;
        for (; clock_ >= 1; clock_ -= 1) {  // one voice at a time, in turn
            turn_ = (turn_ + 1) % voices;
            uint8_t* r = &ram_[0x78 - turn_ * 8];
            const uint32_t step = r[0] | r[2] << 8 | uint32_t(r[4] & 3) << 16;
            const uint32_t length = uint32_t(256 - (r[4] & 0xFC)) << 16;
            const uint32_t phase = (uint32_t(r[1] | r[3] << 8 | r[5] << 16) + step) % length;
            r[1] = uint8_t(phase);
            r[3] = uint8_t(phase >> 8);
            r[5] = uint8_t(phase >> 16);
            const uint8_t at = uint8_t((phase >> 16) + r[6]);
            const int nibble = at & 1 ? ram_[at >> 1] >> 4 : ram_[at >> 1] & 15;
            held_[turn_] = float((nibble - 8) * (r[7] & 15)) / 120.0f;
        }
        for (int i = 0; i < 8; ++i) value[i] = i < voices ? held_[i] * 1.5f / float(std::max(1, voices / 2)) : 0.0f;
    }

private:
    void advance() {
        if (address & 0x80) address = uint8_t(0x80 | ((address + 1) & 127));
    }
    std::array<uint8_t, 128> ram_{};
    std::array<float, 8> held_{};
    double clock_ = 0;
    int turn_ = 0;
};

}  // namespace cw
