// Saving songs: writing MIDI files and rebuilding a song from edited notes.
#pragma once
#include <string>
#include <vector>

#include "midi.hpp"
#include "visual.hpp"

namespace cw {

// The song's events with its notes replaced by `notes`. Everything else the
// loader keeps (controllers, programs, SysEx, tempos, lyrics, title) stays.
Song withNotes(const Song& song, const std::vector<Note>& notes);

// An empty 4/4 song to write into.
Song newSong(double bpm = 120, int bars = 8);
// Every note on the channel plays this instrument from the start.
Song withProgram(const Song& song, int channel, int program);
int programOf(const Song& song, int channel);  // the first one chosen, else 0
// Plays the whole song faster or slower so that it starts at `bpm`.
Song withTempo(const Song& song, double bpm);

// Moves notes to the nearest multiple of `step` beats, keeping their lengths.
void quantize(std::vector<Note>& notes, const Song& song, double step, bool selectedOnly = false);

// What can be drawn under the piano roll.
enum class Curve { Volume, Expression, Pan, Modulation, Bend };
struct CurvePoint {
    double time;
    int value;  // 0 to curveMost()
};
int curveMost(Curve curve);     // 127, or 16383 for pitch bend
int curveDefault(Curve curve);  // before the song sets one
std::vector<CurvePoint> curvePoints(const Song& song, int channel, Curve curve);
// Replaces that stretch of the curve by `points`, which are in order.
Song withCurve(const Song& song, int channel, Curve curve, double from, double to,
               const std::vector<CurvePoint>& points);

// A format 1 file: tempos, then one track for each port in use.
std::vector<uint8_t> writeMidi(const Song& song);
void saveMidi(const Song& song, const std::string& utf8Path);  // throws std::runtime_error

}  // namespace cw
