#include "pack.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace cw {
namespace {

const char* const kHeader = "chipwrite-pack=1";

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

// Whole numbers separated by commas; packs are passed around, so every value is bounded.
std::vector<int> numbers(const std::string& text, int low, int high, size_t most) {
    std::vector<int> out;
    const char* at = text.data();
    const char* const end = at + text.size();
    while (at < end && out.size() < most) {
        int v = 0;
        const auto r = std::from_chars(at, end, v);
        if (r.ec != std::errc()) break;
        out.push_back(std::clamp(v, low, high));
        at = r.ptr + 1;
    }
    return out;
}

int thousandths(float v) { return int(std::lround(v * 1000)); }

}  // namespace

UserInstrument instrumentFrom(int program) {
    const Instrument from = melodic(InstrumentSet::Full, program);
    UserInstrument u;
    u.name = programName(program);
    u.wave = wave(from.wave);
    u.attack = from.attack;
    u.decay = from.decay;
    u.sustain = from.sustain;
    u.release = from.release;
    u.vibrato = from.vibrato;
    u.octave = from.transpose / 12;
    return u;
}

bool savePack(const InstrumentPack& pack, const std::string& utf8Path) {
    std::error_code error;
    std::filesystem::create_directories(toPath(utf8Path).parent_path(), error);
    std::ofstream out(toPath(utf8Path), std::ios::trunc | std::ios::binary);
    out << kHeader << '\n';
    for (const auto& [program, u] : pack.instruments) {
        std::string name = u.name.substr(0, 60);
        std::replace(name.begin(), name.end(), '\n', ' ');
        std::replace(name.begin(), name.end(), '\r', ' ');
        // to_string ignores the locale for whole numbers.
        auto put = [&out](const char* key, int v) { out << key << '=' << std::to_string(v) << '\n'; };
        put("instrument", program);
        out << "name=" << name << '\n';
        out << "wave=";
        for (int v : u.wave) out << std::to_string(v) << ',';
        out << '\n';
        put("attack", thousandths(u.attack));
        put("decay", thousandths(u.decay));
        put("sustain", thousandths(u.sustain));
        put("release", thousandths(u.release));
        put("vibrato", thousandths(u.vibrato));
        put("vibratorate", thousandths(u.vibratoRate));
        put("vibratodelay", thousandths(u.vibratoDelay));
        out << "arpeggio=";
        for (int i = 0; i < u.arpLength; ++i) out << std::to_string(u.arp[i]) << ',';
        out << '\n';
        put("arprate", thousandths(u.arpRate));
        put("octave", u.octave);
    }
    out.flush();
    return bool(out);
}

std::shared_ptr<InstrumentPack> loadPack(const std::string& utf8Path) {
    std::error_code error;
    const auto path = toPath(utf8Path);
    if (!std::filesystem::is_regular_file(path, error) || std::filesystem::file_size(path, error) > 1u << 20)
        return nullptr;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    auto read = [&] {
        if (!std::getline(in, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    if (!read() || line != kHeader) return nullptr;
    auto pack = std::make_shared<InstrumentPack>();
    const std::u8string stem = path.stem().u8string();
    pack->name.assign(stem.begin(), stem.end());
    UserInstrument* u = nullptr;
    while (read()) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "instrument") {
            const auto v = numbers(value, -1, 128, 1);
            u = !v.empty() && v[0] >= 0 && v[0] < 128 ? &pack->instruments[v[0]] : nullptr;
            continue;
        }
        if (!u) continue;
        auto time = [&](float& out, int low, int high) {
            const auto v = numbers(value, low, high, 1);
            if (!v.empty()) out = v[0] / 1000.0f;
        };
        if (key == "name") u->name = value.substr(0, 60);
        else if (key == "wave") {
            const auto v = numbers(value, -127, 127, u->wave.size());
            for (size_t i = 0; i < v.size(); ++i) u->wave[i] = int8_t(v[i]);
        } else if (key == "attack") time(u->attack, 0, 4000);
        else if (key == "decay") time(u->decay, 1, 8000);
        else if (key == "sustain") time(u->sustain, 0, 1000);
        else if (key == "release") time(u->release, 0, 4000);
        else if (key == "vibrato") time(u->vibrato, 0, 2000);
        else if (key == "vibratorate") time(u->vibratoRate, 100, 20000);
        else if (key == "vibratodelay") time(u->vibratoDelay, 0, 2000);
        else if (key == "arprate") time(u->arpRate, 1000, 60000);
        else if (key == "arpeggio") {
            const auto v = numbers(value, -24, 24, kArpSteps);
            u->arpLength = int(v.size());
            std::copy(v.begin(), v.end(), u->arp.begin());
        } else if (key == "octave") {
            const auto v = numbers(value, -3, 3, 1);
            if (!v.empty()) u->octave = v[0];
        }
    }
    return pack;
}

}  // namespace cw
