#include "chipexport.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>

#include "files.hpp"
#include "player.hpp"

namespace cw {
namespace {

constexpr int kRate = 44100, kFrame = kRate / 60;  // VGM counts in samples at 44100
constexpr double kNesClock = 1789773, kGbClock = 4194304, kPsgClock = 3579545, kFmClock = 7670453;
constexpr size_t kMostFrames = 60 * 60 * 30;       // half an hour

enum Chip : uint8_t { kNes, kGb, kPsg, kFm };
struct Write { uint8_t chip, port, reg, value; };
using Frames = std::vector<std::vector<Write>>;

double hzOf(double note) { return 440.0 * std::pow(2.0, (note - 69) / 12); }

// A level of 0..1 as a volume of 0..15, keeping anything audible above nothing.
int volume15(float loud) {
    return loud < 0.02f ? 0 : std::clamp(int(std::lround(loud * 1.2f * 15)), 1, 15);
}
// And as steps of so many decibels of quietening.
int quietening(float loud, double dbPerStep, int most) {
    if (loud <= 0) return most;
    return std::clamp(int(std::lround(-20 * std::log10(std::min(1.0, loud * 1.2)) / dbPerStep)), 0, most);
}

// Turns the synth's voices into register writes, one frame at a time.
class Driver {
public:
    explicit Driver(InstrumentSet set) : set_(set) {}

    std::vector<Write> start() {
        switch (set_) {
            case InstrumentSet::Famicom:
                put(kNes, 0, 0x15, 0x0F, true);
                for (int c = 0; c < 2; ++c) put(kNes, 0, c * 4 + 1, 0x08, true);  // no sweep
                break;
            case InstrumentSet::GameBoy:
                put(kGb, 0, 0x16, 0x80, true);
                put(kGb, 0, 0x14, 0x77, true);
                put(kGb, 0, 0x15, 0xFF, true);
                put(kGb, 0, 0x00, 0, true);
                break;
            case InstrumentSet::Genesis:
                put(kFm, 0, 0x22, 0, true);
                put(kFm, 0, 0x2B, 0, true);
                [[fallthrough]];
            default:
                for (int c = 0; c < 4; ++c) psg(uint8_t(0x9F | c << 5));
                break;
        }
        return std::move(out_);
    }

    std::vector<Write> frame(const Synth& synth) {
        std::vector<const Voice*> tones[2], drums;
        for (const Voice& v : synth.voices()) {
            if (v.stage == Voice::Stage::Off || v.silenced || v.wait > 0 || v.region || v.loud < 0.02f) continue;
            if (v.drum) drums.push_back(&v);
            else tones[usesSecond(set_, v.inst) ? 1 : 0].push_back(&v);
        }
        auto newest = [](const Voice* a, const Voice* b) { return a->serial > b->serial; };
        std::sort(drums.begin(), drums.end(), newest);

        std::array<const Voice*, kSlots> now{};
        for (int kind = 0; kind < 2; ++kind) place(tones[kind], range(kind), now);
        for (const Voice* v : drums) {
            const bool tonal = v->inst.pitch > 0 && v->inst.noise < 0.5f;
            int slot = -1;
            if (tonal) {  // on a tone channel if one is free, the way drivers borrow them
                const auto [from, to] = drumTones();
                for (int i = from; i < to; ++i)
                    if (!now[size_t(i)] && owner_[size_t(i)] == v->serial) slot = i;
                for (int i = to - 1; i >= from && slot < 0; --i)
                    if (!now[size_t(i)]) slot = i;
            }
            if (slot < 0 && !now[noiseSlot()]) slot = int(noiseSlot());
            if (slot >= 0) now[size_t(slot)] = v;
        }
        for (int slot = 0; slot < kSlots; ++slot) {
            const Voice* v = now[size_t(slot)];
            const bool fresh = v && owner_[size_t(slot)] != v->serial;
            if (v) play(slot, *v, synth.channel(v->channel), fresh);
            else if (owner_[size_t(slot)]) silence(slot);
            owner_[size_t(slot)] = v ? v->serial : 0;
        }
        return std::move(out_);
    }

private:
    // Slots: NES pulse, pulse, triangle, noise. Game Boy pulse, pulse, wave,
    // noise. PSG three squares and noise. The Genesis adds six FM channels.
    static constexpr int kSlots = 10, kFmSlot = 4;

    std::pair<int, int> range(int kind) const {
        if (set_ == InstrumentSet::Genesis) return kind ? std::pair{0, 0} : std::pair{kFmSlot, kSlots};
        if (set_ == InstrumentSet::MasterSystem) return kind ? std::pair{0, 0} : std::pair{0, 3};
        return kind ? std::pair{2, 3} : std::pair{0, 2};
    }
    std::pair<int, int> drumTones() const {
        if (set_ == InstrumentSet::Famicom || set_ == InstrumentSet::GameBoy) return {2, 3};
        return {0, 3};
    }
    static size_t noiseSlot() { return 3; }

    void place(const std::vector<const Voice*>& voices, std::pair<int, int> slots, std::array<const Voice*, kSlots>& now) {
        std::vector<const Voice*> waiting;
        for (const Voice* v : voices) {  // a note stays where it is
            int held = -1;
            for (int i = slots.first; i < slots.second; ++i)
                if (owner_[size_t(i)] == v->serial) held = i;
            if (held >= 0) now[size_t(held)] = v;
            else waiting.push_back(v);
        }
        size_t next = 0;
        for (int i = slots.first; i < slots.second && next < waiting.size(); ++i)
            if (!now[size_t(i)]) now[size_t(i)] = waiting[next++];
    }

    void put(Chip chip, uint8_t port, int reg, int value, bool always = false) {
        const int key = chip << 16 | port << 8 | reg;
        const auto found = registers_.find(key);
        if (!always && found != registers_.end() && found->second == value) return;
        registers_[key] = value;
        out_.push_back({uint8_t(chip), port, uint8_t(reg), uint8_t(value)});
    }
    void psg(uint8_t byte) { out_.push_back({kPsg, 0, 0, byte}); }
    void psgVolume(int c, int quiet) {
        if (psgQuiet_[size_t(c)] == quiet) return;
        psgQuiet_[size_t(c)] = quiet;
        psg(uint8_t(0x90 | c << 5 | quiet));
    }

    void silence(int slot) {
        if (set_ == InstrumentSet::Famicom) {
            if (slot == 2) put(kNes, 0, 0x08, 0x80);
            else put(kNes, 0, slot * 4, (registers_[slot * 4] & 0xC0) | 0x30);
        } else if (set_ == InstrumentSet::GameBoy) {
            static constexpr int kVolume[] = {0x02, 0x07, 0x0C, 0x11};
            put(kGb, 0, kVolume[slot], 0);
        } else if (slot < 4) {
            psgVolume(slot, 15);
        } else {
            const int c = slot - kFmSlot;
            put(kFm, 0, 0x28, c < 3 ? c : c + 1, true);
        }
    }

    void play(int slot, const Voice& v, const Channel& channel, bool fresh) {
        const Instrument& in = v.inst;
        const double hz = v.drum ? v.toneHz : hzOf(v.pitch);
        if (set_ == InstrumentSet::Famicom) return nes(slot, v, hz, fresh);
        if (set_ == InstrumentSet::GameBoy) return gameBoy(slot, v, hz, fresh);
        if (slot == 3) {  // the square-wave chip's noise: three speeds
            const int mode = 4 | (in.noiseHz > 5000 ? 0 : in.noiseHz > 2500 ? 1 : 2);
            if (fresh) psg(uint8_t(0xE0 | mode));
            psgVolume(3, quietening(v.loud, 2, 15));
        } else if (slot < 3) {
            double pitch = std::max(hz, 1.0);
            while (kPsgClock / (32 * pitch) > 1023) pitch *= 2;  // too low for it: an octave up
            const int period = std::clamp(int(std::lround(kPsgClock / (32 * pitch))), 1, 1023);
            if (fresh || psgPeriod_[size_t(slot)] != period) {
                psgPeriod_[size_t(slot)] = period;
                psg(uint8_t(0x80 | slot << 5 | (period & 15)));
                psg(uint8_t(period >> 4));
            }
            psgVolume(slot, quietening(v.loud, 2, 15));
        } else {
            fm(slot - kFmSlot, v, channel, hz, fresh);
        }
    }

    static int dutyOf(const Voice& v) {
        const int wave = v.inst.strikeWave >= 0 && v.age < v.inst.strikeTime ? v.inst.strikeWave : v.inst.wave;
        return wave == kPulse12 ? 0 : wave == kPulse25 ? 1 : 2;
    }

    void nes(int slot, const Voice& v, double hz, bool fresh) {
        const int base = slot * 4;
        if (slot == 3) {
            int best = 0;
            for (int i = 1; i < 16; ++i)
                if (std::abs(kNesClock / kNoise[i] - v.inst.noiseHz) < std::abs(kNesClock / kNoise[best] - v.inst.noiseHz)) best = i;
            put(kNes, 0, base, 0x30 | volume15(v.loud));
            put(kNes, 0, base + 2, (v.inst.shortNoise ? 0x80 : 0) | best);
            if (fresh) put(kNes, 0, base + 3, 0, true);
            return;
        }
        const bool triangle = slot == 2;
        const int period = std::clamp(int(std::lround(kNesClock / ((triangle ? 32 : 16) * std::max(hz, 1.0)))) - 1,
                                      triangle ? 2 : 8, 2047);
        if (triangle) put(kNes, 0, base, 0xFF);
        else put(kNes, 0, base, dutyOf(v) << 6 | 0x30 | volume15(v.loud));
        put(kNes, 0, base + 2, period & 255);
        // Writing the high part restarts the wave, so only when it must change.
        put(kNes, 0, base + 3, period >> 8, fresh);
    }

    void gameBoy(int slot, const Voice& v, double hz, bool fresh) {
        if (slot == 3) {
            int code = 0;
            double nearest = 1e12;
            for (int shift = 0; shift < 14; ++shift)
                for (int divisor = 0; divisor < 8; ++divisor) {
                    const double rate = 524288.0 / (divisor ? divisor : 0.5) / (2 << shift);
                    if (const double off = std::abs(rate - v.inst.noiseHz); off < nearest)
                        nearest = off, code = shift << 4 | divisor;
                }
            const int level = volume15(v.loud) << 4;
            const bool changed = fresh || registers_[kGb << 16 | 0x11] != level;
            put(kGb, 0, 0x11, level);
            put(kGb, 0, 0x12, code | (v.inst.shortNoise ? 8 : 0));
            if (changed) put(kGb, 0, 0x13, 0x80, true);
            return;
        }
        const bool wave = slot == 2;
        const int number = std::clamp(2048 - int(std::lround((wave ? 65536.0 : 131072.0) / std::max(hz, 1.0))), 0, 2047);
        if (wave) {
            if (waveLoaded_ != v.inst.wave) {
                waveLoaded_ = v.inst.wave;
                put(kGb, 0, 0x0A, 0, true);  // off while the wave is written
                const Wave& w = cw::wave(v.inst.wave);
                for (int i = 0; i < 16; ++i)
                    put(kGb, 0, 0x20 + i, ((w[size_t(2 * i)] + 128) >> 4) << 4 | (w[size_t(2 * i + 1)] + 128) >> 4, true);
                put(kGb, 0, 0x0A, 0x80, true);
                fresh = true;
            }
            const int level = volume15(v.loud);  // the wave channel has only three
            put(kGb, 0, 0x0C, level > 8 ? 0x20 : level > 4 ? 0x40 : level ? 0x60 : 0);
            put(kGb, 0, 0x0D, number & 255);
            put(kGb, 0, 0x0E, number >> 8 | (fresh ? 0x80 : 0), fresh);
            return;
        }
        const int base = slot ? 0x05 : 0x00;  // NR1x and NR2x
        const int level = volume15(v.loud) << 4;
        const bool changed = fresh || registers_[kGb << 16 | (base + 2)] != level;
        put(kGb, 0, base + 1, dutyOf(v) << 6);
        put(kGb, 0, base + 2, level);
        put(kGb, 0, base + 3, number & 255);
        // A new volume is only taken up when the note is struck again.
        put(kGb, 0, base + 4, number >> 8 | (changed ? 0x80 : 0), changed);
    }

    void fm(int c, const Voice& v, const Channel& channel, double hz, bool fresh) {
        const Patch& p = patch(v.inst.source);
        const uint8_t port = uint8_t(c / 3);
        const int at = c % 3, key = c < 3 ? c : c + 1;
        const float bright = float((0.85 + 0.65 * v.velocity) * std::clamp(std::pow(400 / hz, 0.3), 0.35, 1.3));
        float levels[4];
        operatorLevels(p, v.age, bright, levels);
        static constexpr int kSlotOf[4] = {0, 2, 1, 3};  // the chip holds them crossed over
        static constexpr uint8_t kCarriers[8] = {8, 8, 8, 8, 10, 14, 14, 15};
        if (fresh) {
            put(kFm, 0, 0x28, key, true);
            const float first = std::max(levels[0], 0.001f);
            const int feedback = p.feedback > 0 ? std::clamp(int(std::lround(6 + std::log2(4 * p.feedback / first))), 0, 7) : 0;
            put(kFm, port, 0xB0 + at, feedback << 3 | (p.algorithm & 7));
            put(kFm, port, 0xB4 + at, channel.pan < 43 ? 0x80 : channel.pan > 85 ? 0x40 : 0xC0);
            for (int i = 0; i < 4; ++i) {
                const int reg = kSlotOf[i] * 4 + at;
                const float multiple = p.op[i].multiple;
                put(kFm, port, 0x30 + reg, multiple < 0.75f ? 0 : std::min(15, int(std::lround(multiple))));
                put(kFm, port, 0x50 + reg, 31);    // the envelope is flat: levels are set as it goes
                put(kFm, port, 0x60 + reg, 0);
                put(kFm, port, 0x70 + reg, 0);
                put(kFm, port, 0x80 + reg, 0x0F);
                put(kFm, port, 0x90 + reg, 0);
            }
        }
        for (int i = 0; i < 4; ++i) {
            const bool carrier = kCarriers[p.algorithm & 7] >> i & 1;
            // A modulator at full level swings the phase by four cycles.
            // Several carriers together are turned down, as ChipWrite's own FM does.
            int sounding = 0;
            for (int k = 0; k < 4; ++k) sounding += kCarriers[p.algorithm & 7] >> k & 1;
            const int quiet = carrier ? quietening(levels[i] * v.loud / std::sqrt(float(sounding)), 0.75, 127)
                                      : std::clamp(int(std::lround(-20 * std::log10(std::max(levels[i], 1e-6f) / 4) / 0.75)), 0, 127);
            put(kFm, port, 0x40 + kSlotOf[i] * 4 + at, quiet);
        }
        int block = 0;
        double number = hz * 1048576 * 144 / kFmClock * 2;
        while (number >= 1288 && block < 7) number /= 2, ++block;
        const int f = std::min(2047, int(std::lround(number)));
        if (fresh || fmPitch_[size_t(c)] != (block << 11 | f)) {
            fmPitch_[size_t(c)] = block << 11 | f;
            put(kFm, port, 0xA4 + at, block << 3 | f >> 8, true);
            put(kFm, port, 0xA0 + at, f & 255, true);
        }
        if (fresh) put(kFm, 0, 0x28, 0xF0 | key, true);
    }

    static constexpr int kNoise[16] = {4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
    InstrumentSet set_;
    std::vector<Write> out_;
    std::map<int, int> registers_;
    std::array<uint64_t, kSlots> owner_{};
    std::array<int, 4> psgQuiet_{-1, -1, -1, -1};
    std::array<int, 3> psgPeriod_{};
    std::array<int, 6> fmPitch_{};
    int waveLoaded_ = -1;
};

Frames capture(std::shared_ptr<const Song> song, const Synth& source) {
    if (!song || song->module) throw std::runtime_error("Only MIDI songs can be written for a sound chip");
    Settings s = source.settings();
    s.engine = Engine::Wavetable;
    s.hardwareLimits = true;
    s.detuneCents = 0;
    s.drums = matchingDrums(s.instruments);
    s.pack.reset();
    Player player(kRate);
    player.synth.copySetup(source);
    player.synth.setSettings(s);
    for (int c = 0; c < kChannels; ++c) player.synth.setChannelEngine(c, -1);
    player.load(std::move(song));
    player.speed = s.tempo;
    player.play();

    Driver driver(s.instruments);
    Frames frames{driver.start()};
    std::vector<float> sound(kFrame * 2);
    while (player.playing() && frames.size() < kMostFrames) {
        player.render(sound.data(), kFrame);
        auto writes = driver.frame(player.synth);
        frames.back().insert(frames.back().end(), writes.begin(), writes.end());
        frames.emplace_back();
    }
    return frames;
}

void put32(std::vector<uint8_t>& out, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> (8 * i));
}

// UTF-8 to UTF-16, as the tag wants it.
void addWide(std::vector<uint8_t>& out, const std::string& text) {
    auto unit = [&](uint32_t u) { out.push_back(uint8_t(u)); out.push_back(uint8_t(u >> 8)); };
    for (size_t i = 0; i < text.size();) {
        const uint8_t lead = uint8_t(text[i]);
        const int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
        uint32_t c = more ? lead & (0x3F >> more) : lead < 0x80 ? lead : '?';
        for (int k = 1; k <= more && i + size_t(k) < text.size(); ++k) c = c << 6 | (uint8_t(text[i + size_t(k)]) & 63);
        i += size_t(more) + 1;
        if (c >= 0x10000) {
            unit(0xD800 + ((c - 0x10000) >> 10));
            unit(0xDC00 + (c & 0x3FF));
        } else if (c) {
            unit(c);
        }
    }
    unit(0);
}

std::string titleOf(const Song& song) {  // only if it is UTF-8 already
    for (size_t i = 0; i < song.title.size();) {
        const uint8_t lead = uint8_t(song.title[i]);
        const int more = lead < 0x80 ? 0 : (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : (lead & 0xF8) == 0xF0 ? 3 : -1;
        if (more < 0 || i + size_t(more) >= song.title.size()) return {};
        for (int k = 1; k <= more; ++k)
            if ((uint8_t(song.title[i + size_t(k)]) & 0xC0) != 0x80) return {};
        i += size_t(more) + 1;
    }
    return song.title;
}

}  // namespace

bool canExportVgm(const Settings& s) {
    return s.instruments == InstrumentSet::Famicom || s.instruments == InstrumentSet::GameBoy ||
           s.instruments == InstrumentSet::MasterSystem || s.instruments == InstrumentSet::Genesis;
}

bool canExportNsf(const Settings& s) { return s.instruments == InstrumentSet::Famicom; }

std::vector<uint8_t> makeVgm(std::shared_ptr<const Song> song, const Synth& source) {
    const Settings& s = source.settings();
    if (!canExportVgm(s))
        throw std::runtime_error("VGM export needs the Famicom, Game Boy, Master System or Genesis set");
    const std::string title = titleOf(song ? *song : Song{});
    const Frames frames = capture(std::move(song), source);

    std::vector<uint8_t> out(0x100, 0);
    put32(out, 0x00, 0x206D6756);  // "Vgm "
    put32(out, 0x08, 0x171);
    if (s.instruments == InstrumentSet::MasterSystem || s.instruments == InstrumentSet::Genesis) {
        put32(out, 0x0C, uint32_t(kPsgClock));
        out[0x28] = 9;   // the noise register's taps
        out[0x2A] = 16;  // and width
    }
    if (s.instruments == InstrumentSet::Genesis) put32(out, 0x2C, uint32_t(kFmClock));
    if (s.instruments == InstrumentSet::GameBoy) put32(out, 0x80, uint32_t(kGbClock));
    if (s.instruments == InstrumentSet::Famicom) put32(out, 0x84, uint32_t(kNesClock));
    put32(out, 0x24, 60);
    put32(out, 0x34, 0x100 - 0x34);
    for (const auto& frame : frames) {
        for (const Write& w : frame) {
            switch (w.chip) {
                case kNes: out.insert(out.end(), {0xB4, w.reg, w.value}); break;
                case kGb: out.insert(out.end(), {0xB3, w.reg, w.value}); break;
                case kPsg: out.insert(out.end(), {0x50, w.value}); break;
                default: out.insert(out.end(), {uint8_t(0x52 + w.port), w.reg, w.value}); break;
            }
        }
        out.push_back(0x62);  // a sixtieth of a second
    }
    out.push_back(0x66);
    put32(out, 0x18, uint32_t(frames.size() * kFrame));

    std::vector<uint8_t> tag;  // track, game, system, author, each in two languages; date, converter, notes
    for (const std::string& text : {title, std::string(), std::string(), std::string(), std::string(), std::string(),
                                    std::string(), std::string(), std::string(), std::string("ChipWrite"), std::string()})
        addWide(tag, text);
    put32(out, 0x14, uint32_t(out.size() - 0x14));
    out.insert(out.end(), {'G', 'd', '3', ' ', 0, 1, 0, 0, 0, 0, 0, 0});
    put32(out, out.size() - 4, uint32_t(tag.size()));
    out.insert(out.end(), tag.begin(), tag.end());
    put32(out, 0x04, uint32_t(out.size() - 4));
    return out;
}

std::vector<uint8_t> makeNsf(std::shared_ptr<const Song> song, const Synth& source) {
    if (!canExportNsf(source.settings())) throw std::runtime_error("NSF export needs the Famicom set");
    const std::string title = titleOf(song ? *song : Song{});
    const Frames frames = capture(std::move(song), source);

    // The data: for each frame a count, then that many pairs of register and
    // value; 255 ends it.
    std::vector<uint8_t> data;
    for (const auto& frame : frames) {
        const size_t count = std::min<size_t>(frame.size(), 120);
        data.push_back(uint8_t(count));
        for (size_t i = 0; i < count; ++i) data.insert(data.end(), {frame[i].reg, frame[i].value});
    }
    data.push_back(0xFF);
    if (data.size() > 255 * 4096) throw std::runtime_error("The song is too long for an NSF file");

    // The player, written for the console's 6502. It reads the data through the
    // bank at $9000, moving to the next 4 KB when it runs off the end.
    static constexpr uint8_t kPlayer[] = {
        // $8000, init: channels on, then the data's start
        0xA9, 0x0F, 0x8D, 0x15, 0x40, 0xA9, 0x00, 0x85, 0x00, 0xA9, 0x90, 0x85, 0x01, 0xA9, 0x01, 0x85, 0x02,
        0x8D, 0xF9, 0x5F, 0x60,
        // $8015, play: one frame's writes
        0xA0, 0x00, 0xB1, 0x00, 0xC9, 0xFF, 0xF0, 0x19, 0x20, 0x37, 0x80, 0xAA, 0xF0, 0x13, 0x20, 0x37, 0x80, 0x48,
        0x20, 0x37, 0x80, 0x85, 0x05, 0x68, 0xA8, 0xA5, 0x05, 0x99, 0x00, 0x40, 0xCA, 0xD0, 0xED, 0x60,
        // $8037, the next byte of data
        0xA0, 0x00, 0xB1, 0x00, 0x48, 0xE6, 0x00, 0xD0, 0x13, 0xE6, 0x01, 0xA5, 0x01, 0xC9, 0xA0, 0xD0, 0x0B,
        0xA9, 0x90, 0x85, 0x01, 0xE6, 0x02, 0xA5, 0x02, 0x8D, 0xF9, 0x5F, 0x68, 0x60};

    std::vector<uint8_t> out(0x80 + 4096, 0);
    const uint8_t magic[] = {'N', 'E', 'S', 'M', 0x1A, 1, 1, 1, 0x00, 0x80, 0x00, 0x80, 0x15, 0x80};
    std::copy(std::begin(magic), std::end(magic), out.begin());
    auto text = [&](size_t at, const std::string& value) {
        std::copy_n(value.begin(), std::min<size_t>(value.size(), 31), out.begin() + ptrdiff_t(at));
    };
    text(0x0E, title);
    out[0x6E] = 16666 & 255;  // microseconds between calls
    out[0x6F] = 16666 >> 8;
    for (int i = 0; i < 8; ++i) out[0x70 + size_t(i)] = uint8_t(i);
    out[0x78] = 19997 & 255;
    out[0x79] = 19997 >> 8;
    std::copy(std::begin(kPlayer), std::end(kPlayer), out.begin() + 0x80);
    out.insert(out.end(), data.begin(), data.end());
    out.resize(0x80 + (out.size() - 0x80 + 4095) / 4096 * 4096, 0);
    return out;
}

void exportChip(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path) {
    std::string ending = utf8Path.size() > 4 ? utf8Path.substr(utf8Path.size() - 4) : std::string();
    for (char& c : ending)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    const std::vector<uint8_t> data = ending == ".nsf" ? makeNsf(std::move(song), source) : makeVgm(std::move(song), source);
    if (!replaceFile(utf8Path, std::string(data.begin(), data.end())))
        throw std::runtime_error("Cannot write " + utf8Path);
}

}  // namespace cw
