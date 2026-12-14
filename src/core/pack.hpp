// Instruments designed by the user. A pack replaces any of the 128 MIDI
// programs; the rest keep playing from the chosen instrument set.
#pragma once
#include <array>
#include <map>
#include <memory>
#include <string>

#include "instruments.hpp"

namespace cw {

constexpr int kArpSteps = 8;

struct UserInstrument {
    std::string name = "My instrument";
    Wave wave{};
    float attack = 0.004f, decay = 0.3f, sustain = 0.6f, release = 0.08f;  // seconds; sustain 0..1
    float vibrato = 0;             // depth in semitones
    float vibratoRate = 6;         // Hz
    float vibratoDelay = 0.2f;     // seconds before it starts
    std::array<int, kArpSteps> arp{};  // semitones above the note, played in turn
    int arpLength = 0;             // 0 or 1: no arpeggio
    float arpRate = 15;            // steps a second
    int octave = 0;
};

struct InstrumentPack {
    std::string name;
    std::map<int, UserInstrument> instruments;  // by MIDI program

    const UserInstrument* find(int program) const {
        const auto it = instruments.find(program);
        return it == instruments.end() ? nullptr : &it->second;
    }
};

// Starts from the built-in instrument of that program.
UserInstrument instrumentFrom(int program);

bool savePack(const InstrumentPack& pack, const std::string& utf8Path);
// Null if the file is not a pack. The pack is named after the file.
std::shared_ptr<InstrumentPack> loadPack(const std::string& utf8Path);

}  // namespace cw
