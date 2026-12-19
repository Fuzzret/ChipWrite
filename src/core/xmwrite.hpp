// Turns a MIDI song into an XM module: each instrument is recorded from the
// synth as a looping sample, and the notes become tracker patterns.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "midi.hpp"
#include "synth.hpp"

namespace cw {

// Uses `source`'s sound and leaves out its muted channels. Throws
// std::runtime_error for modules, and songs without notes or too long for XM.
// `progress` gets 0..1 and returns false to cancel, which gives no data.
std::vector<uint8_t> writeXm(const Song& song, const Synth& source, const std::function<bool(double)>& progress = {});
// False if cancelled.
bool saveXm(const Song& song, const Synth& source, const std::string& utf8Path,
            const std::function<bool(double)>& progress = {});

}  // namespace cw
