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

// What the editor can add to one note. Saved in MIDI files as a SysEx message
// of ChipWrite's own just before the note, which other players pass over.
struct NoteFx {
    int8_t slide = 0;  // semitones the pitch starts away from the note, gliding in
    uint8_t arp = 0;   // two intervals, x * 16 + y, cycled after the note as trackers do
    uint8_t echo = 0;  // 0 none, else 1 to 3: ever further apart
    uint8_t duty = 0;  // pulse sounds only: 0 as it is, 1 12.5%, 2 25%, 3 50%
    bool any() const { return slide || arp || echo || duty; }
    bool operator==(const NoteFx&) const = default;
};
// The SysEx data (no leading F0) for a note; `channel` is 0 to 31.
std::vector<uint8_t> fxSysex(int channel, int key, const NoteFx& fx);
// False if the data is not such a message.
bool readFx(const std::vector<uint8_t>& data, int& channel, int& key, NoteFx& fx);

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
