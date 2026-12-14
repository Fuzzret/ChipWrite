// GBS: Game Boy music as the program that played it. This runs that program on
// the Game Boy's processor and imitates its four sound channels.
#include <cmath>
#include <cstring>

#include "chiptune.hpp"

namespace cw {
namespace {

constexpr uint16_t kReturn = 0xFEA0;  // unused memory: a routine that returns here is done

struct Rom {
    std::vector<uint8_t> data;  // whole 16 KB banks
    uint16_t load = 0, init = 0, play = 0, stack = 0;
    double plays = 59.7275;
    int songs = 1;
};

struct Channel {
    bool on = false, lengthOn = false;
    int length = 0, volume = 0, envelopeCount = 0, frequency = 0;
    double phase = 0;
};

class GbsTune : public ChipTune {
public:
    GbsTune(std::shared_ptr<const Rom> rom, int rate, int song)
        : ChipTune(rate, 4, rom->plays), rom_(std::move(rom)) {
        gain_ = 0.22f;
        sp_ = rom_->stack;
        // What the console's own start-up leaves behind.
        io_[0x24] = 0x77;
        io_[0x25] = 0xF3;
        io_[0x26] = 0x80;
        r_[A] = uint8_t(song);
        run(rom_->init, 5'000'000);
    }

    std::string channelName(int c) const override {
        static const char* const kNames[] = {"Square 1", "Square 2", "Wave", "Noise"};
        return kNames[std::clamp(c, 0, 3)];
    }

protected:
    void play() override { run(rom_->play, 100'000); }

    void chip(float* value, float* pan) override {
        sequencer_ += 512.0 / rate_;
        while (sequencer_ >= 1) {
            sequencer_ -= 1;
            clockSequencer();
        }
        for (int c = 0; c < 4; ++c) {
            Channel& ch = channel_[c];
            const bool left = io_[0x25] & (0x10 << c), right = io_[0x25] & (1 << c);
            pan[c] = left == right ? 0.5f : left ? 0.0f : 1.0f;
            value[c] = 0;
            if (!ch.on || (!left && !right) || !(io_[0x26] & 0x80)) continue;
            if (c < 2) {
                static const double kDuty[4] = {0.125, 0.25, 0.5, 0.75};
                ch.phase += 131072.0 / (2048 - ch.frequency) / rate_;
                ch.phase -= std::floor(ch.phase);
                value[c] = ch.phase < kDuty[io_[c ? 0x16 : 0x11] >> 6] ? ch.volume / 15.0f : 0;
            } else if (c == 2) {
                ch.phase += 65536.0 / (2048 - ch.frequency) / rate_;
                ch.phase -= std::floor(ch.phase);
                const int step = int(ch.phase * 32) & 31;
                const int nibble = step & 1 ? io_[0x30 + step / 2] & 15 : io_[0x30 + step / 2] >> 4;
                const int level = (io_[0x1C] >> 5) & 3;
                value[c] = level ? (nibble >> (level - 1)) / 15.0f : 0;
            } else {
                const int divisor = io_[0x22] & 7, shift = io_[0x22] >> 4;
                if (shift < 14) ch.phase += 524288.0 / (divisor ? divisor : 0.5) / double(2 << shift) / rate_;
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
    // --- the sound chip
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
            Channel& ch = channel_[c];
            if (!(v & 7) || ++ch.envelopeCount < (v & 7)) continue;
            ch.envelopeCount = 0;
            ch.volume = std::clamp(ch.volume + (v & 8 ? 1 : -1), 0, 15);
        }
    }
    void sweep() {
        const uint8_t v = io_[0x10];
        const int period = (v >> 4) & 7, shift = v & 7;
        Channel& ch = channel_[0];
        if (!ch.on || !period || ++sweepCount_ < period) return;
        sweepCount_ = 0;
        const int next = ch.frequency + (v & 8 ? -1 : 1) * (ch.frequency >> shift);
        if (next > 2047) ch.on = false;
        else if (shift && next >= 0) ch.frequency = next;
    }
    void trigger(int c) {
        Channel& ch = channel_[c];
        ch.on = c == 2 ? (io_[0x1A] & 0x80) != 0 : (io_[c == 0 ? 0x12 : c == 1 ? 0x17 : 0x21] & 0xF8) != 0;
        if (!ch.length) ch.length = c == 2 ? 256 : 64;
        if (c != 2) ch.volume = io_[c == 0 ? 0x12 : c == 1 ? 0x17 : 0x21] >> 4;
        ch.envelopeCount = 0;
        if (c == 0) sweepCount_ = 0;
        if (c == 2) ch.phase = 0;
        if (c == 3) noise_ = 0x7FFF;
    }
    void sound(uint8_t at, uint8_t v) {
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
                Channel& ch = channel_[at == 0x13 ? 0 : at == 0x18 ? 1 : 2];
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

    // --- memory
    uint8_t read(uint16_t at) const {
        if (at < 0x8000) {
            const size_t offset = at < 0x4000 ? at : size_t(bank_) * 0x4000 + (at - 0x4000);
            return offset < rom_->data.size() ? rom_->data[offset] : 0xFF;
        }
        if (at >= 0xFF80) return high_[at - 0xFF80];
        if (at >= 0xFF00) return io_[at - 0xFF00];
        return ram_[at - 0x8000];
    }
    void write(uint16_t at, uint8_t v) {
        if (at >= 0x2000 && at < 0x4000) {
            const int banks = int(rom_->data.size() / 0x4000);
            bank_ = std::max(1, v % banks);
        } else if (at >= 0xFF80) {
            high_[at - 0xFF80] = v;
        } else if (at >= 0xFF00) {
            sound(uint8_t(at - 0xFF00), v);
        } else if (at >= 0x8000) {
            ram_[at - 0x8000] = v;
        }
    }

    // --- the processor
    enum { B, C, D, E, H, L, F, A };  // F sits where the instruction set has (HL)
    static constexpr uint8_t kZ = 0x80, kN = 0x40, kHalf = 0x20, kCarry = 0x10;

    uint8_t fetch() { return read(pc_++); }
    uint16_t fetch16() { const uint8_t low = fetch(); return uint16_t(low | fetch() << 8); }
    void push(uint16_t v) { write(--sp_, uint8_t(v >> 8)); write(--sp_, uint8_t(v)); }
    uint16_t pop() {
        const uint8_t low = read(sp_++);
        return uint16_t(low | read(sp_++) << 8);
    }
    uint16_t pair(int high) const { return uint16_t(r_[high] << 8 | r_[high + 1]); }
    void setPair(int high, uint16_t v) { r_[high] = uint8_t(v >> 8); r_[high + 1] = uint8_t(v); }
    // BC, DE, HL, SP
    uint16_t wide(int p) const { return p == 3 ? sp_ : pair(p * 2); }
    void setWide(int p, uint16_t v) { if (p == 3) sp_ = v; else setPair(p * 2, v); }
    uint8_t get(int i) const { return i == 6 ? read(pair(H)) : r_[i]; }
    void set(int i, uint8_t v) { if (i == 6) write(pair(H), v); else r_[i] = v; }
    bool flag(uint8_t f) const { return r_[F] & f; }
    void setFlags(bool z, bool n, bool h, bool c) {
        r_[F] = uint8_t((z ? kZ : 0) | (n ? kN : 0) | (h ? kHalf : 0) | (c ? kCarry : 0));
    }
    bool condition(int y) const {
        const bool set = flag(y < 2 ? kZ : kCarry);
        return y & 1 ? set : !set;
    }

    void alu(int kind, uint8_t v) {  // ADD ADC SUB SBC AND XOR OR CP
        const int a = r_[A], carry = (kind == 1 || kind == 3) && flag(kCarry) ? 1 : 0;
        if (kind < 2) {
            const int sum = a + v + carry;
            setFlags(uint8_t(sum) == 0, false, (a & 15) + (v & 15) + carry > 15, sum > 255);
            r_[A] = uint8_t(sum);
        } else if (kind == 2 || kind == 3 || kind == 7) {
            const int difference = a - v - carry;
            setFlags(uint8_t(difference) == 0, true, (a & 15) - (v & 15) - carry < 0, difference < 0);
            if (kind != 7) r_[A] = uint8_t(difference);
        } else {
            r_[A] = uint8_t(kind == 4 ? a & v : kind == 5 ? a ^ v : a | v);
            setFlags(r_[A] == 0, false, kind == 4, false);
        }
    }
    uint8_t rotate(int kind, uint8_t v) {  // RLC RRC RL RR SLA SRA SWAP SRL
        const int carry = flag(kCarry);
        int out = 0;
        bool c = false;
        switch (kind) {
            case 0: c = v & 0x80; out = v << 1 | v >> 7; break;
            case 1: c = v & 1; out = v >> 1 | v << 7; break;
            case 2: c = v & 0x80; out = v << 1 | carry; break;
            case 3: c = v & 1; out = v >> 1 | carry << 7; break;
            case 4: c = v & 0x80; out = v << 1; break;
            case 5: c = v & 1; out = v >> 1 | (v & 0x80); break;
            case 6: out = v << 4 | v >> 4; break;
            default: c = v & 1; out = v >> 1; break;
        }
        setFlags(uint8_t(out) == 0, false, false, c);
        return uint8_t(out);
    }
    void daa() {
        int a = r_[A];
        bool carry = flag(kCarry);
        if (!flag(kN)) {
            if (carry || a > 0x99) { a += 0x60; carry = true; }
            if (flag(kHalf) || (a & 15) > 9) a += 6;
        } else {
            if (carry) a -= 0x60;
            if (flag(kHalf)) a -= 6;
        }
        r_[A] = uint8_t(a);
        setFlags(r_[A] == 0, flag(kN), false, carry);
    }
    uint16_t offsetStack() {  // SP plus a signed byte, with the flags that sets
        const uint8_t raw = fetch();
        setFlags(false, false, (sp_ & 15) + (raw & 15) > 15, (sp_ & 255) + raw > 255);
        return uint16_t(sp_ + int8_t(raw));
    }

    // Opcodes are read as three fields: x (2 bits), y (3), z (3).
    void step() {
        const uint8_t op = fetch();
        const int x = op >> 6, y = (op >> 3) & 7, z = op & 7, p = y >> 1;
        const bool q = y & 1;
        if (x == 1) {
            if (op == 0x76) pc_ = kReturn;  // HALT: nothing would wake it
            else set(y, get(z));
        } else if (x == 2) {
            alu(y, get(z));
        } else if (x == 0) {
            switch (z) {
                case 0:
                    if (y == 1) {
                        const uint16_t at = fetch16();
                        write(at, uint8_t(sp_));
                        write(uint16_t(at + 1), uint8_t(sp_ >> 8));
                    } else if (y >= 3) {
                        const int8_t by = int8_t(fetch());
                        if (y == 3 || condition(y - 4)) pc_ = uint16_t(pc_ + by);
                    } else if (y == 2) {
                        fetch();
                    }
                    break;
                case 1:
                    if (!q) setWide(p, fetch16());
                    else {
                        const int sum = pair(H) + wide(p);
                        setFlags(flag(kZ), false, (pair(H) & 0xFFF) + (wide(p) & 0xFFF) > 0xFFF, sum > 0xFFFF);
                        setPair(H, uint16_t(sum));
                    }
                    break;
                case 2: {
                    const uint16_t at = p < 2 ? pair(p * 2) : pair(H);
                    if (!q) write(at, r_[A]);
                    else r_[A] = read(at);
                    if (p == 2) setPair(H, uint16_t(pair(H) + 1));
                    if (p == 3) setPair(H, uint16_t(pair(H) - 1));
                    break;
                }
                case 3: setWide(p, uint16_t(wide(p) + (q ? -1 : 1))); break;
                case 4: {
                    const uint8_t v = uint8_t(get(y) + 1);
                    set(y, v);
                    setFlags(v == 0, false, (v & 15) == 0, flag(kCarry));
                    break;
                }
                case 5: {
                    const uint8_t v = uint8_t(get(y) - 1);
                    set(y, v);
                    setFlags(v == 0, true, (v & 15) == 15, flag(kCarry));
                    break;
                }
                case 6: set(y, fetch()); break;
                default:
                    if (y < 4) {
                        r_[A] = rotate(y, r_[A]);
                        r_[F] &= kCarry;
                    } else if (y == 4) {
                        daa();
                    } else if (y == 5) {
                        r_[A] = uint8_t(~r_[A]);
                        r_[F] |= kN | kHalf;
                    } else {
                        setFlags(flag(kZ), false, false, y == 6 || !flag(kCarry));
                    }
            }
        } else {
            switch (z) {
                case 0:
                    if (y < 4) { if (condition(y)) pc_ = pop(); }
                    else if (y == 4) write(uint16_t(0xFF00 + fetch()), r_[A]);
                    else if (y == 5) sp_ = offsetStack();
                    else if (y == 6) r_[A] = read(uint16_t(0xFF00 + fetch()));
                    else setPair(H, offsetStack());
                    break;
                case 1:
                    if (!q) {
                        const uint16_t v = pop();
                        if (p == 3) { r_[A] = uint8_t(v >> 8); r_[F] = uint8_t(v & 0xF0); }
                        else setPair(p * 2, v);
                    } else if (p < 2) pc_ = pop();
                    else if (p == 2) pc_ = pair(H);
                    else sp_ = pair(H);
                    break;
                case 2:
                    if (y < 4) { const uint16_t to = fetch16(); if (condition(y)) pc_ = to; }
                    else if (y == 4) write(uint16_t(0xFF00 + r_[C]), r_[A]);
                    else if (y == 5) write(fetch16(), r_[A]);
                    else if (y == 6) r_[A] = read(uint16_t(0xFF00 + r_[C]));
                    else r_[A] = read(fetch16());
                    break;
                case 3:
                    if (y == 0) pc_ = fetch16();
                    else if (y == 1) prefixed();
                    break;  // DI and EI: no interrupts to mask
                case 4:
                    if (y < 4) {
                        const uint16_t to = fetch16();
                        if (condition(y)) { push(pc_); pc_ = to; }
                    }
                    break;
                case 5:
                    if (!q) push(p == 3 ? uint16_t(r_[A] << 8 | r_[F]) : pair(p * 2));
                    else if (p == 0) {
                        const uint16_t to = fetch16();
                        push(pc_);
                        pc_ = to;
                    }
                    break;
                case 6: alu(y, fetch()); break;
                default: push(pc_); pc_ = uint16_t(rom_->load + y * 8);  // RST is moved for rips
            }
        }
    }
    void prefixed() {  // after CB: rotates and single bits
        const uint8_t op = fetch();
        const int x = op >> 6, y = (op >> 3) & 7, z = op & 7;
        if (x == 0) set(z, rotate(y, get(z)));
        else if (x == 1) setFlags(!(get(z) & (1 << y)), false, true, flag(kCarry));
        else if (x == 2) set(z, uint8_t(get(z) & ~(1 << y)));
        else set(z, uint8_t(get(z) | (1 << y)));
    }

    void run(uint16_t routine, int limit) {
        sp_ = rom_->stack;
        push(kReturn);
        pc_ = routine;
        for (int i = 0; i < limit && pc_ != kReturn; ++i) step();
    }

    std::shared_ptr<const Rom> rom_;
    std::array<uint8_t, 0x8000> ram_{};  // 0x8000 and up
    std::array<uint8_t, 0x80> high_{}, io_{};
    int bank_ = 1;
    uint8_t r_[8] = {};
    uint16_t pc_ = 0, sp_ = 0;

    Channel channel_[4];
    double sequencer_ = 0;
    int sequence_ = 0, sweepCount_ = 0;
    uint16_t noise_ = 0x7FFF;
};

}  // namespace

std::shared_ptr<const Module> parseGbs(const std::vector<uint8_t>& data) {
    if (data.size() < 0x70 || std::memcmp(data.data(), "GBS\x01", 4) != 0) return nullptr;
    auto le16 = [&](size_t at) { return uint16_t(data[at] | data[at + 1] << 8); };
    auto rom = std::make_shared<Rom>();
    rom->songs = std::max<int>(data[4], 1);
    rom->load = le16(6);
    rom->init = le16(8);
    rom->play = le16(10);
    rom->stack = le16(12);
    const uint8_t modulo = data[14], control = data[15];
    if (control & 4) {  // timed by the timer instead of the screen
        static const double kTimer[4] = {4096, 262144, 65536, 16384};
        rom->plays = kTimer[control & 3] * (control & 0x80 ? 2 : 1) / (256 - modulo);
    }
    if (data.size() == 0x70 || rom->load >= 0x8000 || data.size() > 4u << 20)
        throw std::runtime_error("This GBS file cannot be played");
    rom->data.assign(rom->load, 0);
    rom->data.insert(rom->data.end(), data.begin() + 0x70, data.end());
    rom->data.resize(std::max<size_t>((rom->data.size() + 0x3FFF) / 0x4000, 2) * 0x4000, 0);

    auto m = std::make_shared<Module>();
    m->format = "GBS";
    m->title = headerText(data, 0x10, 32);
    m->author = headerText(data, 0x30, 32);
    m->tracks = rom->songs;
    m->firstTrack = std::clamp(data[5] - 1, 0, rom->songs - 1);
    m->fade = true;
    m->seconds = [](int) { return kRipSeconds; };
    m->open = [rom](int rate, int track) { return std::make_unique<GbsTune>(rom, rate, track); };
    return m;
}

}  // namespace cw
