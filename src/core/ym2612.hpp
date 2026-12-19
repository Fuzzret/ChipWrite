// The Genesis FM chip: six channels of four operators, the last of which can
// play samples instead. Also the SN76489, its square-wave companion.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace cw {

class Ym2612 {
public:
    double clock = 7670453;

    void write(int port, uint8_t reg, uint8_t v) {
        if (reg < 0x30) {
            if (port) return;
            switch (reg) {
                case 0x22: lfoOn_ = v & 8; lfoRate_ = v & 7; if (!lfoOn_) lfo_ = 0; break;
                case 0x27: special_ = v & 0xC0; break;
                case 0x28: {
                    const int c = (v & 3) + (v & 4 ? 3 : 0);
                    if ((v & 3) != 3)
                        for (int i = 0; i < 4; ++i) key(channels_[c], i, v >> (4 + i) & 1);
                    break;
                }
                case 0x2A: sample_ = (int(v) - 128) * 64; break;
                case 0x2B: sampled_ = v & 0x80; break;
                default: break;
            }
            return;
        }
        const int low = reg & 3;
        if (low == 3) return;
        Channel& ch = channels_[low + port * 3];
        if (reg < 0xA0) {
            static constexpr int kOrder[4] = {0, 2, 1, 3};  // the registers hold them crossed over
            Operator& o = ch.op[kOrder[reg >> 2 & 3]];
            switch (reg >> 4) {
                case 3: o.detune = v >> 4 & 7; o.multiple = v & 15; break;
                case 4: o.level = v & 127; break;
                case 5: o.scale = v >> 6; o.attack = v & 31; break;
                case 6: o.tremolo = v & 128; o.decay = v & 31; break;
                case 7: o.fall = v & 31; break;
                case 8: o.sustain = v >> 4 == 15 ? 992 : (v >> 4) * 32; o.release = (v & 15) * 2 + 1; break;
                case 9: o.loop = v & 15; break;
                default: break;
            }
            return;
        }
        switch (reg & 0xFC) {
            case 0xA0: ch.pitch = {(high_ & 7) << 8 | v, high_ >> 3 & 7}; break;
            case 0xA4: high_ = v; break;
            case 0xA8: if (!port) own_[low] = {(ownHigh_ & 7) << 8 | v, ownHigh_ >> 3 & 7}; break;
            case 0xAC: if (!port) ownHigh_ = v; break;
            case 0xB0: ch.algorithm = v & 7; ch.feedback = v >> 3 & 7; break;
            case 0xB4: ch.left = v & 128; ch.right = v & 64; ch.ams = v >> 4 & 3; ch.pms = v & 7; break;
            default: break;
        }
    }

    // One output sample of the six channels, each about -1..1.
    void render(float* value, float* pan, int rate) {
        at_ += clock / 144 / rate;
        while (at_ >= 1) {
            at_ -= 1;
            last_ = now_;
            step();
        }
        for (int c = 0; c < 6; ++c) {
            const Channel& ch = channels_[c];
            value[c] = ch.left || ch.right ? float(last_[c] + (now_[c] - last_[c]) * at_) / 8192 : 0;
            pan[c] = ch.left == ch.right ? 0.5f : ch.left ? 0.0f : 1.0f;
        }
    }

private:
    struct Pitch { int number = 0, block = 0; };
    enum Stage { Attack, Decay, Sustain, Release };
    struct Operator {
        int detune = 0, multiple = 0, level = 127, scale = 0, attack = 0, decay = 0, fall = 0, sustain = 0, release = 1,
            loop = 0;
        bool tremolo = false, down = false, flipped = false;
        Stage stage = Release;
        int quiet = 1023;  // attenuation, 0 loudest
        uint32_t phase = 0;
        bool turned() const { return (loop & 8) && flipped != bool(loop & 4); }
    };
    struct Channel {
        std::array<Operator, 4> op;
        Pitch pitch;
        int algorithm = 0, feedback = 0, ams = 0, pms = 0, out1 = 0, out2 = 0;
        bool left = true, right = true;
    };
    struct Tables {
        std::array<int, 256> sine, power;
        Tables() {
            for (int i = 0; i < 256; ++i) {
                sine[size_t(i)] = int(std::lround(-std::log2(std::sin((2 * i + 1) * 3.14159265358979 / 1024)) * 256));
                power[size_t(i)] = int(std::lround(std::pow(2.0, 1 - (i + 1) / 256.0) * 1024));
            }
        }
    };
    static const Tables& tables() {
        static const Tables t;
        return t;
    }

    static int keyCode(const Pitch& p) {
        const int f = p.number >> 7, top = f >> 3 & 1, rest = f & 7;
        return p.block << 2 | top << 1 | int(top ? rest != 0 : rest == 7);
    }
    static int speedOf(const Operator& o, int rate, int code) {
        return rate ? std::min(63, rate * 2 + (code >> (3 - o.scale))) : 0;
    }
    static void key(Channel& ch, int index, bool down) {
        Operator& o = ch.op[size_t(index)];
        if (down && !o.down) {
            o.phase = 0;
            o.stage = Attack;
            o.flipped = false;
            if (speedOf(o, o.attack, keyCode(ch.pitch)) >= 62) o.quiet = 0, o.stage = Decay;
        } else if (!down && o.down) {
            if (o.turned()) o.quiet = (512 - o.quiet) & 1023;
            o.stage = Release;
        }
        o.down = down;
    }

    void envelope(Operator& o, int code) const {
        const int wanted = o.stage == Attack ? o.attack : o.stage == Decay ? o.decay : o.stage == Sustain ? o.fall : o.release;
        const int speed = speedOf(o, wanted, code);
        if (speed < 2) return;
        const int shift = speed < 48 ? 11 - (speed >> 2) : 0;
        if (count_ & ((1u << shift) - 1)) return;
        // How far to move in each of eight turns: four patterns, doubling above speed 48.
        static constexpr uint8_t kSlow[4][8] = {{0, 1, 0, 1, 0, 1, 0, 1}, {0, 1, 0, 1, 1, 1, 0, 1},
                                                {0, 1, 1, 1, 0, 1, 1, 1}, {0, 1, 1, 1, 1, 1, 1, 1}};
        static constexpr uint8_t kFast[4][8] = {{1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 2, 1, 1, 1, 2},
                                                {1, 2, 1, 2, 1, 2, 1, 2}, {1, 2, 2, 2, 1, 2, 2, 2}};
        const int turn = int(count_ >> shift & 7);
        int by = speed < 48 ? kSlow[speed & 3][turn] : speed < 60 ? kFast[speed & 3][turn] << ((speed >> 2) - 12) : 8;
        if (o.stage == Attack) {
            if (by) o.quiet += (~o.quiet * by) >> 4;
            if (o.quiet <= 0) o.quiet = 0, o.stage = Decay;
            return;
        }
        if (o.loop & 8) by = o.quiet < 512 ? by * 4 : 0;
        o.quiet = std::min(1023, o.quiet + by);
        if (o.stage == Decay && o.quiet >= o.sustain) o.stage = Sustain;
        if (!(o.loop & 8) || o.quiet < 512 || o.stage == Release) return;
        // The envelope that repeats: holds at the end, or starts over.
        if (o.loop & 1) {
            if (o.loop & 2 && !o.flipped) o.flipped = true;
            if (!o.turned()) o.quiet = 1023;
            return;
        }
        if (o.loop & 2) o.flipped = !o.flipped;
        else o.phase = 0;
        const bool instant = speedOf(o, o.attack, code) >= 62;
        o.stage = instant ? Decay : Attack;
        o.quiet = instant ? 0 : 511;
    }

    static int wave(const Operator& o, int shift, int dim) {
        int quiet = o.turned() && o.stage != Release ? (512 - o.quiet) & 1023 : o.quiet;
        quiet = std::min(1023, quiet + o.level * 8 + (o.tremolo ? dim : 0));
        const int at = (int(o.phase >> 10) + shift) & 1023;
        const int total = tables().sine[size_t((at & 256 ? ~at : at) & 255)] + quiet * 4;
        if (total >= 13 * 256) return 0;
        const int out = tables().power[size_t(total & 255)] * 4 >> (total >> 8);
        return at & 512 ? -out : out;
    }

    void step() {
        if (lfoOn_) {
            static constexpr int kEvery[8] = {108, 77, 71, 67, 62, 44, 8, 5};
            if (++lfoCount_ >= kEvery[lfoRate_]) lfoCount_ = 0, lfo_ = (lfo_ + 1) & 127;
        }
        if (++third_ == 3) third_ = 0, ++count_;
        for (int c = 0; c < 6; ++c) {
            Channel& ch = channels_[size_t(c)];
            static constexpr int kDim[4] = {8, 3, 1, 0};
            const int dim = lfoOn_ ? (lfo_ < 64 ? lfo_ * 2 : (127 - lfo_) * 2) >> kDim[ch.ams] : 0;
            double bend = 1;
            if (lfoOn_ && ch.pms) {
                static constexpr double kCents[8] = {0, 3.4, 6.7, 10, 14, 20, 40, 80};
                bend = 1 + kCents[ch.pms] / 1200 * 0.6931 * std::sin(lfo_ * 6.283185307 / 128);
            }
            for (int i = 0; i < 4; ++i) {
                Operator& o = ch.op[size_t(i)];
                static constexpr int kOwn[3] = {1, 2, 0};
                const Pitch& p = special_ && c == 2 && i < 3 ? own_[size_t(kOwn[i])] : ch.pitch;
                const int code = keyCode(p);
                if (third_ == 0) envelope(o, code);
                static constexpr uint8_t kDetune[4][32] = {
                    {},
                    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
                    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
                    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22}};
                const int off = kDetune[o.detune & 3][code];
                int by = int(double(p.number << p.block >> 1) * bend) + (o.detune & 4 ? -off : off);
                by = o.multiple ? by * o.multiple : by / 2;
                o.phase = (o.phase + uint32_t(by)) & 0xFFFFF;
            }
            auto op = [&](size_t i, int from) { return wave(ch.op[i], from, dim); };
            const int a = op(0, ch.feedback ? (ch.out1 + ch.out2) >> (10 - ch.feedback) : 0);
            ch.out2 = ch.out1;
            ch.out1 = a;
            int out = 0;
            switch (ch.algorithm) {
                case 0: out = op(3, op(2, op(1, a >> 1) >> 1) >> 1); break;
                case 1: out = op(3, op(2, (a + op(1, 0)) >> 1) >> 1); break;
                case 2: out = op(3, (a + op(2, op(1, 0) >> 1)) >> 1); break;
                case 3: out = op(3, (op(1, a >> 1) + op(2, 0)) >> 1); break;
                case 4: out = op(1, a >> 1) + op(3, op(2, 0) >> 1); break;
                case 5: out = op(1, a >> 1) + op(2, a >> 1) + op(3, a >> 1); break;
                case 6: out = op(1, a >> 1) + op(2, 0) + op(3, 0); break;
                default: out = a + op(1, 0) + op(2, 0) + op(3, 0); break;
            }
            now_[size_t(c)] = c == 5 && sampled_ ? sample_ : std::clamp(out, -8191, 8191);
        }
    }

    std::array<Channel, 6> channels_;
    std::array<Pitch, 3> own_;
    std::array<int, 6> now_{}, last_{};
    int high_ = 0, ownHigh_ = 0, sample_ = 0, lfoRate_ = 0, lfoCount_ = 0, lfo_ = 0, third_ = 0;
    uint32_t count_ = 0;
    bool special_ = false, sampled_ = false, lfoOn_ = false;
    double at_ = 0;
};

class Sn76489 {
public:
    double clock = 3579545;

    void write(uint8_t v) {
        if (v & 128) chosen_ = v >> 4 & 7;
        const size_t c = size_t(chosen_ >> 1);
        if (chosen_ & 1) {
            quiet_[c] = v & 15;
        } else if (c == 3) {
            noise_ = v & 7;
            shift_ = 0x8000;
        } else if (v & 128) {
            period_[c] = (period_[c] & 0x3F0) | (v & 15);
        } else {
            period_[c] = (period_[c] & 15) | (v & 63) << 4;
        }
    }
    void stereo(uint8_t v) { sides_ = v; }  // Game Gear

    void render(float* value, float* pan, int rate) {
        at_ += clock / 16 / rate;
        const int steps = int(at_);
        at_ -= steps;
        std::array<int, 4> high{};
        for (int s = 0; s < steps; ++s) {
            for (size_t c = 0; c < 3; ++c) {
                if (--count_[c] <= 0) count_[c] = std::max(period_[c], 1), up_[c] = !up_[c];
                high[c] += period_[c] <= 1 || up_[c];  // the shortest periods hold still
            }
            if (--count_[3] <= 0) {
                count_[3] = (noise_ & 3) == 3 ? std::max(period_[2], 1) : 16 << (noise_ & 3);
                up_[3] = !up_[3];
                if (up_[3]) shift_ = shift_ >> 1 | (noise_ & 4 ? (shift_ ^ shift_ >> 3) & 1 : shift_ & 1) << 15;
            }
            high[3] += shift_ & 1;
        }
        for (size_t c = 0; c < 4; ++c) {
            if (steps) held_[c] = float(high[c]) / float(steps);
            const bool left = sides_ >> (4 + c) & 1, right = sides_ >> c & 1;
            value[c] = quiet_[c] == 15 || !(left || right) ? 0 : held_[c] * std::pow(10.0f, float(quiet_[c]) * -0.1f);
            pan[c] = left == right ? 0.5f : left ? 0.0f : 1.0f;
        }
    }

private:
    std::array<int, 4> period_{}, quiet_{15, 15, 15, 15}, count_{};
    std::array<bool, 4> up_{};
    std::array<float, 4> held_{};
    int chosen_ = 0, noise_ = 0, shift_ = 0x8000, sides_ = 255;
    double at_ = 0;
};

}  // namespace cw
