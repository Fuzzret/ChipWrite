// NSF: NES music as the program that played it. This runs that program on a
// 6502 and imitates the console's five sound channels. Extra sound chips that
// some cartridges carried (VRC6, FDS and the like) are not imitated.
#include <cmath>
#include <cstring>

#include "chiptune.hpp"

namespace cw {
namespace {

constexpr double kClock = 1789773;  // NTSC
constexpr uint16_t kReturn = 0x5000;  // nothing is mapped here: a routine that returns to it is done

struct Rom {
    std::vector<uint8_t> data;  // whole 4 KB banks
    std::array<uint8_t, 8> banks{};
    uint16_t init = 0, play = 0;
    double plays = 60.1;
    int songs = 1;
};

const uint8_t kLengths[32] = {10, 254, 20, 2,  40, 4,  80, 6,  160, 8,  60, 10, 14, 12, 26, 14,
                              12, 16,  24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
const int kNoisePeriods[16] = {4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
const int kDmcPeriods[16] = {428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54};

struct Envelope {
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

struct Pulse {
    Envelope envelope;
    int duty = 0, timer = 0, length = 0, sweepPeriod = 0, sweepShift = 0, sweepCount = 0;
    bool sweep = false, negate = false, reload = false, enabled = false;
    double phase = 0;
    int target(bool first) const {
        const int change = timer >> sweepShift;
        return negate ? timer - change - (first ? 1 : 0) : timer + change;
    }
};

class NsfTune : public ChipTune {
public:
    NsfTune(std::shared_ptr<const Rom> rom, int rate, int song)
        : ChipTune(rate, 5, rom->plays), rom_(std::move(rom)), bank_(rom_->banks) {
        gain_ = 0.22f;
        a_ = uint8_t(song);
        run(rom_->init, 20'000'000);
    }

    std::string channelName(int c) const override {
        static const char* const kNames[] = {"Pulse 1", "Pulse 2", "Triangle", "Noise", "Samples"};
        return kNames[std::clamp(c, 0, 4)];
    }

protected:
    void play() override { run(rom_->play, 200'000); }

    void chip(float* value, float*) override {
        frame_ += 240.0 / rate_;
        while (frame_ >= 1) {
            frame_ -= 1;
            quarter();
        }
        for (int i = 0; i < 2; ++i) {
            Pulse& p = pulse_[i];
            p.phase += kClock / (16.0 * (p.timer + 1)) / rate_;
            p.phase -= std::floor(p.phase);
            static const double kDuty[4] = {0.125, 0.25, 0.5, 0.75};
            const bool silent = !p.length || p.timer < 8 || p.target(i == 0) > 0x7FF;
            value[i] = silent || p.phase >= kDuty[p.duty] ? 0 : p.envelope.level() / 15.0f;
        }
        if (triangleLength_ && linear_ && triangleTimer_ >= 2) {
            trianglePhase_ += kClock / (32.0 * (triangleTimer_ + 1)) / rate_;
            trianglePhase_ -= std::floor(trianglePhase_);
        }
        const int step = int(trianglePhase_ * 32) & 31;
        value[2] = (step < 16 ? 15 - step : step - 16) / 15.0f;  // held when stopped

        noiseClock_ += kClock / kNoisePeriods[noisePeriod_] / rate_;
        float sum = 0;
        int count = 0;
        for (; noiseClock_ >= 1; noiseClock_ -= 1, ++count) {
            const int bit = (shift_ ^ (shift_ >> (noiseShort_ ? 6 : 1))) & 1;
            shift_ = uint16_t(shift_ >> 1 | bit << 14);
            sum += shift_ & 1 ? 0 : 1;
        }
        const float noise = count ? sum / count : (shift_ & 1 ? 0.0f : 1.0f);
        value[3] = noiseLength_ ? noise * noiseEnvelope_.level() / 15.0f * 0.7f : 0;

        dmcClock_ += kClock / kDmcPeriods[dmcRate_] / rate_;
        for (; dmcClock_ >= 1; dmcClock_ -= 1) sampleBit();
        value[4] = dmcLevel_ / 127.0f;
    }

private:
    // --- the sound chip
    void quarter() {
        const bool half = (quarters_++ & 1) == 0;
        for (auto& p : pulse_) p.envelope.clock();
        noiseEnvelope_.clock();
        if (linearReload_) linear_ = linearValue_;
        else if (linear_) --linear_;
        if (!triangleControl_) linearReload_ = false;
        if (!half) return;
        for (int i = 0; i < 2; ++i) {
            Pulse& p = pulse_[i];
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
            dmcByte_ = read(dmcAddress_);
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

    void apu(uint16_t at, uint8_t v) {
        if (at < 0x4008) {
            Pulse& p = pulse_[(at >> 2) & 1];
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
                    if (p.enabled) p.length = kLengths[v >> 3];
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
                if (triangleEnabled_) triangleLength_ = kLengths[v >> 3];
                linearReload_ = true;
                break;
            case 0x400C: noiseEnvelope_.write(v); break;
            case 0x400E: noiseShort_ = v & 0x80; noisePeriod_ = v & 15; break;
            case 0x400F:
                if (noiseEnabled_) noiseLength_ = kLengths[v >> 3];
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

    // --- memory
    uint8_t read(uint16_t at) {
        if (at < 0x2000) return ram_[at & 0x7FF];
        if (at >= 0x8000) {
            const size_t offset = size_t(bank_[(at - 0x8000) >> 12]) * 4096 + (at & 0xFFF);
            return offset < rom_->data.size() ? rom_->data[offset] : 0;
        }
        if (at >= 0x6000) return work_[at - 0x6000];
        if (at == 0x4015)
            return uint8_t((pulse_[0].length > 0) | (pulse_[1].length > 0) << 1 | (triangleLength_ > 0) << 2 |
                           (noiseLength_ > 0) << 3 | (dmcLeft_ > 0) << 4);
        return 0;
    }
    void write(uint16_t at, uint8_t v) {
        if (at < 0x2000) ram_[at & 0x7FF] = v;
        else if (at >= 0x4000 && at <= 0x4017) apu(at, v);
        else if (at >= 0x5FF8 && at <= 0x5FFF) bank_[at - 0x5FF8] = v;
        else if (at >= 0x6000 && at < 0x8000) work_[at - 0x6000] = v;
    }

    // --- the processor
    uint8_t fetch() { return read(pc_++); }
    uint16_t fetch16() { const uint8_t low = fetch(); return uint16_t(low | fetch() << 8); }
    uint16_t pointer(uint8_t zero) { return uint16_t(read(zero) | read(uint8_t(zero + 1)) << 8); }
    void push(uint8_t v) { write(uint16_t(0x100 + s_--), v); }
    uint8_t pop() { return read(uint16_t(0x100 + ++s_)); }
    void nz(uint8_t v) { zero_ = !v; negative_ = v & 0x80; }
    uint8_t flags() const {
        return uint8_t(int(carry_) | zero_ << 1 | interrupts_ << 2 | decimal_ << 3 | 0x30 | overflow_ << 6 | negative_ << 7);
    }
    void setFlags(uint8_t p) {
        carry_ = p & 1;
        zero_ = p & 2;
        interrupts_ = p & 4;
        decimal_ = p & 8;
        overflow_ = p & 64;
        negative_ = p & 128;
    }
    void add(uint8_t v) {  // the NES processor has no decimal mode
        const int sum = a_ + v + carry_;
        overflow_ = ~(a_ ^ v) & (a_ ^ sum) & 0x80;
        carry_ = sum > 0xFF;
        a_ = uint8_t(sum);
        nz(a_);
    }
    void compare(uint8_t r, uint8_t v) { carry_ = r >= v; nz(uint8_t(r - v)); }
    void branch(bool taken) {
        const int8_t by = int8_t(fetch());
        if (taken) pc_ = uint16_t(pc_ + by);
    }
    // Address of the operand in the usual column layout of the instruction set.
    uint16_t address(uint8_t op) {
        switch (op & 0x1F) {
            case 0x01: case 0x03: return pointer(uint8_t(fetch() + x_));
            case 0x04: case 0x05: case 0x06: case 0x07: return fetch();
            case 0x0C: case 0x0D: case 0x0E: case 0x0F: return fetch16();
            case 0x11: case 0x13: return uint16_t(pointer(fetch()) + y_);
            case 0x14: case 0x15: return uint8_t(fetch() + x_);
            case 0x16: case 0x17: return uint8_t(fetch() + ((op & 0xC0) == 0x80 ? y_ : x_));
            case 0x19: case 0x1B: return uint16_t(fetch16() + y_);
            case 0x1C: case 0x1D: return uint16_t(fetch16() + x_);
            case 0x1E: case 0x1F: return uint16_t(fetch16() + ((op & 0xC0) == 0x80 ? y_ : x_));
            default: return pc_++;  // immediate
        }
    }
    uint8_t shift(uint8_t op, uint8_t v) {  // ASL, ROL, LSR, ROR
        const int kind = op >> 5;
        const bool in = carry_;
        carry_ = kind < 2 ? (v & 0x80) != 0 : (v & 1) != 0;
        if (kind == 0) v = uint8_t(v << 1);
        else if (kind == 1) v = uint8_t(v << 1 | (in ? 1 : 0));
        else if (kind == 2) v = uint8_t(v >> 1);
        else v = uint8_t(v >> 1 | (in ? 0x80 : 0));
        nz(v);
        return v;
    }

    void step() {
        const uint8_t op = fetch();
        switch (op) {
            case 0x00: pc_ = kReturn; return;  // BRK: players never mean to
            case 0x20: {
                const uint16_t to = fetch16(), back = uint16_t(pc_ - 1);
                push(uint8_t(back >> 8));
                push(uint8_t(back));
                pc_ = to;
                return;
            }
            case 0x40: setFlags(pop()); { const uint8_t low = pop(); pc_ = uint16_t(low | pop() << 8); } return;
            case 0x60: { const uint8_t low = pop(); pc_ = uint16_t((low | pop() << 8) + 1); } return;
            case 0x4C: pc_ = fetch16(); return;
            case 0x6C: {
                const uint16_t at = fetch16();
                const uint16_t high = uint16_t((at & 0xFF00) | ((at + 1) & 0xFF));
                pc_ = uint16_t(read(at) | read(high) << 8);
                return;
            }
            case 0x08: push(flags()); return;
            case 0x28: setFlags(pop()); return;
            case 0x48: push(a_); return;
            case 0x68: a_ = pop(); nz(a_); return;
            case 0x10: branch(!negative_); return;
            case 0x30: branch(negative_); return;
            case 0x50: branch(!overflow_); return;
            case 0x70: branch(overflow_); return;
            case 0x90: branch(!carry_); return;
            case 0xB0: branch(carry_); return;
            case 0xD0: branch(!zero_); return;
            case 0xF0: branch(zero_); return;
            case 0x18: carry_ = false; return;
            case 0x38: carry_ = true; return;
            case 0x58: interrupts_ = false; return;
            case 0x78: interrupts_ = true; return;
            case 0xB8: overflow_ = false; return;
            case 0xD8: decimal_ = false; return;
            case 0xF8: decimal_ = true; return;
            case 0x88: nz(--y_); return;
            case 0xC8: nz(++y_); return;
            case 0xCA: nz(--x_); return;
            case 0xE8: nz(++x_); return;
            case 0xA8: y_ = a_; nz(y_); return;
            case 0x98: a_ = y_; nz(a_); return;
            case 0xAA: x_ = a_; nz(x_); return;
            case 0x8A: a_ = x_; nz(a_); return;
            case 0x9A: s_ = x_; return;
            case 0xBA: x_ = s_; nz(x_); return;
            case 0xEA: return;
            case 0x24: case 0x2C: {
                const uint8_t v = read(address(op));
                zero_ = !(a_ & v);
                negative_ = v & 0x80;
                overflow_ = v & 0x40;
                return;
            }
            case 0x84: case 0x8C: case 0x94: write(address(op), y_); return;
            case 0xA0: case 0xA4: case 0xAC: case 0xB4: case 0xBC: y_ = read(address(op)); nz(y_); return;
            case 0xC0: case 0xC4: case 0xCC: compare(y_, read(address(op))); return;
            case 0xE0: case 0xE4: case 0xEC: compare(x_, read(address(op))); return;
            default: break;
        }
        const int group = op & 3, kind = op >> 5;
        if (group == 1) {  // ORA AND EOR ADC STA LDA CMP SBC
            const uint16_t at = address(op);
            if (kind == 4) {
                if (op != 0x89) write(at, a_);
                return;
            }
            const uint8_t v = read(at);
            if (kind == 0) nz(a_ |= v);
            else if (kind == 1) nz(a_ &= v);
            else if (kind == 2) nz(a_ ^= v);
            else if (kind == 3) add(v);
            else if (kind == 5) nz(a_ = v);
            else if (kind == 6) compare(a_, v);
            else add(uint8_t(~v));
            return;
        }
        if (group == 2) {  // ASL ROL LSR ROR STX LDX DEC INC
            const int mode = (op >> 2) & 7;
            if (mode == 6 || (mode == 4) || (mode == 0 && kind < 4)) return;  // unofficial
            if (mode == 2 && kind < 4) {
                a_ = shift(op, a_);
                return;
            }
            const uint16_t at = address(op);
            if (kind == 4) write(at, x_);
            else if (kind == 5) nz(x_ = read(at));
            else {
                uint8_t v = read(at);
                if (kind < 4) v = shift(op, v);
                else nz(v = uint8_t(v + (kind == 6 ? -1 : 1)));
                write(at, v);
            }
            return;
        }
        // Unofficial instructions: step over their operands.
        const int mode = op & 0x1F;
        if (mode == 0x0C || mode == 0x0F || mode == 0x19 || mode == 0x1B || mode == 0x1C || mode == 0x1F) pc_ += 2;
        else if (mode != 0x08 && mode != 0x0A && mode != 0x1A && mode != 0x18) pc_ += 1;
    }

    // Calls a routine and waits for it to return, within a limit.
    void run(uint16_t routine, int limit) {
        s_ = 0xFF;
        push(uint8_t((kReturn - 1) >> 8));
        push(uint8_t((kReturn - 1) & 0xFF));
        pc_ = routine;
        for (int i = 0; i < limit && pc_ != kReturn; ++i) step();
    }

    std::shared_ptr<const Rom> rom_;
    std::array<uint8_t, 8> bank_;
    std::array<uint8_t, 0x800> ram_{};
    std::array<uint8_t, 0x2000> work_{};
    uint16_t pc_ = 0;
    uint8_t a_ = 0, x_ = 0, y_ = 0, s_ = 0xFF;
    bool carry_ = false, zero_ = false, interrupts_ = true, decimal_ = false, overflow_ = false, negative_ = false;

    Pulse pulse_[2];
    int triangleTimer_ = 0, triangleLength_ = 0, linear_ = 0, linearValue_ = 0;
    bool triangleControl_ = false, linearReload_ = false, triangleEnabled_ = false;
    double trianglePhase_ = 0;
    Envelope noiseEnvelope_;
    int noisePeriod_ = 0, noiseLength_ = 0;
    bool noiseShort_ = false, noiseEnabled_ = false;
    uint16_t shift_ = 1;
    double noiseClock_ = 0, dmcClock_ = 0, frame_ = 0;
    int dmcRate_ = 0, dmcLevel_ = 0, dmcBits_ = 0, dmcByte_ = 0, dmcStart_ = 0, dmcSize_ = 0, dmcLeft_ = 0;
    uint16_t dmcAddress_ = 0xC000;
    bool dmcLoop_ = false;
    int quarters_ = 0;
};

}  // namespace

std::shared_ptr<const Module> parseNsf(const std::vector<uint8_t>& data) {
    if (data.size() < 0x80 || std::memcmp(data.data(), "NESM\x1A", 5) != 0) return nullptr;
    auto le16 = [&](size_t at) { return uint16_t(data[at] | data[at + 1] << 8); };
    auto rom = std::make_shared<Rom>();
    const uint16_t load = le16(8);
    rom->init = le16(10);
    rom->play = le16(12);
    rom->songs = std::max<int>(data[6], 1);
    if (const int microseconds = le16(0x6E)) rom->plays = 1e6 / microseconds;
    bool banked = false;
    for (int i = 0; i < 8; ++i) {
        rom->banks[i] = data[0x70 + i];
        banked = banked || rom->banks[i];
    }
    if (data.size() == 0x80 || load < 0x8000 || data.size() > 4u << 20)
        throw std::runtime_error("This NSF file cannot be played");
    const size_t pad = banked ? size_t(load & 0xFFF) : size_t(load - 0x8000);
    rom->data.assign(pad, 0);
    rom->data.insert(rom->data.end(), data.begin() + 0x80, data.end());
    rom->data.resize(std::max<size_t>((rom->data.size() + 4095) / 4096, 8) * 4096, 0);
    if (!banked)
        for (int i = 0; i < 8; ++i) rom->banks[i] = uint8_t(i);

    auto m = std::make_shared<Module>();
    m->format = data[0x7B] ? "NSF (extra chip channels not played)" : "NSF";
    m->title = headerText(data, 0x0E, 32);
    m->author = headerText(data, 0x2E, 32);
    m->tracks = rom->songs;
    m->firstTrack = std::clamp(data[7] - 1, 0, rom->songs - 1);
    m->fade = true;
    m->seconds = [](int) { return kRipSeconds; };
    m->open = [rom](int rate, int track) { return std::make_unique<NsfTune>(rom, rate, track); };
    return m;
}

}  // namespace cw
