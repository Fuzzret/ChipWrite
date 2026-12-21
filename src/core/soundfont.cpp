#include "soundfont.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>

#ifdef CW_XIPH
#include <vorbis/vorbisfile.h>
#endif

namespace cw {
namespace {

struct Chunk {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

uint32_t u16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t u32(const uint8_t* p) { return u16(p) | u16(p + 2) << 16; }

[[noreturn]] void bad(const char* why) { throw std::runtime_error(std::string("Not a usable SoundFont: ") + why); }

// Collects the sub-chunks of every LIST in the file by their four-letter id.
std::map<std::string, Chunk> chunks(const std::vector<uint8_t>& d) {
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "sfbk", 4))
        bad("no sfbk header");
    std::map<std::string, Chunk> out;
    size_t at = 12;
    while (at + 12 <= d.size()) {
        const size_t size = std::min<size_t>(u32(d.data() + at + 4), d.size() - at - 8);
        if (!std::memcmp(d.data() + at, "LIST", 4)) {
            size_t sub = at + 12;
            const size_t end = at + 8 + size;
            while (sub + 8 <= end) {
                const size_t n = std::min<size_t>(u32(d.data() + sub + 4), end - sub - 8);
                out[std::string(reinterpret_cast<const char*>(d.data() + sub), 4)] = {d.data() + sub + 8, n};
                sub += 8 + n + (n & 1);
            }
        }
        at += 8 + size + (size & 1);
    }
    return out;
}

struct Zone {
    std::vector<Modulator> modulators;
    std::array<int, kGenerators> value{};
    std::array<bool, kGenerators> set{};
};

// Reads generators [first, last) of a pgen or igen chunk.
Zone zone(const Chunk& gen, uint32_t first, uint32_t last) {
    Zone z;
    for (uint32_t i = first; i < last && (i + 1) * 4 <= gen.size; ++i) {
        const uint32_t op = u16(gen.data + i * 4);
        if (op >= kGenerators) continue;
        const uint32_t raw = u16(gen.data + i * 4 + 2);
        const bool unsignedValue = op == 43 || op == 44 || op == 41 || op == 53;
        z.value[op] = unsignedValue ? int(raw) : int(int16_t(raw));
        z.set[op] = true;
    }
    return z;
}

bool sameKind(const Modulator& a, const Modulator& b) {
    return a.source == b.source && a.target == b.target && a.amountSource == b.amountSource && a.transform == b.transform;
}

// Modulators [first, last) of a pmod or imod chunk; a later one replaces its like.
std::vector<Modulator> modulators(const Chunk& mod, uint32_t first, uint32_t last) {
    std::vector<Modulator> out;
    for (uint32_t i = first; i < last && (i + 1) * 10 <= mod.size && out.size() < 64; ++i) {
        const uint8_t* p = mod.data + i * 10;
        if (u16(p + 2) >= uint32_t(kGenerators)) continue;  // feeds another modulator, which few players do
        Modulator m;
        m.source = uint16_t(u16(p));
        m.target = uint8_t(u16(p + 2));
        m.amount = int16_t(u16(p + 4));
        m.amountSource = uint16_t(u16(p + 6));
        m.transform = uint8_t(u16(p + 8));
        const auto like = std::find_if(out.begin(), out.end(), [&](const Modulator& o) { return sameKind(o, m); });
        if (like != out.end()) *like = m;
        else out.push_back(m);
    }
    return out;
}

// Adds one to a region. Those that players have anyway only change how strong these are.
void add(Region& r, const Modulator& m, bool preset) {
    static constexpr struct { uint16_t source; uint8_t target; float usual; float Region::* share; } kUsual[] = {
        {0x0502, 48, 960, &Region::byVelocity}, {0x0081, 6, 50, &Region::byWheel}, {0x000D, 6, 50, &Region::byPressure},
        {0x00DB, 16, 200, &Region::toReverb},   {0x00DD, 15, 200, &Region::toChorus}};
    if (!m.amountSource && !m.transform)
        for (const auto& u : kUsual)
            if (m.source == u.source && m.target == u.target) {
                r.*u.share = std::clamp((preset ? r.*u.share : 0.0f) + m.amount / u.usual, 0.0f, 5.0f);
                return;
            }
    // Volume, expression, pan and pitch bend always work as MIDI has them.
    if (m.target == 48 && (m.source == 0x0587 || m.source == 0x058B)) return;
    if (m.target == 17 && m.source == 0x028A) return;
    if (m.source == 0x020E && m.amountSource == 0x0010) return;
    if (m.amount) r.modulators.push_back(m);
}

// The zones of one preset or instrument, with its global zone merged in.
// `terminal` is the generator that makes a zone a real one.
std::vector<Zone> zones(const Chunk& bag, const Chunk& gen, const Chunk& mod, uint32_t firstBag, uint32_t lastBag, int terminal) {
    std::vector<Zone> out;
    Zone global;
    for (uint32_t b = firstBag; b < lastBag && (b + 2) * 4 <= bag.size; ++b) {
        Zone z = zone(gen, u16(bag.data + b * 4), u16(bag.data + (b + 1) * 4));
        z.modulators = modulators(mod, u16(bag.data + b * 4 + 2), u16(bag.data + (b + 1) * 4 + 2));
        if (!z.set[terminal]) {
            if (b == firstBag) global = z;
            continue;
        }
        for (int i = 0; i < kGenerators; ++i)
            if (!z.set[i] && global.set[i]) { z.value[i] = global.value[i]; z.set[i] = true; }
        for (const Modulator& m : global.modulators)
            if (std::none_of(z.modulators.begin(), z.modulators.end(), [&](const Modulator& o) { return sameKind(o, m); }))
                z.modulators.push_back(m);
        out.push_back(z);
    }
    return out;
}

#ifdef CW_XIPH
// An Ogg Vorbis sample of an .sf3 file; empty if it cannot be read.
std::vector<float> decode(const uint8_t* data, size_t size, size_t most) {
    struct Memory { const uint8_t* data; size_t size, at; } memory{data, size, 0};
    ov_callbacks calls{};
    calls.read_func = [](void* to, size_t unit, size_t count, void* from) -> size_t {
        auto& m = *static_cast<Memory*>(from);
        const size_t n = std::min(unit * count, m.size - m.at);
        std::memcpy(to, m.data + m.at, n);
        m.at += n;
        return unit ? n / unit : 0;
    };
    std::vector<float> out;
    OggVorbis_File file;
    if (ov_open_callbacks(&memory, &file, nullptr, 0, calls)) return out;
    float** channels = nullptr;
    int stream = 0;
    for (long n; (n = ov_read_float(&file, &channels, 4096, &stream)) != 0;) {
        if (n < 0) continue;  // a damaged stretch
        if (out.size() + size_t(n) > most) break;
        out.insert(out.end(), channels[0], channels[0] + n);
    }
    ov_clear(&file);
    return out;
}
#endif

float seconds(int timecents) { return float(std::pow(2.0, std::clamp(timecents, -12000, 8000) / 1200.0)); }

std::string fixedName(const uint8_t* p) {
    const char* c = reinterpret_cast<const char*>(p);
    size_t n = 0;
    while (n < 20 && c[n]) ++n;
    return std::string(c, n);
}

}  // namespace

float modulatorCurve(uint16_t source, float x) {
    if (source & 0x100) x = 1 - x;
    const bool both = source & 0x200;
    const float at = both ? std::abs(2 * x - 1) : x, sign = both && x < 0.5f ? -1.0f : 1.0f;
    auto concave = [](float v) { return v >= 1 ? 1.0f : std::min(1.0f, -40.0f / 96 * std::log10(1 - v)); };
    switch (source >> 10) {
        case 0: return sign * at;
        case 1: return sign * concave(at);
        case 2: return sign * (1 - concave(1 - at));
        default: return x >= 0.5f ? 1.0f : both ? -1.0f : 0.0f;
    }
}

const Preset* SoundFont::find(int bank, int program, bool drums) const {
    auto exact = [this](int b, int p) -> const Preset* {
        for (const auto& preset : presets)
            if (preset.bank == b && preset.program == p) return &preset;
        return nullptr;
    };
    if (drums) {
        if (auto* p = exact(128, program)) return p;
        return exact(128, 0);
    }
    if (auto* p = exact(bank, program)) return p;
    if (auto* p = exact(0, program)) return p;
    return exact(0, 0);
}

std::shared_ptr<const SoundFont> parseSoundFont(const std::vector<uint8_t>& data) {
    auto c = chunks(data);
    for (const char* id : {"smpl", "phdr", "pbag", "pgen", "inst", "ibag", "igen", "shdr"})
        if (!c.count(id)) bad("a required chunk is missing");
    const Chunk smpl = c["smpl"], phdr = c["phdr"], pbag = c["pbag"], pgen = c["pgen"];
    const Chunk pmod = c["pmod"], imod = c["imod"], sm24 = c["sm24"];
    const Chunk inst = c["inst"], ibag = c["ibag"], igen = c["igen"], shdr = c["shdr"];

    auto font = std::make_shared<SoundFont>();
    if (c.count("INAM")) {
        const Chunk n = c["INAM"];
        size_t length = 0;
        while (length < n.size && n.data[length]) ++length;
        font->name.assign(reinterpret_cast<const char*>(n.data), length);
    }
    const size_t presetCount = phdr.size / 38, instCount = inst.size / 22, sampleCount = shdr.size / 46;
    struct Place { int64_t start, end, loopStart, loopEnd; };
    std::vector<Place> places(sampleCount);
    bool compressed = false;
    for (size_t i = 0; i < sampleCount; ++i) {
        const uint8_t* s = shdr.data + i * 46;
        places[i] = {u32(s + 20), u32(s + 24), u32(s + 28), u32(s + 32)};
        compressed = compressed || (i + 1 < sampleCount && (u16(s + 44) & 0x10));
    }
    if (!compressed) {
        const bool fine = sm24.size >= smpl.size / 2;  // the lowest 8 of 24 bits
        font->samples.resize(smpl.size / 2);
        for (size_t i = 0; i < font->samples.size(); ++i)
            font->samples[i] = (int16_t(u16(smpl.data + 2 * i)) + (fine ? sm24.data[i] / 256.0f : 0)) / 32768.0f;
    } else {  // .sf3: every sample is a file of its own
#ifdef CW_XIPH
        constexpr size_t kMost = size_t(400) << 20;
        for (size_t i = 0; i + 1 < sampleCount; ++i) {
            Place& p = places[i];
            const bool packed = u16(shdr.data + i * 46 + 44) & 0x10;
            const int64_t unit = packed ? 1 : 2, from = int64_t(font->samples.size());
            if (p.start >= p.end || p.end * unit > int64_t(smpl.size)) { p = {}; continue; }
            if (packed) {
                const auto sound = decode(smpl.data + p.start, size_t(p.end - p.start), kMost - font->samples.size());
                font->samples.insert(font->samples.end(), sound.begin(), sound.end());
            } else {
                if (font->samples.size() + size_t(p.end - p.start) > kMost) bad("its samples are too long");
                for (int64_t at = p.start; at < p.end; ++at)
                    font->samples.push_back(int16_t(u16(smpl.data + 2 * at)) / 32768.0f);
                p.loopStart -= p.start;
                p.loopEnd -= p.start;
            }
            p = {from, int64_t(font->samples.size()), from + p.loopStart, from + p.loopEnd};
        }
#else
        bad("this build cannot read compressed ones");
#endif
    }
    const int64_t total = int64_t(font->samples.size());

    size_t regions = 0;
    for (size_t p = 0; p + 1 < presetCount; ++p) {  // the last record is a terminator
        const uint8_t* h = phdr.data + p * 38;
        Preset preset;
        preset.name = fixedName(h);
        preset.program = int(u16(h + 20));
        preset.bank = int(u16(h + 22));

        for (const Zone& pz : zones(pbag, pgen, pmod, u16(h + 24), u16(h + 38 + 24), 41)) {
            const size_t index = size_t(pz.value[41]);
            if (index + 1 >= instCount) continue;
            const uint8_t* ih = inst.data + index * 22;
            for (Zone z : zones(ibag, igen, imod, u16(ih + 20), u16(ih + 22 + 20), 53)) {
                const size_t id = size_t(z.value[53]);
                if (id + 1 >= sampleCount) continue;
                const uint8_t* s = shdr.data + id * 46;
                // Instrument values replace the defaults; preset values add to them.
                auto get = [&](int op, int fallback) {
                    return (z.set[op] ? z.value[op] : fallback) + (pz.set[op] ? pz.value[op] : 0);
                };
                auto range = [](const Zone& a, int op, int& low, int& high) {
                    if (!a.set[op]) return;
                    low = std::max(low, a.value[op] & 0xFF);
                    high = std::min(high, (a.value[op] >> 8) & 0xFF);
                };
                Region r;
                range(z, 43, r.keyLow, r.keyHigh);
                range(pz, 43, r.keyLow, r.keyHigh);
                range(z, 44, r.velLow, r.velHigh);
                range(pz, 44, r.velLow, r.velHigh);
                if (r.keyLow > r.keyHigh || r.velLow > r.velHigh) continue;

                auto offset = [&](int fine, int coarse) {
                    return (z.set[fine] ? z.value[fine] : 0) + int64_t(z.set[coarse] ? z.value[coarse] : 0) * 32768;
                };
                const int64_t start = places[id].start + offset(0, 4);
                const int64_t end = places[id].end + offset(1, 12);
                const int64_t loopStart = places[id].loopStart + offset(2, 45);
                const int64_t loopEnd = places[id].loopEnd + offset(3, 50);
                if (start < 0 || end > total || start + 2 > end || (u16(s + 44) & 0x8000)) continue;  // ROM or broken
                r.start = uint32_t(start);
                r.end = uint32_t(end);
                r.loopMode = get(54, 0) & 3;
                if (loopStart < start || loopEnd > end || loopEnd - loopStart < 2) r.loopMode = 0;
                else { r.loopStart = uint32_t(loopStart); r.loopEnd = uint32_t(loopEnd); }
                r.sampleRate = float(std::clamp<uint32_t>(u32(s + 36), 400, 192000));
                const int root = z.set[58] && z.value[58] >= 0 ? z.value[58] : s[40] > 127 ? 60 : s[40];
                r.rootKey = root - int8_t(s[41]) / 100.0f;
                r.tune = get(51, 0) + get(52, 0) / 100.0f;
                r.keyScale = get(56, 100) / 100.0f;
                // Hardware SoundFont players apply 40% of the written attenuation.
                r.gain = float(std::pow(10.0, -0.4 * std::clamp(get(48, 0), 0, 1440) / 200.0));
                r.pan = std::clamp(get(17, 0) / 500.0f, -1.0f, 1.0f);
                r.delay = seconds(get(33, -12000));
                r.attack = seconds(get(34, -12000));
                r.hold = seconds(get(35, -12000));
                r.decay = seconds(get(36, -12000));
                r.sustain = float(std::pow(10.0, -std::clamp(get(37, 0), 0, 1000) / 200.0));
                r.release = seconds(get(38, -12000));
                const int fc = get(8, 13500);
                r.cutoff = fc >= 13500 ? 0.0f : float(8.176 * std::pow(2.0, std::max(fc, 1500) / 1200.0));
                r.exclusive = z.set[57] ? z.value[57] : 0;
                for (int op = 0; op < kGenerators; ++op) {
                    const bool time = op == 21 || op == 23 || (op >= 25 && op <= 28) || op == 30 || (op >= 33 && op <= 36) || op == 38;
                    const int usual = op == 8 ? 13500 : op == 56 ? 100 : time ? -12000 : 0;
                    r.gen[size_t(op)] = int16_t(std::clamp(get(op, usual), -32768, 32767));
                }
                if (z.set[46] && z.value[46] >= 0) r.fixedKey = std::min(z.value[46], 127);
                if (z.set[47] && z.value[47] >= 0) r.fixedVelocity = std::clamp(z.value[47], 1, 127);
                for (const Modulator& m : z.modulators) add(r, m, false);
                for (const Modulator& m : pz.modulators) add(r, m, true);
                preset.regions.push_back(std::move(r));
                if (++regions > 200000) bad("too many zones");
            }
        }
        if (!preset.regions.empty()) font->presets.push_back(std::move(preset));
    }
    if (font->presets.empty()) bad("it has no playable presets");
    return font;
}

std::shared_ptr<const SoundFont> loadSoundFont(const std::string& utf8Path) {
    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    std::ifstream in(path, std::ios::binary);
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (!in || error) throw std::runtime_error("Cannot open " + utf8Path);
    if (size > 1024u * 1024 * 1024) throw std::runtime_error("SoundFont is larger than 1 GB");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
    if (!in) throw std::runtime_error("Cannot read " + utf8Path);
    return parseSoundFont(data);
}

}  // namespace cw
