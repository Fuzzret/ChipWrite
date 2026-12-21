// Konami's VRC7, the FM chip of one Famicom cartridge: six channels of two
// operators, with fifteen built-in instruments and one the song can define.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace cw {

class Vrc7 {
public:
    static constexpr double kRate = 3579545.0 / 72;  // samples a second inside the chip

    void select(uint8_t reg) { chosen_ = reg & 63; }
    void write(uint8_t v) {
        regs_[chosen_] = v;
        const int c = chosen_ & 15;
        if (chosen_ >= 0x20 && chosen_ < 0x26) {
            Channel& ch = channels_[size_t(c)];
            const bool down = v & 16;
            if (down && !ch.down) ch.op[0].stage = ch.op[1].stage = Damp;
            if (!down && ch.down) ch.op[1].stage = Release;  // the modulator is not let go
            ch.down = down;
        }
    }

    void render(float* value, double samples) {  // one output sample, `samples` of the chip's own
        for (at_ += samples; at_ >= 1; at_ -= 1) {
            last_ = now_;
            step();
        }
        for (size_t c = 0; c < 6; ++c) value[c] = last_[c] + (now_[c] - last_[c]) * float(at_);
    }

private:
    enum Stage { Damp, Attack, Decay, Sustain, Release };
    static constexpr int kQuiet = 127, kNearlyQuiet = 124;  // attenuation, in steps of 0.375 dB
    struct Operator {
        Stage stage = Release;
        int quiet = kQuiet;
        uint32_t phase = 0;  // 19 bits
        float out = 0, before = 0;
    };
    struct Channel {
        std::array<Operator, 2> op;  // the modulator, then the carrier
        bool down = false;
    };

    void step() {
        ++count_;
        // Tremolo swings over 4.8 dB, 3.7 times a second; vibrato takes eight steps.
        const int swing = int(count_ / 64 % 210) / 8;
        const float tremolo = float(swing <= 13 ? swing : 26 - swing);
        const int bend = int(count_ >> 10 & 7);
        for (size_t c = 0; c < 6; ++c) channel(c, tremolo, bend);
    }

    void channel(size_t c, float tremolo, int bend) {
        // From dumps of the chip: two bytes each of flags and multiple, level and wave, attack and decay, sustain and release.
        static constexpr uint8_t kBuiltIn[15][8] = {
            {0x03, 0x21, 0x05, 0x06, 0xE8, 0x81, 0x42, 0x27}, {0x13, 0x41, 0x14, 0x0D, 0xD8, 0xF6, 0x23, 0x12},
            {0x11, 0x11, 0x08, 0x08, 0xFA, 0xB2, 0x20, 0x12}, {0x31, 0x61, 0x0C, 0x07, 0xA8, 0x64, 0x61, 0x27},
            {0x32, 0x21, 0x1E, 0x06, 0xE1, 0x76, 0x01, 0x28}, {0x02, 0x01, 0x06, 0x00, 0xA3, 0xE2, 0xF4, 0xF4},
            {0x21, 0x61, 0x1D, 0x07, 0x82, 0x81, 0x11, 0x07}, {0x23, 0x21, 0x22, 0x17, 0xA2, 0x72, 0x01, 0x17},
            {0x35, 0x11, 0x25, 0x00, 0x40, 0x73, 0x72, 0x01}, {0xB5, 0x01, 0x0F, 0x0F, 0xA8, 0xA5, 0x51, 0x02},
            {0x17, 0xC1, 0x24, 0x07, 0xF8, 0xF8, 0x22, 0x12}, {0x71, 0x23, 0x11, 0x06, 0x65, 0x74, 0x18, 0x16},
            {0x01, 0x02, 0xD3, 0x05, 0xC9, 0x95, 0x03, 0x02}, {0x61, 0x63, 0x0C, 0x00, 0x94, 0xC0, 0x33, 0xF6},
            {0x21, 0x72, 0x0D, 0x00, 0xC1, 0xD5, 0x56, 0x06}};
        Channel& ch = channels_[c];
        const int high = regs_[0x20 + c], number = regs_[0x10 + c] | (high & 1) << 8, block = high >> 1 & 7;
        const int instrument = regs_[0x30 + c] >> 4;
        const uint8_t* patch = instrument ? kBuiltIn[instrument - 1] : regs_.data();

        for (size_t i = 0; i < 2; ++i) {
            Operator& o = ch.op[i];
            const uint8_t flags = patch[i];
            envelope(ch, i, patch, (flags & 16) ? block << 1 | number >> 8 : block >> 1, high & 32);
            // How far the frequency moves with vibrato depends on its top three bits.
            static constexpr int kWay[8] = {0, 1, 2, 1, 0, -1, -2, -1};
            const int top = number >> 6, way = kWay[bend];
            const int by = !(flags & 64) ? 0 : std::abs(way) == 2 ? (way > 0 ? top : -top) : way * (top >> 1);
            static constexpr int kMultiple[16] = {1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30};
            o.phase = (o.phase + (uint32_t((number * 2 + by) * kMultiple[flags & 15]) << block >> 2)) & 0x7FFFF;
        }
        const int feedback = patch[3] & 7;
        Operator &mod = ch.op[0], &carrier = ch.op[1];
        const float own = feedback ? (mod.out + mod.before) * 4 / float(1 << (9 - feedback)) : 0;
        mod.before = mod.out;
        const float modLevel = (patch[2] & 63) * 0.75f + scaling(patch[2] >> 6, number, block) + ((patch[0] & 128) ? tremolo * 0.375f : 0);
        mod.out = wave(mod, own, modLevel, patch[3] & 8);
        const float level = (regs_[0x30 + c] & 15) * 3.0f + scaling(patch[3] >> 6, number, block) + ((patch[1] & 128) ? tremolo * 0.375f : 0);
        carrier.out = wave(carrier, mod.out * 4, level, patch[3] & 16);
        now_[c] = carrier.out;
    }

    // High notes are quieter by 1.5, 3 or 6 dB an octave.
    static float scaling(int kind, int number, int block) {
        static constexpr float kBase[16] = {0, 9, 12, 13.875f, 15, 16.125f, 16.875f, 17.625f,
                                            18, 18.75f, 19.125f, 19.5f, 19.875f, 20.25f, 20.625f, 21};
        const float over = kBase[number >> 5] - 3.0f * float(7 - block);
        return kind && over > 0 ? over * 2 / float(1 << (3 - kind)) : 0;
    }

    static float wave(const Operator& o, float shift, float quieter, bool half) {  // the shift is in cycles
        if (o.quiet >= kNearlyQuiet + 1) return 0;
        const float decibels = o.quiet * 0.375f + quieter;
        if (decibels >= 47.6f) return 0;
        const float s = std::sin(6.2831853f * (float(o.phase) / 524288 + shift));
        return half && s < 0 ? 0 : s * std::exp2(decibels * -0.16609640f);
    }

    void envelope(Channel& ch, size_t which, const uint8_t* patch, int scale, bool sustained) {
        Operator& o = ch.op[which];
        const bool holds = patch[which] & 32, played = which == 1 || ch.down;
        const int attack = patch[4 + which] >> 4, decay = patch[4 + which] & 15;
        const int floor = patch[6 + which] >> 4, release = patch[6 + which] & 15;
        int rate = 0;
        if (played) switch (o.stage) {
            case Damp: rate = 12; break;
            case Attack: rate = attack; break;
            case Decay: rate = decay; break;
            case Sustain: rate = holds ? 0 : release; break;
            case Release: rate = sustained ? 5 : holds ? release : 7; break;
        }
        const int speed = rate ? std::min(15, rate + (scale >> 2)) : 0;
        const int shift = o.stage == Attack ? (speed < 12 ? 13 - speed : 0) : std::max(0, 13 - speed);
        const uint32_t mask = (1u << shift) - 1;
        // Which of eight turns move the envelope, for each quarter of a rate.
        static constexpr uint8_t kTurns[4] = {0b10101010, 0b10111010, 0b11101110, 0b11111110};
        auto turn = [&](uint32_t i) { return int(kTurns[scale & 3] >> (i & 7) & 1); };

        if (o.stage == Attack) {
            if (speed && !(count_ & mask & ~3u)) {
                const int by = speed >= 15 ? 0 : speed >= 12 ? 16 - speed - turn((count_ & 12) >> 1) : turn(count_ >> shift) ? 4 : 0;
                if (by) o.quiet = std::max(0, o.quiet - (o.quiet >> by) - 1);
            }
            if (!o.quiet) o.stage = Decay;
            return;
        }
        const bool due = speed && !(count_ & mask);
        if (due && !(o.stage == Decay && o.quiet >> 3 == floor)) {
            const int by = speed == 15 ? 2 : speed == 14 ? turn((count_ & 12) >> 1) + 1
                           : speed == 13 ? turn((count_ & 12) >> 1 | (count_ & 1)) : turn(count_ >> shift);
            o.quiet = std::min(kQuiet, o.quiet + by);
        }
        if (o.stage == Decay && o.quiet >> 3 == floor) o.stage = Sustain;
        if (o.stage == Damp && o.quiet >= kNearlyQuiet) {  // the last note has gone, so this one can begin
            const bool instant = attack + (scale >> 2) >= 15;
            o.stage = instant ? Decay : Attack;
            if (instant) o.quiet = 0;
            if (which == 1) ch.op[0].phase = ch.op[1].phase = 0;
        }
    }

    std::array<uint8_t, 64> regs_{};
    std::array<Channel, 6> channels_;
    std::array<float, 6> now_{}, last_{};
    uint32_t count_ = 0;
    int chosen_ = 0;
    double at_ = 0;
};

}  // namespace cw
