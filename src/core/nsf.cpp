// NSF: NES music as the program that played it. This runs that program on a
// 6502 and imitates the console's sound channels, and the extra chips that some
// cartridges carried.
#include <cmath>
#include <cstring>

#include "chiptune.hpp"
#include "nesapu.hpp"
#include "nesextra.hpp"
#include "vrc7.hpp"

namespace cw {
namespace {

constexpr uint16_t kReturn = 0x5000;  // nothing is mapped here: a routine that returns to it is done

enum Extra { kVrc6 = 1, kVrc7 = 2, kFds = 4, kMmc5 = 8, kN163 = 16, kS5b = 32 };

struct Rom {
    std::vector<uint8_t> data;  // whole 4 KB banks
    std::array<uint8_t, 8> banks{};
    uint16_t init = 0, play = 0;
    double plays = 60.1, clock = 1789773;
    int songs = 1, extra = 0;
};

std::vector<std::string> channelNames(int extra) {
    std::vector<std::string> names = {"Pulse 1", "Pulse 2", "Triangle", "Noise", "Samples"};
    if (extra & kVrc6) names.insert(names.end(), {"VRC6 pulse 1", "VRC6 pulse 2", "VRC6 saw"});
    if (extra & kVrc7)
        for (int i = 1; i <= 6; ++i) names.push_back("VRC7 FM " + std::to_string(i));
    if (extra & kFds) names.push_back("Disk System");
    if (extra & kMmc5) names.insert(names.end(), {"MMC5 pulse 1", "MMC5 pulse 2", "MMC5 samples"});
    if (extra & kN163)
        for (int i = 1; i <= 8; ++i) names.push_back("N163 " + std::to_string(i));
    if (extra & kS5b) names.insert(names.end(), {"5B square 1", "5B square 2", "5B square 3"});
    return names;
}

class NsfTune : public ChipTune {
public:
    NsfTune(std::shared_ptr<const Rom> rom, int rate, int song)
        : ChipTune(rate, int(channelNames(rom->extra).size()), rom->plays), rom_(std::move(rom)),
          names_(channelNames(rom_->extra)), bank_(rom_->banks) {
        gain_ = 0.22f;
        apu_.clock = rom_->clock;
        apu_.memory = [this](uint16_t at) { return read(at); };
        if (rom_->extra & kFds) {  // the disk's RAM, which programs may rewrite
            disk_.assign(0xA000, 0);
            for (int i = 0; i < 8; ++i) loadDisk(2 + i, rom_->banks[i]);
            loadDisk(0, rom_->banks[6]);
            loadDisk(1, rom_->banks[7]);
        }
        // Players may count on the channels being cleared and switched on.
        for (uint16_t at = 0x4000; at <= 0x4013; ++at) write(at, 0);
        write(0x4015, 0);
        write(0x4015, 0x0F);
        if (rom_->extra & kFds) write(0x408A, 0xE8);
        a_ = uint8_t(song);
        run(rom_->init, 5'000'000);  // some ten seconds of the console's time
    }

    std::string channelName(int c) const override { return names_[std::clamp(c, 0, int(names_.size()) - 1)]; }

protected:
    // At most four frames' worth, or a damaged file that asks for a thousand
    // calls a second would take longer to run than to listen to.
    void play() override { run(rom_->play, int(std::min(200'000.0, rom_->clock * 2 / std::max(rom_->plays, 1.0)))); }

    void chip(float* value, float*) override {
        apu_.render(value, rate_);
        value += 5;
        const double cycles = rom_->clock / rate_;
        if (rom_->extra & kVrc6) { vrc6_.render(value, cycles); value += 3; }
        if (rom_->extra & kVrc7) { vrc7_.render(value, Vrc7::kRate / rate_); value += 6; }
        if (rom_->extra & kFds) { fds_.render(value, cycles); value += 1; }
        if (rom_->extra & kMmc5) { mmc5_.render(value, cycles, rate_); value += 3; }
        if (rom_->extra & kN163) { n163_.render(value, cycles); value += 8; }
        if (rom_->extra & kS5b) s5b_.render(value, rom_->clock / 2, rate_);
    }

private:
    // --- memory
    void loadDisk(int slot, int bank) {  // slot 0 is 0x6000
        for (size_t i = 0; i < 4096; ++i) {
            const size_t from = size_t(bank) * 4096 + i;
            disk_[size_t(slot) * 4096 + i] = from < rom_->data.size() ? rom_->data[from] : 0;
        }
    }
    uint8_t read(uint16_t at) {
        if (at < 0x2000) return ram_[at & 0x7FF];
        if (at >= 0x6000 && !disk_.empty()) return disk_[at - 0x6000];
        if (at >= 0x8000) {
            const size_t offset = size_t(bank_[(at - 0x8000) >> 12]) * 4096 + (at & 0xFFF);
            return offset < rom_->data.size() ? rom_->data[offset] : 0;
        }
        if (at >= 0x6000) return work_[at - 0x6000];
        if (at == 0x4015) return apu_.status();
        if ((rom_->extra & kFds) && at >= 0x4040 && at <= 0x4092) return fds_.read(at);
        if ((rom_->extra & kN163) && at >= 0x4800 && at < 0x5000) return n163_.read();
        if ((rom_->extra & kMmc5) && at >= 0x5000) return mmc5_.read(at);
        return 0;
    }
    void write(uint16_t at, uint8_t v) {
        const int extra = rom_->extra;
        if (at < 0x2000) ram_[at & 0x7FF] = v;
        else if (at >= 0x4000 && at <= 0x4017) apu_.write(at, v);
        else if ((extra & kFds) && at >= 0x4040 && at <= 0x408A) fds_.write(at, v);
        else if ((extra & kN163) && at >= 0x4800 && at < 0x5000) n163_.write(v);
        else if (at >= 0x5FF8 && at <= 0x5FFF) {
            bank_[at - 0x5FF8] = v;
            if (!disk_.empty()) loadDisk(2 + at - 0x5FF8, v);
        } else if ((at == 0x5FF6 || at == 0x5FF7) && !disk_.empty()) loadDisk(at - 0x5FF6, v);
        else if ((extra & kMmc5) && at >= 0x5000 && at < 0x5FF6) mmc5_.write(at, v);
        else if (at >= 0x6000 && at < 0x8000 && disk_.empty()) work_[at - 0x6000] = v;
        else if (at >= 0x6000 && at < 0xE000 && !disk_.empty()) disk_[at - 0x6000] = v;
        else if (at >= 0x8000) {
            if ((extra & kVrc6) && at >= 0x9000 && at < 0xC000) vrc6_.write(at, v);
            if ((extra & kVrc7) && at == 0x9010) vrc7_.select(v);
            if ((extra & kVrc7) && at == 0x9030) vrc7_.write(v);
            if ((extra & kN163) && at >= 0xF800) n163_.address = v;
            if ((extra & kS5b) && at >= 0xC000 && at < 0xE000) square_ = v & 15;
            if ((extra & kS5b) && at >= 0xE000) s5b_.write(square_, v);
        }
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
    std::vector<std::string> names_;
    std::array<uint8_t, 8> bank_;
    std::array<uint8_t, 0x800> ram_{};
    std::array<uint8_t, 0x2000> work_{};
    std::vector<uint8_t> disk_;  // 0x6000 up, only for Disk System songs
    uint16_t pc_ = 0;
    uint8_t a_ = 0, x_ = 0, y_ = 0, s_ = 0xFF;
    bool carry_ = false, zero_ = false, interrupts_ = true, decimal_ = false, overflow_ = false, negative_ = false;

    NesApu apu_;
    Vrc6 vrc6_;
    Vrc7 vrc7_;
    FdsSound fds_;
    Mmc5Sound mmc5_;
    N163Sound n163_;
    Ay8910 s5b_;
    int square_ = 0;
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
    const bool pal = (data[0x7A] & 3) == 1;
    if (pal) rom->clock = 1662607;
    if (const int microseconds = le16(pal ? 0x78 : 0x6E)) rom->plays = 1e6 / microseconds;
    rom->extra = data[0x7B] & 0x3F;
    const bool disk = rom->extra & kFds;
    bool banked = false;
    for (int i = 0; i < 8; ++i) {
        rom->banks[i] = data[0x70 + i];
        banked = banked || rom->banks[i];
    }
    if (data.size() == 0x80 || load < (disk ? 0x6000 : 0x8000) || data.size() > 4u << 20)
        throw std::runtime_error("This NSF file cannot be played");
    const uint16_t base = disk && load < 0x8000 ? 0x6000 : 0x8000;
    const size_t pad = banked ? size_t(load & 0xFFF) : size_t(load - base);
    rom->data.assign(pad, 0);
    rom->data.insert(rom->data.end(), data.begin() + 0x80, data.end());
    rom->data.resize(std::max<size_t>((rom->data.size() + 4095) / 4096, 8) * 4096, 0);
    if (!banked)
        for (int i = 0; i < 8; ++i) rom->banks[i] = uint8_t(i + (base == 0x6000 ? 2 : 0));

    auto m = std::make_shared<Module>();
    m->format = "NSF";
    m->title = headerText(data, 0x0E, 32);
    m->author = headerText(data, 0x2E, 32);
    m->tracks = rom->songs;
    m->firstTrack = std::clamp(data[7] - 1, 0, rom->songs - 1);
    m->fade = m->guessed = true;
    m->seconds = [](int) { return kRipSeconds; };
    m->open = [rom](int rate, int track) { return std::make_unique<NsfTune>(rom, rate, track); };
    return m;
}

}  // namespace cw
