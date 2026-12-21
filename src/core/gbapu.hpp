// The Game Boy's four sound channels.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "nesapu.hpp"

namespace cw {

struct GbChannel {
    bool on = false, lengthOn = false;
    int length = 0, volume = 0, envelopeCount = 0, frequency = 0;
    double phase = 0;
};

class GbApu {
public:
    GbApu() {  // what the console's own start-up leaves behind
        io_[0x24] = 0x77;
        io_[0x25] = 0xF3;
        io_[0x26] = 0x80;
    }

    uint8_t read(uint8_t at) const {  // an address from 0xFF00
        if (at != 0x26) return io_[at];
        uint8_t v = uint8_t((io_[at] & 0x80) | 0x70);
        for (int c = 0; c < 4; ++c) v |= uint8_t(channel_[c].on << c);
        return v;
    }
    void write(uint8_t at, uint8_t v) {
        io_[at] = v;
        switch (at) {
            case 0x11: channel_[0].length = 64 - (v & 63); break;
            case 0x16: channel_[1].length = 64 - (v & 63); break;
            case 0x1B: channel_[2].length = 256 - v; break;
            case 0x20: channel_[3].length = 64 - (v & 63); break;
            case 0x12: if (!(v & 0xF8)) channel_[0].on = false; break;
            case 0x17: if (!(v & 0xF8)) channel_[1].on = false; break;
            case 0x1A: if (!(v & 0x80)) channel_[2].on = false; break;
            case 0x21: if (!(v & 0xF8)) channel_[3].on = false; break;
            case 0x13: case 0x18: case 0x1D: {
                GbChannel& ch = channel_[at == 0x13 ? 0 : at == 0x18 ? 1 : 2];
                ch.frequency = (ch.frequency & 0x700) | v;
                break;
            }
            case 0x14: case 0x19: case 0x1E: case 0x23: {
                const int c = at == 0x14 ? 0 : at == 0x19 ? 1 : at == 0x1E ? 2 : 3;
                channel_[c].lengthOn = v & 0x40;
                if (c < 3) channel_[c].frequency = (channel_[c].frequency & 0xFF) | (v & 7) << 8;
                if (v & 0x80) trigger(c);
                break;
            }
            case 0x26:
                if (!(v & 0x80))
                    for (auto& ch : channel_) ch.on = false;
                break;
            default: break;
        }
    }

    void render(float* value, float* pan, int rate) {  // one output sample
        sequencer_ += 512.0 / rate;
        while (sequencer_ >= 1) {
            sequencer_ -= 1;
            clockSequencer();
        }
        for (int c = 0; c < 4; ++c) {
            GbChannel& ch = channel_[c];
            const bool left = io_[0x25] & (0x10 << c), right = io_[0x25] & (1 << c);
            pan[c] = left == right ? 0.5f : left ? 0.0f : 1.0f;
            value[c] = 0;
            if (!ch.on || (!left && !right) || !(io_[0x26] & 0x80)) continue;
            if (c < 2) {
                static const double kDuty[4] = {0.125, 0.25, 0.5, 0.75};
                const double by = 131072.0 / (2048 - ch.frequency) / rate;
                ch.phase += by;
                ch.phase -= std::floor(ch.phase);
                value[c] = highPart(ch.phase, by, kDuty[io_[c ? 0x16 : 0x11] >> 6]) * ch.volume / 15.0f;
            } else if (c == 2) {
                const double by = 65536.0 / (2048 - ch.frequency) / rate;
                ch.phase += by;
                ch.phase -= std::floor(ch.phase);
                const int level = (io_[0x1C] >> 5) & 3;
                auto height = [&](int step) {
                    step &= 31;
                    const int nibble = step & 1 ? io_[0x30 + step / 2] & 15 : io_[0x30 + step / 2] >> 4;
                    return (nibble >> (level - 1)) / 15.0f;
                };
                value[c] = level ? stairAverage(height, (ch.phase - by) * 32, ch.phase * 32) : 0;
            } else {
                const int divisor = io_[0x22] & 7, shift = io_[0x22] >> 4;
                if (shift < 14) ch.phase += 524288.0 / (divisor ? divisor : 0.5) / double(2 << shift) / rate;
                float sum = 0;
                int count = 0;
                for (; ch.phase >= 1; ch.phase -= 1, ++count) {
                    const int bit = (noise_ ^ (noise_ >> 1)) & 1;
                    noise_ = uint16_t(noise_ >> 1 | bit << 14);
                    if (io_[0x22] & 8) noise_ = uint16_t((noise_ & ~0x40) | bit << 6);
                    sum += noise_ & 1 ? 0 : 1;
                }
                const float out = count ? sum / count : (noise_ & 1 ? 0.0f : 1.0f);
                value[c] = out * ch.volume / 15.0f * 0.7f;
            }
        }
    }

private:
    void clockSequencer() {
        const int step = sequence_++ & 7;
        if (!(step & 1))
            for (auto& ch : channel_)
                if (ch.lengthOn && ch.length && !--ch.length) ch.on = false;
        if (step == 2 || step == 6) sweep();
        if (step != 7) return;
        static const int kEnvelope[] = {0x12, 0x17, -1, 0x21};
        for (int c = 0; c < 4; ++c) {
            if (kEnvelope[c] < 0) continue;
            const uint8_t v = io_[kEnvelope[c]];
            GbChannel& ch = channel_[c];
            if (!(v & 7) || ++ch.envelopeCount < (v & 7)) continue;
            ch.envelopeCount = 0;
            ch.volume = std::clamp(ch.volume + (v & 8 ? 1 : -1), 0, 15);
        }
    }
    void sweep() {
        const uint8_t v = io_[0x10];
        const int period = (v >> 4) & 7, shift = v & 7;
        GbChannel& ch = channel_[0];
        if (!ch.on || !period || ++sweepCount_ < period) return;
        sweepCount_ = 0;
        const int next = ch.frequency + (v & 8 ? -1 : 1) * (ch.frequency >> shift);
        if (next > 2047) ch.on = false;
        else if (shift && next >= 0) ch.frequency = next;
    }
    void trigger(int c) {
        GbChannel& ch = channel_[c];
        ch.on = c == 2 ? (io_[0x1A] & 0x80) != 0 : (io_[c == 0 ? 0x12 : c == 1 ? 0x17 : 0x21] & 0xF8) != 0;
        if (!ch.length) ch.length = c == 2 ? 256 : 64;
        if (c != 2) ch.volume = io_[c == 0 ? 0x12 : c == 1 ? 0x17 : 0x21] >> 4;
        ch.envelopeCount = 0;
        if (c == 0) sweepCount_ = 0;
        if (c == 2) ch.phase = 0;
        if (c == 3) noise_ = 0x7FFF;
    }

    std::array<uint8_t, 0x80> io_{};
    GbChannel channel_[4];
    double sequencer_ = 0;
    int sequence_ = 0, sweepCount_ = 0;
    uint16_t noise_ = 0x7FFF;
};

}  // namespace cw
