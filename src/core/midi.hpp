// Standard MIDI File loading: all tracks merged into one time-stamped list.
#pragma once
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace cw {

struct Event {
    double time = 0;          // seconds from the start of the song
    uint8_t port = 0;         // 0 or 1
    uint8_t status = 0;       // channel message, or 0xF0 for SysEx
    uint8_t d1 = 0, d2 = 0;
    std::vector<uint8_t> sysex;
};

struct Lyric {
    double time = 0;
    std::string text;         // bytes as stored in the file
};

struct Tempo {
    double time = 0;
    double bpm = 120;
};

struct Module;  // tune.hpp

struct Song {
    std::vector<Event> events;  // sorted by time
    std::vector<Lyric> lyrics;
    std::string title;
    std::vector<Tempo> tempos;  // changes only; 120 BPM before the first
    int timeBase = 0;           // ticks per quarter note, 0 for SMPTE files
    double duration = 0;        // time of the last event, seconds
    std::shared_ptr<const Module> module;  // a module or console rip instead of events
    int track = 0;                         // which song of the module
};

// Throws std::runtime_error on data that is not a usable MIDI file.
Song parseMidi(const std::vector<uint8_t>& data);
std::vector<uint8_t> readFile(const std::string& utf8Path);
// Any file the player opens: MIDI or a module. Throws like parseMidi.
Song loadSongFile(const std::string& utf8Path);
// `seconds` replaces the length where the file does not give one.
Song trackOf(std::shared_ptr<const Module> module, int track, double seconds = 0);

}  // namespace cw
