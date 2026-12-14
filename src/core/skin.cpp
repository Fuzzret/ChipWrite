#include "skin.hpp"

#include <algorithm>
#include <cstdlib>
#include <locale>
#include <sstream>

namespace cw {

const std::vector<Skin>& builtinSkins() {
    static const std::vector<Skin> skins = {
        {"Ring Visor", "RING VISOR  //  SHIELDS NOMINAL",
         {"", 0x061418, 0x0C252B, 0x1E8FA8, 0xD8F6FF, 0x8CFFB0, 0x5FE8FF}, 10, 1, Ornament::Visor},
        {"SCC Classic", "SCC CLASSIC  -  WAVETABLE SOUND MODULE",
         {"", 0x10142A, 0x2A2F48, 0x3B55B0, 0xE8ECF8, 0x60F0A0, 0x90E8FF}, 0, 1, Ornament::Classic},
        {"Test Chamber", "TEST CHAMBER 07  -  AUDIO LAB",
         {"", 0x161514, 0x2A2724, 0xC8641E, 0xFFD2A0, 0xFF9B2F, 0xFFD060}, 2, 1, Ornament::Hazard},
        {"Machine Vision", "MACHINE VISION  ::  TARGET ACQUIRED",
         {"", 0x0C0000, 0x200505, 0x9E1010, 0xFFD6D0, 0xFF3B30, 0xFF7A68}, 0, 1, Ornament::Reticle},
        {"Wasteland Terminal", "> WASTELAND RADIO TERMINAL",
         {"", 0x041006, 0x0A2210, 0x1F7A35, 0x8CFFA6, 0x46FF6E, 0xB4FF8A}, 0, 1, Ornament::Terminal},
    };
    return skins;
}

namespace {

std::string trim(const std::string& s) {
    const size_t from = s.find_first_not_of(" \t\r");
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(" \t\r") - from + 1);
}

void color(const std::string& value, uint32_t& out) {  // #RRGGBB
    if (value.size() != 7 || value[0] != '#') return;
    char* end = nullptr;
    const unsigned long v = std::strtoul(value.c_str() + 1, &end, 16);
    if (end == value.c_str() + 7) out = uint32_t(v);
}

void number(const std::string& value, float& out, float low, float high) {
    std::istringstream in(value);
    in.imbue(std::locale::classic());
    float v = 0;
    if (in >> v && v >= low && v <= high) out = v;
}

}  // namespace

bool parseSkin(const std::string& text, Skin& out) {
    std::vector<std::pair<std::string, std::string>> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);  // Notepad's mark
        line = trim(line);
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == ';' || eq == std::string::npos) continue;
        lines.emplace_back(trim(line.substr(0, eq)), trim(line.substr(eq + 1)));
    }
    Skin skin;
    for (const auto& [key, value] : lines)  // first, so that later lines change it
        if (key == "base")
            for (const Skin& s : builtinSkins())
                if (s.name == value) skin = s;
    skin.name.clear();
    for (const auto& [key, value] : lines) {
        if (key == "name") skin.name = value;
        else if (key == "banner") skin.banner = value;
        else if (key == "picture") skin.picture = value;
        else if (key == "background") color(value, skin.colors.background);
        else if (key == "panel") color(value, skin.colors.panel);
        else if (key == "accent") color(value, skin.colors.accent);
        else if (key == "text") color(value, skin.colors.text);
        else if (key == "meter") color(value, skin.colors.meter);
        else if (key == "wave") color(value, skin.colors.wave);
        else if (key == "rounding") number(value, skin.rounding, 0, 16);
        else if (key == "border") number(value, skin.border, 0, 3);
        else if (key == "dim") number(value, skin.dim, 0, 1);
        else if (key == "ornament") {
            static const char* const kNames[] = {"none", "visor", "classic", "hazard", "reticle", "terminal"};
            for (int i = 0; i < 6; ++i)
                if (value == kNames[i]) skin.ornament = Ornament(i);
        }
    }
    if (skin.name.empty()) return false;
    out = std::move(skin);
    return true;
}

}  // namespace cw
