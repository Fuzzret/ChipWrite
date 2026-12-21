// Writing a song out as what a console's sound chips would be told to do: a VGM
// log, or for the Famicom an NSF file that carries its own little player.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "midi.hpp"
#include "synth.hpp"

namespace cw {

// VGM: the Famicom, Game Boy, Master System and Genesis sets. NSF: Famicom only.
bool canExportVgm(const Settings& settings);
bool canExportNsf(const Settings& settings);

// The song as `source` would play it, with the machine's note limits, 60 updates
// a second. Reverb, chorus, panning and layered sounds are lost. Throws
// std::runtime_error.
std::vector<uint8_t> makeVgm(std::shared_ptr<const Song> song, const Synth& source);
std::vector<uint8_t> makeNsf(std::shared_ptr<const Song> song, const Synth& source);
// By the extension, .vgm or .nsf.
void exportChip(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path);

}  // namespace cw
