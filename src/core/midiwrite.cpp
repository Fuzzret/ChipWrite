#include "midiwrite.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "files.hpp"
#include "metronome.hpp"

namespace cw {
namespace {

using Bytes = std::vector<uint8_t>;

void varlen(Bytes& out, uint32_t v) {
    v &= 0x0FFFFFFF;
    uint8_t part[4];
    int n = 0;
    do { part[n++] = v & 0x7F; v >>= 7; } while (v);
    while (n--) out.push_back(uint8_t(part[n] | (n ? 0x80 : 0)));
}

struct Item {
    uint64_t tick;
    Bytes data;  // status and on, without the delta time
};

void track(Bytes& file, std::vector<Item>& items) {
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.tick < b.tick; });
    Bytes body;
    uint64_t at = 0;
    for (const Item& item : items) {
        varlen(body, uint32_t(item.tick - at));
        at = item.tick;
        body.insert(body.end(), item.data.begin(), item.data.end());
    }
    body.insert(body.end(), {0, 0xFF, 0x2F, 0});
    file.insert(file.end(), {'M', 'T', 'r', 'k'});
    for (int shift = 24; shift >= 0; shift -= 8) file.push_back(uint8_t(body.size() >> shift));
    file.insert(file.end(), body.begin(), body.end());
}

Item meta(uint64_t tick, uint8_t type, const std::string& text) {
    Item item{tick, {0xFF, type}};
    varlen(item.data, uint32_t(text.size()));
    item.data.insert(item.data.end(), text.begin(), text.end());
    return item;
}

}  // namespace

Song withNotes(const Song& song, const std::vector<Note>& notes) {
    Song out = song;
    out.events.clear();
    // At one instant: note ends, then everything else, then note starts.
    std::vector<std::pair<int, Event>> events;
    for (const Event& e : song.events) {
        const int kind = e.status & 0xF0;
        int channel = 0, key = 0;
        NoteFx fx;
        if (e.status == 0xF0 && readFx(e.sysex, channel, key, fx)) continue;  // written again with the notes
        if (e.status == 0xF0 || (kind != 0x80 && kind != 0x90)) events.emplace_back(1, e);
    }
    double end = 0;
    for (const auto& [rank, e] : events) end = std::max(end, e.time);
    for (const Note& n : notes) {
        Event on;
        on.time = n.start;
        on.port = uint8_t(n.channel / 16 & 1);
        on.status = uint8_t(0x90 | (n.channel & 15));
        on.d1 = n.key & 127;
        on.d2 = uint8_t(std::clamp<int>(n.velocity, 1, 127));
        Event off = on;
        off.time = std::max(n.end, n.start + 0.001f);
        off.status = uint8_t(0x80 | (n.channel & 15));
        off.d2 = 0;
        end = std::max(end, off.time);
        if (n.fx.any()) {  // just ahead of its note
            Event effect;
            effect.time = on.time;
            effect.port = on.port;
            effect.status = 0xF0;
            effect.sysex = fxSysex(n.channel, n.key, n.fx);
            events.emplace_back(2, effect);
        }
        events.emplace_back(2, on);
        events.emplace_back(0, off);
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
        // Notes keep their times as floats, so everything is compared that way:
        // otherwise a note could slip in front of its own program change.
        const float x = float(a.second.time), y = float(b.second.time);
        return x != y ? x < y : a.first < b.first;
    });
    double at = 0;
    for (auto& [rank, e] : events) {
        at = e.time = std::max(e.time, at);  // the rounding must not run backwards
        out.events.push_back(std::move(e));
    }
    out.duration = std::max(end, song.duration);  // a song keeps its length when notes go
    return out;
}

Song newSong(double bpm, int bars) {
    Song song;
    song.timeBase = 480;
    song.tempos.push_back({0, bpm});
    song.duration = bars * 4 * 60.0 / bpm;
    return song;
}

Song withProgram(const Song& song, int channel, int program) {
    Song out = song;
    const uint8_t port = uint8_t(channel / 16 & 1), status = uint8_t(0xC0 | (channel & 15));
    std::erase_if(out.events, [&](const Event& e) { return e.port == port && e.status == status; });
    Event change;
    change.port = port;
    change.status = status;
    change.d1 = uint8_t(program & 127);
    // After any reset messages at the very start, which would undo it.
    auto at = out.events.begin();
    while (at != out.events.end() && at->time <= 0 && at->status == 0xF0) ++at;
    out.events.insert(at, change);
    return out;
}

int programOf(const Song& song, int channel) {
    for (const Event& e : song.events)
        if (e.port == (channel / 16 & 1) && e.status == (0xC0 | (channel & 15))) return e.d1;
    return 0;
}

Song withTempo(const Song& song, double bpm) {
    Song out = song;
    if (out.timeBase <= 0 || bpm <= 0) return out;  // SMPTE files have no beat
    if (out.tempos.empty() || out.tempos.front().time > 0) out.tempos.insert(out.tempos.begin(), {0, 120});
    const double factor = out.tempos.front().bpm / bpm;  // new time per old time
    for (Tempo& t : out.tempos) {
        t.time *= factor;
        t.bpm /= factor;
    }
    for (Event& e : out.events) e.time *= factor;
    for (Lyric& l : out.lyrics) l.time *= factor;
    out.duration *= factor;
    return out;
}

void quantize(std::vector<Note>& notes, const Song& song, double step, bool selectedOnly) {
    if (step <= 0) return;
    for (Note& n : notes) {
        if (selectedOnly && !n.selected) continue;
        const float length = n.end - n.start;
        n.start = float(secondsAt(song, std::round(beatsAt(song, n.start) / step) * step));
        n.end = n.start + length;
    }
}

namespace {

struct CurveKind { uint8_t status, controller; };
constexpr CurveKind kCurves[] = {{0xB0, 7}, {0xB0, 11}, {0xB0, 10}, {0xB0, 1}, {0xE0, 0}};

bool belongs(const Event& e, int channel, Curve curve) {
    const CurveKind k = kCurves[int(curve)];
    return e.port == (channel / 16 & 1) && e.status == (k.status | (channel & 15)) &&
           (k.status == 0xE0 || e.d1 == k.controller);
}

}  // namespace

int curveMost(Curve curve) { return curve == Curve::Bend ? 16383 : 127; }

int curveDefault(Curve curve) {
    static constexpr int kDefaults[] = {100, 127, 64, 0, 8192};
    return kDefaults[int(curve)];
}

std::vector<CurvePoint> curvePoints(const Song& song, int channel, Curve curve) {
    std::vector<CurvePoint> out;
    for (const Event& e : song.events)
        if (belongs(e, channel, curve)) out.push_back({e.time, curve == Curve::Bend ? e.d2 << 7 | e.d1 : e.d2});
    return out;
}

Song withCurve(const Song& song, int channel, Curve curve, double from, double to,
               const std::vector<CurvePoint>& points) {
    Song out = song;
    std::erase_if(out.events, [&](const Event& e) { return belongs(e, channel, curve) && e.time >= from && e.time <= to; });
    for (const CurvePoint& p : points) {
        Event e;
        e.time = std::clamp(p.time, 0.0, out.duration);
        e.port = uint8_t(channel / 16 & 1);
        e.status = uint8_t(kCurves[int(curve)].status | (channel & 15));
        const int value = std::clamp(p.value, 0, curveMost(curve));
        e.d1 = curve == Curve::Bend ? uint8_t(value & 127) : kCurves[int(curve)].controller;
        e.d2 = uint8_t(curve == Curve::Bend ? value >> 7 : value);
        // After resets at the same moment, which would undo it, but before notes.
        auto at = std::lower_bound(out.events.begin(), out.events.end(), e.time,
                                   [](const Event& a, double time) { return a.time < time; });
        while (at != out.events.end() && at->time <= e.time && (at->status & 0xF0) != 0x90) ++at;
        out.events.insert(at, e);
    }
    return out;
}

std::vector<uint8_t> writeMidi(const Song& song) {
    // SMPTE files have no beat, so they are saved at 480 ticks and 120 BPM.
    const bool beats = song.timeBase > 0;
    const int division = beats ? song.timeBase : 480;
    const std::vector<Tempo> none;
    const std::vector<Tempo>& tempos = beats ? song.tempos : none;
    auto ticks = [&](double seconds) {
        double tick = 0, from = 0, bpm = 120;
        for (const Tempo& t : tempos) {
            if (t.time >= seconds) break;
            tick += (t.time - from) * bpm / 60 * division;
            from = t.time;
            bpm = t.bpm;
        }
        return uint64_t(std::llround(std::max(0.0, tick + (seconds - from) * bpm / 60 * division)));
    };

    std::vector<Item> first, ports[2];
    if (!song.title.empty()) first.push_back(meta(0, 0x03, song.title));
    for (const Tempo& t : tempos) {
        const uint32_t us = uint32_t(std::clamp<long long>(std::llround(6e7 / t.bpm), 1, 0xFFFFFF));
        first.push_back({ticks(t.time), {0xFF, 0x51, 3, uint8_t(us >> 16), uint8_t(us >> 8), uint8_t(us)}});
    }
    for (const Lyric& l : song.lyrics) first.push_back(meta(ticks(l.time), 0x05, l.text));
    // Keeps the length even when the last thing in the song was a meta event.
    first.push_back(meta(ticks(song.duration), 0x05, ""));

    for (const Event& e : song.events) {
        Item item{ticks(e.time), {e.status}};
        if (e.status == 0xF0) {
            varlen(item.data, uint32_t(e.sysex.size()));
            item.data.insert(item.data.end(), e.sysex.begin(), e.sysex.end());
        } else {
            item.data.push_back(e.d1);
            const int kind = e.status & 0xF0;
            if (kind != 0xC0 && kind != 0xD0) item.data.push_back(e.d2);
        }
        ports[e.port & 1].push_back(std::move(item));
    }

    Bytes file = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, uint8_t(ports[1].empty() ? 2 : 3),
                  uint8_t(division >> 8), uint8_t(division)};
    track(file, first);
    track(file, ports[0]);
    if (!ports[1].empty()) {
        ports[1].insert(ports[1].begin(), Item{0, {0xFF, 0x21, 1, 1}});
        track(file, ports[1]);
    }
    return file;
}

void saveMidi(const Song& song, const std::string& utf8Path) {
    const Bytes data = writeMidi(song);
    if (!replaceFile(utf8Path, std::string(data.begin(), data.end())))
        throw std::runtime_error("Cannot write " + utf8Path);
}

}  // namespace cw
