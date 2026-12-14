// Skins: colours, shapes and artwork that change the look of the whole window.
// The built-in ones are original designs, drawn by the program.
#pragma once
#include <string>
#include <vector>

#include "visual.hpp"

namespace cw {

enum class Ornament { None, Visor, Classic, Hazard, Reticle, Terminal };

struct Skin {
    std::string name, banner;
    Theme colors{"", 0x121318, 0x23252F, 0x3D78C8, 0xEDEFF5, 0x5ADCAA, 0xE6C85A};
    float rounding = 4, border = 0;
    Ornament ornament = Ornament::None;
    std::string picture{};  // PNG or BMP shown behind everything, as written in the file
    float dim = 0.65f;    // how far the picture fades into the background colour
};

const std::vector<Skin>& builtinSkins();
// Reads a .cwskin file's text. `base = name` starts from a built-in skin;
// lines that cannot be read are skipped. False without a name.
bool parseSkin(const std::string& text, Skin& out);

}  // namespace cw
