// SPC: a snapshot of the Super Nintendo's sound unit. Runs its SPC700 processor
// and imitates the S-DSP: eight sample voices with envelopes, and the echo.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "chiptune.hpp"

namespace cw {
namespace {

constexpr int kOwnRate = 32000, kCyclesPerSample = 32;
constexpr size_t kRam = 65536;

struct Snapshot {
    std::vector<uint8_t> ram;
    std::array<uint8_t, 128> dsp{};
    uint16_t pc = 0;
    uint8_t a = 0, x = 0, y = 0, flags = 0, stack = 0;
};

int clamp16(int v) { return std::clamp(v, -32768, 32767); }

// The sound chip. It shares the 64 KB of memory with the processor.
class Dsp {
public:
    Dsp(std::vector<uint8_t>& ram, const std::array<uint8_t, 128>& regs) : ram_(ram), regs_(regs), keyOn_(regs[0x4C]) {}

    uint8_t read(int at) const { return regs_[size_t(at & 127)]; }
    void write(int at, uint8_t v) {
        if (at & 128) return;
        if (at == 0x4C) keyOn_ |= v;
        regs_[size_t(at)] = at == 0x7C ? 0 : v;
    }

    // One sample at 32 kHz: left and right of each voice, then of the echo.
    void step(std::array<float, 18>& out) {
        const int flags = regs_[0x6C];
        ++count_;
        if (due(flags & 31)) noise_ = noise_ >> 1 | ((noise_ << 14 ^ noise_ << 13) & 0x4000);
        const int starts = keyOn_ & ~regs_[0x5C];
        keyOn_ = 0;
        int echoIn[2] = {}, before = 0;
        const float master[2] = {vol(0x0C), vol(0x1C)};
        const bool silent = flags & 0xC0;
        for (int i = 0; i < 8; ++i) {
            Voice& v = voices_[size_t(i)];
            const size_t r = size_t(i) * 16;
            const int bit = 1 << i;
            if (starts & bit) start(v, i);
            if (flags & 128) v.stage = Release, v.level = 0;
            else if (regs_[0x5C] & bit) v.stage = Release;
            int pitch = regs_[r + 2] | (regs_[r + 3] & 63) << 8;
            if (i && regs_[0x2D] & bit) pitch = std::clamp(pitch + ((before >> 5) * pitch >> 10), 0, 0x3FFF);
            int sound = 0;
            if (v.on) {
                sound = regs_[0x3D] & bit ? int16_t(noise_ * 2) : between(v);
                envelope(v, r);
                sound = sound * v.level >> 11;
                v.at += pitch;
                while (v.at >= 0x1000 && v.on) v.at -= 0x1000, advance(v, i);
            }
            before = sound;
            regs_[r + 8] = uint8_t(v.level >> 4);
            regs_[r + 9] = uint8_t(sound >> 8);
            for (size_t side = 0; side < 2; ++side) {
                const int volume = int8_t(regs_[r + side]);
                if (regs_[0x4D] & bit) echoIn[side] += sound * volume >> 7;
                out[size_t(i) * 2 + side] = silent ? 0 : float(sound) * float(volume) / 128 / 32768 * master[side];
            }
        }
        echo(echoIn, out, silent, !(flags & 32));
    }

private:
    enum Stage { Attack, Decay, Sustain, Release };
    struct Voice {
        bool on = false;
        Stage stage = Release;
        int level = 0, at = 0, block = 0, nibble = 0;
        std::array<int, 4> heard{};  // the samples around the playing position, newest last
        std::array<int, 2> last{};   // what the decoder needs of the past
    };

    float vol(size_t at) const { return float(int8_t(regs_[at])) / 128; }
    uint8_t mem(int at) const { return ram_[size_t(at) & (kRam - 1)]; }
    int mem16(int at) const { return mem(at) | mem(at + 1) << 8; }

    bool due(int rate) const {
        static constexpr int kEvery[32] = {0,   2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                                           64,  48,   40,   32,   24,   20,  16,  12,  10,  8,   6,   5,   4,   3,   2,  1};
        return rate && count_ % uint32_t(kEvery[rate]) == 0;
    }

    void start(Voice& v, int i) {
        v = Voice{};
        v.on = true;
        v.stage = Attack;
        v.block = mem16(regs_[0x5D] * 256 + regs_[size_t(i) * 16 + 4] * 4);
        regs_[0x7C] = uint8_t(regs_[0x7C] & ~(1 << i));
        for (int n = 0; n < 3; ++n) advance(v, i);
    }

    // Decodes the next sample of the voice's compressed recording.
    void advance(Voice& v, int i) {
        const int header = mem(v.block), shift = header >> 4, filter = header >> 2 & 3;
        const int byte = mem(v.block + 1 + v.nibble / 2);
        int s = v.nibble & 1 ? byte & 15 : byte >> 4;
        if (s & 8) s -= 16;
        s = shift <= 12 ? (s * (1 << shift)) >> 1 : s < 0 ? -2048 : 0;
        const int p1 = v.last[0], p2 = v.last[1] >> 1;
        if (filter == 1) s += (p1 >> 1) + (-p1 >> 5);
        if (filter == 2) s += p1 - p2 + (p2 >> 4) + (p1 * -3 >> 6);
        if (filter == 3) s += p1 - p2 + (p1 * -13 >> 7) + (p2 * 3 >> 4);
        s = int16_t(clamp16(s) * 2);
        v.last = {s, p1};
        v.heard = {v.heard[1], v.heard[2], v.heard[3], s};
        if (++v.nibble < 16) return;
        v.nibble = 0;
        v.block += 9;
        if (header & 1) {
            regs_[0x7C] = uint8_t(regs_[0x7C] | 1 << i);
            if (header & 2) v.block = mem16(regs_[0x5D] * 256 + regs_[size_t(i) * 16 + 4] * 4 + 2);
            else v.on = false, v.level = 0;
        }
    }

    // The chip blends four neighbours with a bell curve, which dulls the sound a little.
    static int between(const Voice& v) {
        static const std::array<std::array<float, 4>, 256> kCurve = [] {
            std::array<std::array<float, 4>, 256> t{};
            for (size_t i = 0; i < 256; ++i) {
                float sum = 0;
                for (size_t k = 0; k < 4; ++k) {
                    const double away = double(k) - 1 - double(i) / 256;
                    sum += t[i][k] = float(std::exp(-away * away * 1.25));
                }
                for (float& w : t[i]) w /= sum;
            }
            return t;
        }();
        const auto& w = kCurve[size_t(v.at >> 4) & 255];
        float sum = 0;
        for (size_t k = 0; k < 4; ++k) sum += w[k] * float(v.heard[k]);
        return int(sum);
    }

    void envelope(Voice& v, size_t r) const {
        if (v.stage == Release) {
            v.level = std::max(0, v.level - 8);
            if (!v.level) v.on = false;
            return;
        }
        const int adsr = regs_[r + 5], second = regs_[r + 6], gain = regs_[r + 7];
        auto fall = [&] { v.level -= ((v.level - 1) >> 8) + 1; };
        if (adsr & 128) {
            if (v.stage == Attack) {
                const int rate = (adsr & 15) * 2 + 1;
                if (due(rate)) v.level += rate == 31 ? 1024 : 32;
                if (v.level >= 0x7E0) v.stage = Decay;
            } else if (v.stage == Decay) {
                if (due((adsr >> 4 & 7) * 2 + 16)) fall();
                if (v.level >> 8 <= second >> 5) v.stage = Sustain;
            } else if (due(second & 31)) {
                fall();
            }
        } else if (!(gain & 128)) {
            v.level = (gain & 127) * 16;
        } else if (due(gain & 31)) {
            switch (gain >> 5 & 3) {
                case 0: v.level -= 32; break;
                case 1: fall(); break;
                case 2: v.level += 32; break;
                default: v.level += v.level < 0x600 ? 32 : 8; break;
            }
        }
        v.level = std::clamp(v.level, 0, 0x7FF);
    }

    void echo(const int* in, std::array<float, 18>& out, bool silent, bool writes) {
        const int at = regs_[0x6D] * 256 + echoAt_;
        taps_ = (taps_ + 1) & 7;
        for (int side = 0; side < 2; ++side) {
            auto& past = history_[size_t(side)];
            past[size_t(taps_)] = int16_t(mem16(at + side * 2)) >> 1;
            int sum = 0;
            for (int k = 0; k < 8; ++k) sum += past[size_t((taps_ + 1 + k) & 7)] * int8_t(regs_[size_t(k) * 16 + 15]) >> 6;
            sum = clamp16(sum);
            out[size_t(16 + side)] = silent ? 0 : float(sum) / 32768 * vol(side ? 0x3C : 0x2C);
            if (writes) {
                const int back = clamp16(clamp16(in[side]) + (sum * int8_t(regs_[0x0D]) >> 7)) & ~1;
                ram_[size_t(at + side * 2) & (kRam - 1)] = uint8_t(back);
                ram_[size_t(at + side * 2 + 1) & (kRam - 1)] = uint8_t(back >> 8);
            }
        }
        if (echoAt_ == 0) echoLength_ = std::max((regs_[0x7D] & 15) * 2048, 4);
        echoAt_ += 4;
        if (echoAt_ >= echoLength_) echoAt_ = 0;
    }

    std::vector<uint8_t>& ram_;
    std::array<uint8_t, 128> regs_;
    std::array<Voice, 8> voices_;
    std::array<std::array<int, 8>, 2> history_{};
    int keyOn_, noise_ = 0x4000, taps_ = 0, echoAt_ = 0, echoLength_ = 4;
    uint32_t count_ = 0;
};

class SpcTune : public ChipTune {
public:
    SpcTune(const Snapshot& s, int rate)
        : ChipTune(rate, 9, 60), ram_(s.ram), dsp_(ram_, s.dsp), pc_(s.pc), a_(s.a), x_(s.x), y_(s.y), s_(s.stack) {
        gain_ = 0.6f;
        setFlags(s.flags);
        for (size_t i = 0; i < 4; ++i) ports_[i] = ram_[0xF4 + i];
        for (size_t i = 0; i < 3; ++i) {
            timers_[i].on = ram_[0xF1] >> i & 1;
            timers_[i].target = ram_[0xFA + i];
            timers_[i].out = ram_[0xFD + i] & 15;
        }
        address_ = ram_[0xF2];
    }
    std::string channelName(int c) const override { return c == 8 ? "Echo" : "Voice " + std::to_string(c + 1); }

protected:
    void play() override {}
    void chip(float*, float*) override {}

    void sample(double speed, float* value, float* pan) override {
        for (at_ += double(kOwnRate) / rate_; at_ >= 1; at_ -= 1) {
            last_ = now_;
            // The music keeps time by the timers, so these are what runs faster.
            for (budget_ += kCyclesPerSample; budget_ > 0 && !stopped_;) {
                const int used = step();
                budget_ -= used;
                runTimers(used * speed);
            }
            budget_ = std::min(budget_, 0);
            dsp_.step(now_);
        }
        for (size_t c = 0; c < 9; ++c) {
            const float t = float(at_);
            const float left = last_[c * 2] + (now_[c * 2] - last_[c * 2]) * t;
            const float right = last_[c * 2 + 1] + (now_[c * 2 + 1] - last_[c * 2 + 1]) * t;
            // Sides of opposite sign add up to little, so the sum is kept off zero.
            const float sum = left + right;
            value[c] = std::abs(sum) < 1e-7f ? (sum < 0 ? -1e-7f : 1e-7f) : sum;
            pan[c] = right / value[c];
            if (std::abs(sum) < 1e-7f && std::abs(right) < 1e-7f) value[c] = 0, pan[c] = 0.5f;
        }
    }

private:
    // --- memory
    struct Timer {
        bool on = false;
        int target = 0, count = 0, out = 0;
        double clock = 0;
    };
    void runTimers(double cycles) {
        for (size_t i = 0; i < 3; ++i) {
            Timer& t = timers_[i];
            if (!t.on) continue;
            const double every = i == 2 ? 16 : 128;
            for (t.clock += cycles; t.clock >= every; t.clock -= every)
                if (++t.count >= (t.target ? t.target : 256)) t.count = 0, t.out = (t.out + 1) & 15;
        }
    }
    uint8_t read(int address) {
        const size_t at = size_t(address) & (kRam - 1);
        if (at < 0xF0 || at > 0xFF) return ram_[at];
        if (at == 0xF2) return address_;
        if (at == 0xF3) return dsp_.read(address_);
        if (at >= 0xF4 && at <= 0xF7) return ports_[at - 0xF4];
        if (at >= 0xFD) {
            const int v = timers_[at - 0xFD].out;
            timers_[at - 0xFD].out = 0;
            return uint8_t(v);
        }
        return at == 0xF8 || at == 0xF9 ? ram_[at] : 0;
    }
    void write(int address, int value) {
        const size_t at = size_t(address) & (kRam - 1);
        const uint8_t v = uint8_t(value);
        ram_[at] = v;
        if (at < 0xF1 || at > 0xFC) return;
        if (at == 0xF1) {
            for (size_t i = 0; i < 3; ++i) {
                const bool on = v >> i & 1;
                if (on && !timers_[i].on) timers_[i].count = timers_[i].out = 0, timers_[i].clock = 0;
                timers_[i].on = on;
            }
            if (v & 16) ports_[0] = ports_[1] = 0;
            if (v & 32) ports_[2] = ports_[3] = 0;
        }
        if (at == 0xF2) address_ = v;
        if (at == 0xF3) dsp_.write(address_, v);
        if (at >= 0xFA) timers_[at - 0xFA].target = v;
    }
    int read16(int at) { return read(at) | read(at + 1) << 8; }

    // --- the processor
    int next() { return ram_[pc_++]; }
    int next16() { const int low = next(); return low | next() << 8; }
    int dp(int at) const { return (at & 255) | (page_ ? 256 : 0); }
    int dp16(int at) { return read(dp(at)) | read(dp(at + 1)) << 8; }
    void push(int v) { ram_[size_t(256 + s_--)] = uint8_t(v); }
    int pop() { return ram_[size_t(256 + ++s_)]; }
    void push16(int v) { push(v >> 8); push(v); }
    int pop16() { const int low = pop(); return low | pop() << 8; }
    int nz(int v) { negative_ = v & 128; zero_ = !(v & 255); return v & 255; }
    int flags() const {
        return negative_ << 7 | overflow_ << 6 | page_ << 5 | break_ << 4 | half_ << 3 | interrupts_ << 2 | zero_ << 1 | int(carry_);
    }
    void setFlags(int v) {
        negative_ = v & 128; overflow_ = v & 64; page_ = v & 32; break_ = v & 16;
        half_ = v & 8; interrupts_ = v & 4; zero_ = v & 2; carry_ = v & 1;
    }
    int branch(bool when) {
        const int by = int8_t(next());
        if (!when) return 0;
        pc_ = uint16_t(pc_ + by);
        return 2;
    }
    int add(int a, int b) {
        const int sum = a + b + int(carry_);
        overflow_ = ~(a ^ b) & (a ^ sum) & 128;
        half_ = (a ^ b ^ sum) & 16;
        carry_ = sum > 255;
        return nz(sum);
    }
    void compare(int a, int b) { carry_ = a >= b; nz(a - b); }

    // The operation in the top three bits of most instructions.
    int work(int kind, int a, int b) {
        switch (kind) {
            case 0: return nz(a | b);
            case 1: return nz(a & b);
            case 2: return nz(a ^ b);
            case 3: compare(a, b); return a;
            case 4: return add(a, b);
            case 5: return add(a, b ^ 255);
            default: return nz(b);  // 7: a plain load
        }
    }
    int shift(int kind, int v) {  // left, rotate left, right, rotate right, down, up
        const bool in = carry_;
        switch (kind) {
            case 0: carry_ = v & 128; return nz(v << 1);
            case 1: carry_ = v & 128; return nz(v << 1 | int(in));
            case 2: carry_ = v & 1; return nz(v >> 1);
            case 3: carry_ = v & 1; return nz(v >> 1 | int(in) << 7);
            case 4: return nz(v - 1);
            default: return nz(v + 1);
        }
    }
    // Where the memory operand of columns 4 to 7 is.
    int place(int op) {
        switch (op & 0x1F) {
            case 0x04: return dp(next());
            case 0x14: return dp(next() + x_);
            case 0x05: return next16();
            case 0x15: return next16() + x_;
            case 0x06: return dp(x_);
            case 0x16: return next16() + y_;
            case 0x07: return dp16(next() + x_);
            default: return dp16(next()) + y_;  // 0x17
        }
    }

    int step() {  // one instruction; returns its cycles
        static constexpr uint8_t kCycles[256] = {
            2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,
            2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,
            2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,
            2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,
            2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 12, 5,
            3, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4, 2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,
            3, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9, 2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 5, 5, 2, 2, 6, 3,
            2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3, 2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3};
        const int op = next(), row = op >> 4, kind = op >> 5, column = op & 15;
        const int cycles = kCycles[op];
        if (column >= 4 && column <= 7) {
            const int at = place(op);
            if (kind == 6) write(at, a_);
            else a_ = uint8_t(work(kind, a_, read(at)));
            return cycles;
        }
        if (column == 1) {  // TCALL
            push16(pc_);
            pc_ = uint16_t(read16(0xFFDE - row * 2));
            return cycles;
        }
        if (column == 2) {
            const int at = dp(next()), bit = 1 << kind;
            write(at, row & 1 ? read(at) & ~bit : read(at) | bit);
            return cycles;
        }
        if (column == 3) {
            const int v = read(dp(next()));
            return cycles + branch(bool(v >> kind & 1) != bool(row & 1));
        }
        if ((column == 8 || column == 9) && kind < 6) {
            if (op & 16) {
                if (column == 8) {
                    const int value = next(), at = dp(next()), out = work(kind, read(at), value);
                    if (kind != 3) write(at, out);
                } else {
                    const int out = work(kind, read(dp(x_)), read(dp(y_)));
                    if (kind != 3) write(dp(x_), out);
                }
            } else if (column == 8) {
                a_ = uint8_t(work(kind, a_, next()));
            } else {
                const int value = read(dp(next())), at = dp(next()), out = work(kind, read(at), value);
                if (kind != 3) write(at, out);
            }
            return cycles;
        }
        if ((column == 11 || column == 12) && kind < 6) {
            if (op == 0x1C || (column == 12 && (op & 16))) {
                a_ = uint8_t(shift(kind, a_));
            } else {
                const int at = column == 12 ? next16() : dp(next() + (op & 16 ? x_ : 0));
                write(at, shift(kind, read(at)));
            }
            return cycles;
        }
        return cycles + other(op);
    }

    int other(int op) {  // everything without a pattern; returns extra cycles
        auto bitPlace = [&](int& bit) {
            const int v = next16();
            bit = v >> 13;
            return v & 0x1FFF;
        };
        switch (op) {
            case 0x00: break;
            case 0x10: return branch(!negative_);
            case 0x30: return branch(negative_);
            case 0x50: return branch(!overflow_);
            case 0x70: return branch(overflow_);
            case 0x90: return branch(!carry_);
            case 0xB0: return branch(carry_);
            case 0xD0: return branch(!zero_);
            case 0xF0: return branch(zero_);
            case 0x2F: branch(true); break;
            case 0x20: page_ = false; break;
            case 0x40: page_ = true; break;
            case 0x60: carry_ = false; break;
            case 0x80: carry_ = true; break;
            case 0xED: carry_ = !carry_; break;
            case 0xE0: overflow_ = half_ = false; break;
            case 0xA0: interrupts_ = true; break;
            case 0xC0: interrupts_ = false; break;

            case 0xC8: compare(x_, next()); break;
            case 0xD8: write(dp(next()), x_); break;
            case 0xC9: write(next16(), x_); break;
            case 0xD9: write(dp(next() + y_), x_); break;
            case 0xE8: a_ = uint8_t(nz(next())); break;
            case 0xF8: x_ = uint8_t(nz(read(dp(next())))); break;
            case 0xE9: x_ = uint8_t(nz(read(next16()))); break;
            case 0xF9: x_ = uint8_t(nz(read(dp(next() + y_)))); break;
            case 0xCB: write(dp(next()), y_); break;
            case 0xDB: write(dp(next() + x_), y_); break;
            case 0xCC: write(next16(), y_); break;
            case 0xEB: y_ = uint8_t(nz(read(dp(next())))); break;
            case 0xFB: y_ = uint8_t(nz(read(dp(next() + x_)))); break;
            case 0xEC: y_ = uint8_t(nz(read(next16()))); break;
            case 0xDC: y_ = uint8_t(nz(y_ - 1)); break;
            case 0xFC: y_ = uint8_t(nz(y_ + 1)); break;
            case 0x1D: x_ = uint8_t(nz(x_ - 1)); break;
            case 0x3D: x_ = uint8_t(nz(x_ + 1)); break;
            case 0x5D: x_ = uint8_t(nz(a_)); break;
            case 0x7D: a_ = uint8_t(nz(x_)); break;
            case 0xDD: a_ = uint8_t(nz(y_)); break;
            case 0xFD: y_ = uint8_t(nz(a_)); break;
            case 0x9D: x_ = uint8_t(nz(s_)); break;
            case 0xBD: s_ = x_; break;
            case 0x8D: y_ = uint8_t(nz(next())); break;
            case 0xCD: x_ = uint8_t(nz(next())); break;
            case 0xAD: compare(y_, next()); break;
            case 0x1E: compare(x_, read(next16())); break;
            case 0x3E: compare(x_, read(dp(next()))); break;
            case 0x5E: compare(y_, read(next16())); break;
            case 0x7E: compare(y_, read(dp(next()))); break;
            case 0x8F: { const int v = next(); write(dp(next()), v); break; }
            case 0xFA: { const int v = read(dp(next())); write(dp(next()), v); break; }
            case 0xAF: write(dp(x_++), a_); break;
            case 0xBF: a_ = uint8_t(nz(read(dp(x_++)))); break;

            case 0x0D: push(flags()); break;
            case 0x2D: push(a_); break;
            case 0x4D: push(x_); break;
            case 0x6D: push(y_); break;
            case 0x8E: setFlags(pop()); break;
            case 0xAE: a_ = uint8_t(pop()); break;
            case 0xCE: x_ = uint8_t(pop()); break;
            case 0xEE: y_ = uint8_t(pop()); break;

            case 0x1A: case 0x3A: {  // words count down or up
                const int at = next(), v = (dp16(at) + (op == 0x1A ? -1 : 1)) & 0xFFFF;
                write(dp(at), v);
                write(dp(at + 1), v >> 8);
                word(v);
                break;
            }
            case 0x5A: { const int v = dp16(next()), ya = y_ << 8 | a_; carry_ = ya >= v; word((ya - v) & 0xFFFF); break; }
            case 0x7A: case 0x9A: {
                const int v = dp16(next()), flip = op == 0x9A ? 255 : 0;
                carry_ = op == 0x9A;
                a_ = uint8_t(add(a_, (v & 255) ^ flip));
                y_ = uint8_t(add(y_, (v >> 8) ^ flip));
                zero_ = !(a_ | y_);
                break;
            }
            case 0xBA: { const int v = dp16(next()); a_ = uint8_t(v); y_ = uint8_t(v >> 8); word(v); break; }
            case 0xDA: { const int at = next(); write(dp(at), a_); write(dp(at + 1), y_); break; }

            case 0x0A: case 0x2A: case 0x4A: case 0x6A: case 0x8A: case 0xAA: case 0xCA: case 0xEA: {  // single bits
                int bit = 0;
                const int at = bitPlace(bit), v = read(at);
                const bool set = v >> bit & 1;
                if (op == 0x0A) carry_ = carry_ || set;
                if (op == 0x2A) carry_ = carry_ || !set;
                if (op == 0x4A) carry_ = carry_ && set;
                if (op == 0x6A) carry_ = carry_ && !set;
                if (op == 0x8A) carry_ = carry_ != set;
                if (op == 0xAA) carry_ = set;
                if (op == 0xCA) write(at, (v & ~(1 << bit)) | int(carry_) << bit);
                if (op == 0xEA) write(at, v ^ 1 << bit);
                break;
            }
            case 0x0E: case 0x4E: {
                const int at = next16(), v = read(at);
                nz(a_ - v);
                write(at, op == 0x0E ? v | a_ : v & ~a_);
                break;
            }

            case 0x2E: { const int v = read(dp(next())); return branch(a_ != v); }
            case 0xDE: { const int v = read(dp(next() + x_)); return branch(a_ != v); }
            case 0x6E: { const int at = dp(next()), v = (read(at) - 1) & 255; write(at, v); return branch(v != 0); }
            case 0xFE: return branch(--y_ != 0);
            case 0x1F: pc_ = uint16_t(read16(next16() + x_)); break;
            case 0x5F: pc_ = uint16_t(next16()); break;
            case 0x3F: { const int to = next16(); push16(pc_); pc_ = uint16_t(to); break; }
            case 0x4F: { const int to = 0xFF00 | next(); push16(pc_); pc_ = uint16_t(to); break; }
            case 0x6F: pc_ = uint16_t(pop16()); break;
            case 0x7F: setFlags(pop()); pc_ = uint16_t(pop16()); break;
            case 0x0F:
                push16(pc_);
                push(flags());
                break_ = true;
                interrupts_ = false;
                pc_ = uint16_t(read16(0xFFDE));
                break;

            case 0xCF: { const int v = y_ * a_; a_ = uint8_t(v); y_ = uint8_t(nz(v >> 8)); break; }
            case 0x9E: {
                const int ya = y_ << 8 | a_, by = x_;
                overflow_ = y_ >= by;
                half_ = (y_ & 15) >= (by & 15);
                if (y_ < by * 2) {
                    a_ = uint8_t(ya / by);
                    y_ = uint8_t(ya % by);
                } else {  // the chip's own answer when the result does not fit
                    a_ = uint8_t(255 - (ya - by * 512) / (256 - by));
                    y_ = uint8_t(by + (ya - by * 512) % (256 - by));
                }
                nz(a_);
                break;
            }
            case 0x9F: a_ = uint8_t(nz(a_ >> 4 | a_ << 4)); break;
            case 0xDF:
                if (carry_ || a_ > 0x99) a_ = uint8_t(a_ + 0x60), carry_ = true;
                if (half_ || (a_ & 15) > 9) a_ = uint8_t(a_ + 6);
                nz(a_);
                break;
            case 0xBE:
                if (!carry_ || a_ > 0x99) a_ = uint8_t(a_ - 0x60), carry_ = false;
                if (!half_ || (a_ & 15) > 9) a_ = uint8_t(a_ - 6);
                nz(a_);
                break;
            default: stopped_ = true; break;  // SLEEP and STOP: nothing here would wake it
        }
        return 0;
    }
    void word(int v) { negative_ = v & 0x8000; zero_ = !v; }

    std::vector<uint8_t> ram_;
    Dsp dsp_;
    uint16_t pc_;
    uint8_t a_, x_, y_, s_, address_ = 0;
    bool negative_ = false, overflow_ = false, page_ = false, break_ = false, half_ = false, interrupts_ = false,
         zero_ = false, carry_ = false, stopped_ = false;
    std::array<uint8_t, 4> ports_{};
    std::array<Timer, 3> timers_;
    std::array<float, 18> now_{}, last_{};
    double at_ = 0;
    int budget_ = 0;
};

}  // namespace

std::shared_ptr<const Module> parseSpc(const std::vector<uint8_t>& data) {
    static constexpr char kMagic[] = "SNES-SPC700 Sound File Data";
    if (data.size() < sizeof kMagic || std::memcmp(data.data(), kMagic, sizeof kMagic - 1) != 0) return nullptr;
    if (data.size() < 0x10180) throw std::runtime_error("The SPC file is cut off");
    auto s = std::make_shared<Snapshot>();
    s->ram.assign(data.begin() + 0x100, data.begin() + 0x10100);
    std::copy(data.begin() + 0x10100, data.begin() + 0x10180, s->dsp.begin());
    s->pc = uint16_t(data[0x25] | data[0x26] << 8);
    s->a = data[0x27];
    s->x = data[0x28];
    s->y = data[0x29];
    s->flags = data[0x2A];
    s->stack = data[0x2B];

    auto m = std::make_shared<Module>();
    m->format = "SPC";
    double seconds = 0;
    if (data[0x23] == 26) {  // it has a tag, with numbers as text or, more rarely, binary
        m->title = headerText(data, 0x2E, 32);
        const std::string game = headerText(data, 0x4E, 32);
        if (!game.empty()) m->title += m->title.empty() ? game : " - " + game;
        auto digits = [&](size_t at, size_t length) {
            int v = 0;
            for (size_t i = at; i < at + length && data[i]; ++i) {
                if (data[i] < '0' || data[i] > '9') return -1;
                v = v * 10 + data[i] - '0';
            }
            return v;
        };
        const int length = digits(0xA9, 3), fade = digits(0xAC, 5);
        const bool text = length >= 0 && fade >= 0;
        m->author = headerText(data, text ? 0xB1 : 0xB0, 32);
        const int whole = text ? length : data[0xA9] | data[0xAA] << 8;
        const int tail = text ? fade : data[0xAC] | data[0xAD] << 8;
        if (whole > 0 && whole < 3600) seconds = whole + std::min(tail / 1000.0, 10.0);
    }
    m->fade = true;
    m->guessed = seconds <= 0;
    if (m->guessed) seconds = kRipSeconds;
    m->seconds = [seconds](int) { return seconds; };
    m->open = [s](int rate, int) { return std::make_unique<SpcTune>(*s, rate); };
    return m;
}

}  // namespace cw
