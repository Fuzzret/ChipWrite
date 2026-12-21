// Named sound setups, one file each in a folder.
#pragma once
#include <array>
#include <string>
#include <vector>

#include "synth.hpp"

namespace cw {

struct SoundPreset {
    Settings synth;
    std::string pack;  // set by loadPreset; saving takes the name from synth.pack
    std::array<int, kChannels> channelEngine;
};

// `base` with the instruments of `tone`: its engine, sets, pack, drawn wave,
// channel engines and hardware note limits. Tempo, key, equalizer, effects and levels stay those of `base`.
SoundPreset withTone(SoundPreset base, const SoundPreset& tone);

std::string presetName(const std::string& typed);  // safe as a file name; may be empty
// Names (without extension) of the files of one type in a folder, sorted.
std::vector<std::string> listFiles(const std::string& folder, const std::string& extension);
std::vector<std::string> listPresets(const std::string& folder);
bool savePreset(const std::string& folder, const std::string& name, const SoundPreset& preset);
bool loadPreset(const std::string& folder, const std::string& name, SoundPreset& out);
void deletePreset(const std::string& folder, const std::string& name);

}  // namespace cw
