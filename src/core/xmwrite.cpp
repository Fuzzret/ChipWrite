#include "xmwrite.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <stdexcept>

#include "files.hpp"
#include "metronome.hpp"

namespace cw {
namespace {

// At this rate a C in any octave repeats after a whole number of samples (64
// for middle C), so a loop of whole cycles joins up without a click.
constexpr int kRate = 33488;
constexpr int kLoop = 16384, kBlend = 4096, kHeld = 2 * kRate;
constexpr int kSpeed = 3, kRowsPerBeat = 8, kLanes = 32;
constexpr int kOffNote = 97;

struct Recording {
    std::vector<float> data;
    int loopStart = 0, loopLength = 0;
    double release = 0;  // seconds
};

// What one instrument of the module is made from.
struct Source {
    int engine = -1, program = 0, drum = -1;  // drum: a key, or -1
    auto operator<=>(const Source&) const = default;
};

struct Part {
    double start = 0, end = 0;  // beats
    int channel = 0, key = 0, velocity = 0;
    Source source;
    int from = 0, to = 0, delay = 0, offDelay = 0;  // rows, and ticks into them
    int lane = -1;
};

struct Cell {
    uint8_t note = 0, instrument = 0, volume = 0, effect = 0, param = 0;
};

Recording record(const Synth& setup, const Source& from, int key) {
    Synth synth(kRate);
    synth.copySetup(setup);
    Settings s = synth.settings();
    s.detuneCents = s.reverb = s.chorus = 0;
    s.transpose = 0;
    s.eq.fill(0);
    synth.setSettings(s);
    for (int c = 0; c < kChannels; ++c) {
        synth.setMute(c, false);
        synth.setSolo(c, false);
        synth.setChannelEngine(c, from.engine);
    }
    const uint8_t channel = from.drum >= 0 ? kDrumChannel : 0;
    synth.message(0, uint8_t(0xC0 | channel), uint8_t(from.program), 0);
    for (int controller : {91, 93}) synth.message(0, uint8_t(0xB0 | channel), uint8_t(controller), 0);
    synth.message(0, uint8_t(0xB0 | channel), 7, 127);
    synth.message(0, uint8_t(0x90 | channel), uint8_t(key), 127);

    Recording out;
    std::vector<float> stereo;
    auto render = [&](int frames) {
        stereo.resize(size_t(frames) * 2);
        synth.render(stereo.data(), frames);
        float peak = 0;
        for (int i = 0; i < frames; ++i) peak = std::max(peak, std::abs(stereo[size_t(i) * 2] + stereo[size_t(i) * 2 + 1]) / 2);
        return peak;
    };
    const float loudest = render(kHeld);
    for (int i = 0; i < kHeld; ++i) out.data.push_back((stereo[size_t(i) * 2] + stereo[size_t(i) * 2 + 1]) / 2);
    float tail = 0;
    for (int i = kHeld - kLoop; i < kHeld; ++i) tail = std::max(tail, std::abs(out.data[size_t(i)]));
    if (from.drum < 0 && tail > loudest * 0.01f) {
        out.loopStart = kHeld - kLoop;
        out.loopLength = kLoop;
        // The end of the loop fades into what comes before its start.
        for (int i = 0; i < kBlend; ++i) {
            const float t = float(i + 1) / kBlend;
            float& v = out.data[size_t(kHeld - kBlend + i)];
            v += (out.data[size_t(out.loopStart - kBlend + i)] - v) * t;
        }
    } else {
        while (out.data.size() > 64 && std::abs(out.data.back()) < loudest * 0.003f) out.data.pop_back();
    }
    synth.message(0, uint8_t(0x80 | channel), uint8_t(key), 0);
    while (out.release < 3) {
        const float now = render(kRate / 100);
        out.release += 0.01;
        if (now < loudest * 0.02f) break;
    }
    return out;
}

struct Writer {
    std::vector<uint8_t> d;
    void u8(int v) { d.push_back(uint8_t(v)); }
    void u16(int v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(int(v & 0xFFFF)); u16(int(v >> 16)); }
    void text(const std::string& s, size_t length) {
        for (size_t i = 0; i < length; ++i) u8(i < s.size() && s[i] >= 32 && s[i] < 127 ? s[i] : ' ');
    }
    void zeros(size_t n) { d.insert(d.end(), n, 0); }
    void set16(size_t at, int v) { d[at] = uint8_t(v); d[at + 1] = uint8_t(v >> 8); }
};

// Follows the controllers that a module can express.
struct State {
    int program = 0, volume = 100, expression = 127, pan = 64, bend = 8192, range = 2, rpn = 0x3FFF;
    bool pedal = false;

    void take(const Event& e) {
        const int kind = e.status & 0xF0;
        if (kind == 0xC0) program = e.d1 & 127;
        if (kind == 0xE0) bend = e.d2 << 7 | e.d1;
        if (kind != 0xB0) return;
        switch (e.d1) {
            case 7: volume = e.d2; break;
            case 10: pan = e.d2; break;
            case 11: expression = e.d2; break;
            case 64: pedal = e.d2 >= 64; break;
            case 100: rpn = (rpn & 0x3F80) | e.d2; break;
            case 101: rpn = (rpn & 127) | e.d2 << 7; break;
            case 6: if (rpn == 0) range = std::min<int>(e.d2, 24); break;
            case 121: expression = 127; bend = 8192; pedal = false; rpn = 0x3FFF; break;
            default: break;
        }
    }
    double semitones() const { return (bend - 8192) / 8192.0 * range; }
    int level(int velocity) const {
        return std::clamp(int(std::lround(velocity / 127.0 * volume / 127 * expression / 127 * 64)), 0, 64);
    }
};

std::vector<Part> partsOf(const Song& song, const Synth& source) {
    std::vector<Part> parts;
    std::array<State, kChannels> state;
    std::array<std::vector<size_t>, kChannels> held, pedalled;  // open parts
    auto close = [&](std::vector<size_t>& list, double beat, int key) {
        std::erase_if(list, [&](size_t i) {
            if (key >= 0 && parts[i].key != key) return false;
            parts[i].end = beat;
            return true;
        });
    };
    for (const Event& e : song.events) {
        if (e.status < 0x80 || e.status >= 0xF0) continue;
        const int channel = (e.port & 1) * 16 + (e.status & 15), kind = e.status & 0xF0;
        const size_t c = size_t(channel);
        const double beat = beatsAt(song, e.time);
        state[c].take(e);
        if (kind == 0xB0 && (e.d1 == 120 || e.d1 == 123)) close(held[c], beat, -1);
        if (kind == 0xB0 && !state[c].pedal) close(pedalled[c], beat, -1);
        if (kind == 0x80 || (kind == 0x90 && !e.d2)) {
            if (state[c].pedal)
                for (size_t i : held[c])
                    if (parts[i].key == e.d1) pedalled[c].push_back(i);
            if (state[c].pedal) std::erase_if(held[c], [&](size_t i) { return parts[i].key == e.d1; });
            else close(held[c], beat, e.d1);
        } else if (kind == 0x90 && !source.muted(channel)) {
            close(held[c], beat, e.d1);
            close(pedalled[c], beat, e.d1);
            Part p;
            p.start = beat;
            p.channel = channel;
            p.key = e.d1;
            p.velocity = e.d2;
            const bool drum = channel % 16 == kDrumChannel;
            p.source = {source.channelEngine(channel), state[c].program, drum ? int(e.d1) : -1};
            held[c].push_back(parts.size());
            parts.push_back(p);
        }
    }
    const double last = beatsAt(song, song.duration);
    for (size_t c = 0; c < kChannels; ++c) {
        close(held[c], last, -1);
        close(pedalled[c], last, -1);
    }
    return parts;
}

// Finds each part a lane of the module; when all are busy the oldest note gives way.
int assignLanes(std::vector<Part>& parts, int lanes) {
    struct Lane { int channel = -1, until = -1000; Part* part = nullptr; };
    std::vector<Lane> all(static_cast<size_t>(lanes));
    int used = 0;
    for (Part& p : parts) {
        int best = -1;
        auto score = [&](const Lane& l) {  // quiet long enough, then the same channel, then just free
            return l.until + 8 <= p.from ? (l.channel == p.channel ? 4 : l.channel < 0 ? 3 : 2) : l.until <= p.from ? 1 : 0;
        };
        for (int i = 0; i < lanes; ++i)
            if (best < 0 || score(all[size_t(i)]) > score(all[size_t(best)]) ||
                (score(all[size_t(i)]) == 0 && score(all[size_t(best)]) == 0 &&
                 all[size_t(i)].part->from < all[size_t(best)].part->from))
                best = i;
        Lane& lane = all[size_t(best)];
        if (lane.part && lane.part->to > p.from) lane.part->to = p.from;
        p.lane = best;
        lane = {p.channel, p.to, &p};
        used = std::max(used, best + 1);
    }
    return used;
}

}  // namespace

std::vector<uint8_t> writeXm(const Song& song, const Synth& source, const std::function<bool(double)>& progress) {
    if (song.module) throw std::runtime_error("Only MIDI songs can be saved as XM");
    std::vector<Part> parts = partsOf(song, source);
    if (parts.empty()) throw std::runtime_error("The song has no notes");

    // A row is an eighth of a beat unless the tempo is beyond what XM can say.
    double fastest = 0, slowest = 1e9;
    std::vector<Tempo> tempos = song.tempos;
    if (tempos.empty() || tempos.front().time > 0) tempos.insert(tempos.begin(), Tempo{0, 120});
    for (const Tempo& t : tempos) fastest = std::max(fastest, t.bpm), slowest = std::min(slowest, t.bpm);
    const double scale = fastest > 255 ? 0.5 : slowest < 32 && fastest < 127 ? 2 : 1;
    const double rowsPerBeat = kRowsPerBeat * scale;
    auto bpmOf = [&](double bpm) { return std::clamp(int(std::lround(bpm * scale)), 32, 255); };
    const int rows = std::max(1, int(std::ceil(beatsAt(song, song.duration) * rowsPerBeat)) + 1);
    const int length = rows <= 256 * 64 ? 64 : 256;
    if (rows > 256 * length) throw std::runtime_error("The song is too long for an XM file");

    for (Part& p : parts) {
        const int start = int(std::lround(p.start * rowsPerBeat * kSpeed)), end = int(std::lround(p.end * rowsPerBeat * kSpeed));
        p.from = std::min(start / kSpeed, rows - 1);
        p.delay = start % kSpeed;
        p.to = std::max(end / kSpeed, p.from + 1);
        p.offDelay = end / kSpeed > p.from ? end % kSpeed : 0;
    }
    std::stable_sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.from < b.from; });
    const bool changes = tempos.size() > 1;
    const int used = assignLanes(parts, changes ? kLanes - 1 : kLanes);
    const int channels = std::min(kLanes, (used + int(changes) + 1) / 2 * 2);  // an even number, as trackers expect

    // The instruments, with a recording for each two octaves that are played.
    static constexpr std::array<int, 3> kRoots = {36, 60, 84};
    auto rootFor = [](int key) { return key < 48 ? 0 : key < 72 ? 1 : 2; };
    const int transpose = source.settings().transpose;
    auto keyOf = [&](const Part& p) { return p.source.drum >= 0 ? 60 : std::clamp(p.key + transpose, 12, 107); };
    struct Made { std::array<std::unique_ptr<Recording>, 3> roots; int number = 0; };
    std::map<Source, Made> made;
    for (const Part& p : parts) {
        if (made.size() >= 128 && !made.count(p.source)) continue;
        auto& slot = made[p.source].roots[size_t(p.source.drum >= 0 ? 1 : rootFor(keyOf(p)))];
        if (!slot) slot = std::make_unique<Recording>();
    }
    size_t total = 0, done = 0;
    for (const auto& [key, m] : made)
        for (const auto& r : m.roots) total += r != nullptr;
    int number = 0;
    float peak = 1e-6f;
    for (auto& [key, m] : made) {
        m.number = ++number;
        for (size_t i = 0; i < 3; ++i)
            if (m.roots[i]) {
                *m.roots[i] = record(source, key, key.drum >= 0 ? key.drum : kRoots[i]);
                for (float v : m.roots[i]->data) peak = std::max(peak, std::abs(v));
                if (progress && !progress(double(++done) / double(total))) return {};
            }
    }

    // --- the patterns
    std::vector<Cell> grid(size_t(rows) * size_t(channels));
    auto cell = [&](int row, int lane) -> Cell& { return grid[size_t(row) * size_t(channels) + size_t(lane)]; };
    struct Lane { const Part* part = nullptr; int volume = -1, pan = 128; double bend = 0; int base = 0; };
    std::vector<Lane> lanes(static_cast<size_t>(channels));
    std::array<State, kChannels> state;
    size_t event = 0, next = 0, tempo = 1;
    for (int row = 0; row < rows; ++row) {
        const double now = secondsAt(song, (row + 0.5) / rowsPerBeat);
        for (; event < song.events.size() && song.events[event].time <= now; ++event) {
            const Event& e = song.events[event];
            if (e.status >= 0x80 && e.status < 0xF0) state[size_t((e.port & 1) * 16 + (e.status & 15))].take(e);
        }
        for (size_t l = 0; l < lanes.size(); ++l) {  // endings first: a new note on the same row replaces them
            Lane& lane = lanes[l];
            if (!lane.part || lane.part->to != row) continue;
            if (lane.part->source.drum < 0) {
                Cell& c = cell(row, int(l));
                if (lane.part->offDelay) c.effect = 20, c.param = uint8_t(lane.part->offDelay);
                else c.note = kOffNote;
            }
            lane.part = nullptr;
        }
        for (; next < parts.size() && parts[next].from == row; ++next) {
            const Part& p = parts[next];
            const auto instrument = made.find(p.source);
            if (instrument == made.end()) continue;
            const State& s = state[size_t(p.channel)];
            Lane& lane = lanes[size_t(p.lane)];
            lane = {&p, s.level(p.velocity), 128, 0, p.source.drum >= 0 ? 0 : int(std::lround(s.semitones()))};
            Cell& c = cell(row, p.lane);
            c = {};
            c.note = uint8_t(std::clamp(keyOf(p) + lane.base - 12 + 1, 1, 96));
            c.instrument = uint8_t(instrument->second.number);
            c.volume = uint8_t(0x10 + lane.volume);
            if (p.delay) c.effect = 14, c.param = uint8_t(0xD0 | p.delay);
        }
        for (size_t l = 0; l < lanes.size(); ++l) {
            Lane& lane = lanes[l];
            if (!lane.part) continue;
            const State& s = state[size_t(lane.part->channel)];
            Cell& c = cell(row, int(l));
            const int volume = s.level(lane.part->velocity);
            if (volume != lane.volume) c.volume = uint8_t(0x10 + volume), lane.volume = volume;
            if (c.effect) continue;
            const double off = lane.part->source.drum >= 0 ? 0 : s.semitones() - lane.base - lane.bend;
            const int pan = std::min(s.pan * 2, 255);
            if (const int slide = std::min(int(std::lround(std::abs(off) * 8)), 255)) {  // moves on two of three ticks
                c.effect = off > 0 ? 1 : 2;
                c.param = uint8_t(slide);
                lane.bend += (off > 0 ? slide : -slide) / 8.0;
            } else if (std::abs(pan - lane.pan) >= 4) {
                c.effect = 8;
                c.param = uint8_t(pan);
                lane.pan = pan;
            } else if (const int fine = int(std::lround(std::abs(off) * 16))) {
                c.effect = 14;
                c.param = uint8_t((off > 0 ? 0x10 : 0x20) | fine);
                lane.bend += (off > 0 ? fine : -fine) / 16.0;
            }
        }
        for (; tempo < tempos.size() && tempos[tempo].time <= now; ++tempo) {
            Cell& c = cell(row, channels - 1);  // a lane of its own
            c.effect = 15;
            c.param = uint8_t(bpmOf(tempos[tempo].bpm));
        }
    }

    // --- the file
    Writer w;
    const int patterns = (rows + length - 1) / length;
    w.text("Extended Module: ", 17);
    w.text(song.title, 20);
    w.u8(0x1A);
    w.text("ChipWrite", 20);
    w.u16(0x0104);
    w.u32(276);
    for (int v : {patterns, 0, channels, patterns, number, 1, kSpeed, bpmOf(tempos.front().bpm)}) w.u16(v);
    for (int i = 0; i < 256; ++i) w.u8(i < patterns ? i : 0);
    for (int p = 0; p < patterns; ++p) {
        const int first = p * length, count = std::min(length, rows - first);
        w.u32(9);
        w.u8(0);
        w.u16(count);
        const size_t size = w.d.size();
        w.u16(0);
        for (int r = first; r < first + count; ++r)
            for (int l = 0; l < channels; ++l) {
                const Cell& c = cell(r, l);
                const int mask = (c.note ? 1 : 0) | (c.instrument ? 2 : 0) | (c.volume ? 4 : 0) | (c.effect ? 8 : 0) |
                                 (c.effect && c.param ? 16 : 0);
                w.u8(0x80 | mask);
                for (const auto& [bit, v] : {std::pair{1, c.note}, {2, c.instrument}, {4, c.volume}, {8, c.effect}, {16, c.param}})
                    if (mask & bit) w.u8(v);
            }
        if (w.d.size() - size - 2 > 65535) throw std::runtime_error("The song is too dense for an XM file");
        w.set16(size, int(w.d.size() - size - 2));
    }
    for (const auto& [key, m] : made) {
        std::vector<int> have;
        double release = 0;
        for (int i = 0; i < 3; ++i)
            if (m.roots[size_t(i)]) have.push_back(i), release = std::max(release, m.roots[size_t(i)]->release);
        const size_t start = w.d.size();
        const std::string name = key.drum >= 0 ? "Drum " + std::to_string(key.drum) : programName(key.program);
        w.u32(263);
        w.text(name, 22);
        w.u8(0);
        w.u16(int(have.size()));
        w.u32(40);
        for (int n = 0; n < 96; ++n) {  // the nearest recording there is
            int best = 0;
            for (size_t i = 0; i < have.size(); ++i)
                if (std::abs(have[i] - rootFor(n + 12)) < std::abs(have[size_t(best)] - rootFor(n + 12))) best = int(i);
            w.u8(best);
        }
        // The envelope holds at the first point and falls to nothing once released.
        const int fall = std::clamp(int(std::lround(release * bpmOf(tempos.front().bpm) / 2.5)), 2, 500);
        for (int v : {0, 64, fall, 0}) w.u16(v);
        w.zeros(96 - 8);
        for (int v : {key.drum < 0 ? 2 : 0, 0, 0, 0, 0, 0, 0, 0, key.drum < 0 ? 3 : 0, 0}) w.u8(v);  // counts, marks and types
        w.zeros(263 - (w.d.size() - start));
        for (int i : have) {
            const Recording& r = *m.roots[size_t(i)];
            const double tune = 12 * std::log2(kRate / 8363.0);  // above the rate at which XM's C-4 plays
            const int root = key.drum >= 0 ? 60 : kRoots[size_t(i)], whole = int(std::lround(tune));
            w.u32(uint32_t(r.data.size() * 2));
            w.u32(uint32_t(r.loopStart * 2));
            w.u32(uint32_t(r.loopLength * 2));
            w.u8(64);
            w.u8(int(std::lround((tune - whole) * 128)));
            w.u8(16 | (r.loopLength ? 1 : 0));
            w.u8(128);
            w.u8(whole + 60 - root);
            w.u8(0);
            w.text(name, 22);
        }
        for (int i : have) {
            int last = 0;
            for (float v : m.roots[size_t(i)]->data) {  // stored as differences
                const int s = int(std::lround(std::clamp(v / peak, -1.0f, 1.0f) * 32000));
                w.u16((s - last) & 0xFFFF);
                last = s;
            }
        }
    }
    return std::move(w.d);
}

bool saveXm(const Song& song, const Synth& source, const std::string& utf8Path,
            const std::function<bool(double)>& progress) {
    const std::vector<uint8_t> data = writeXm(song, source, progress);
    if (data.empty()) return false;
    if (!replaceFile(utf8Path, std::string(data.begin(), data.end())))
        throw std::runtime_error("Cannot write " + utf8Path);
    return true;
}

}  // namespace cw
