#include "soundfont.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>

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

constexpr int kGenerators = 61;
struct Zone {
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

// The zones of one preset or instrument, with its global zone merged in.
// `terminal` is the generator that makes a zone a real one.
std::vector<Zone> zones(const Chunk& bag, const Chunk& gen, uint32_t firstBag, uint32_t lastBag, int terminal) {
    std::vector<Zone> out;
    Zone global;
    for (uint32_t b = firstBag; b < lastBag && (b + 2) * 4 <= bag.size; ++b) {
        Zone z = zone(gen, u16(bag.data + b * 4), u16(bag.data + (b + 1) * 4));
        if (!z.set[terminal]) {
            if (b == firstBag) global = z;
            continue;
        }
        for (int i = 0; i < kGenerators; ++i)
            if (!z.set[i] && global.set[i]) { z.value[i] = global.value[i]; z.set[i] = true; }
        out.push_back(z);
    }
    return out;
}

float seconds(int timecents) { return float(std::pow(2.0, std::clamp(timecents, -12000, 8000) / 1200.0)); }

std::string fixedName(const uint8_t* p) {
    const char* c = reinterpret_cast<const char*>(p);
    size_t n = 0;
    while (n < 20 && c[n]) ++n;
    return std::string(c, n);
}

}  // namespace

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
    const Chunk inst = c["inst"], ibag = c["ibag"], igen = c["igen"], shdr = c["shdr"];

    auto font = std::make_shared<SoundFont>();
    if (c.count("INAM")) {
        const Chunk n = c["INAM"];
        size_t length = 0;
        while (length < n.size && n.data[length]) ++length;
        font->name.assign(reinterpret_cast<const char*>(n.data), length);
    }
    font->samples.resize(smpl.size / 2);
    for (size_t i = 0; i < font->samples.size(); ++i)
        font->samples[i] = int16_t(u16(smpl.data + 2 * i)) / 32768.0f;
    const int64_t total = int64_t(font->samples.size());

    const size_t presetCount = phdr.size / 38, instCount = inst.size / 22, sampleCount = shdr.size / 46;
    size_t regions = 0;
    for (size_t p = 0; p + 1 < presetCount; ++p) {  // the last record is a terminator
        const uint8_t* h = phdr.data + p * 38;
        Preset preset;
        preset.name = fixedName(h);
        preset.program = int(u16(h + 20));
        preset.bank = int(u16(h + 22));

        for (const Zone& pz : zones(pbag, pgen, u16(h + 24), u16(h + 38 + 24), 41)) {
            const size_t index = size_t(pz.value[41]);
            if (index + 1 >= instCount) continue;
            const uint8_t* ih = inst.data + index * 22;
            for (Zone z : zones(ibag, igen, u16(ih + 20), u16(ih + 22 + 20), 53)) {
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
                const int64_t start = int64_t(u32(s + 20)) + offset(0, 4);
                const int64_t end = int64_t(u32(s + 24)) + offset(1, 12);
                const int64_t loopStart = int64_t(u32(s + 28)) + offset(2, 45);
                const int64_t loopEnd = int64_t(u32(s + 32)) + offset(3, 50);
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
                preset.regions.push_back(r);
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
