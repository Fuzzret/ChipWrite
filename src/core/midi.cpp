#include "midi.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace cw {
namespace {

// The data stopped in the middle of something.
struct CutOff : std::runtime_error {
    CutOff() : std::runtime_error("MIDI data ends unexpectedly") {}
};

struct Reader {
    const uint8_t* p;
    const uint8_t* end;

    bool done() const { return p >= end; }
    uint8_t byte() {
        if (p >= end) throw CutOff();
        return *p++;
    }
    uint32_t be(int bytes) {
        uint32_t v = 0;
        while (bytes--) v = v << 8 | byte();
        return v;
    }
    uint32_t varlen() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const uint8_t b = byte();
            v = v << 7 | (b & 0x7F);
            if (!(b & 0x80)) return v;
        }
        throw std::runtime_error("Invalid variable-length number");
    }
    std::vector<uint8_t> take(size_t n) {
        if (n > size_t(end - p)) throw CutOff();
        std::vector<uint8_t> out(p, p + n);
        p += n;
        return out;
    }
};

struct Raw {
    uint64_t tick;
    int order;         // keeps file order among events on the same tick
    Event event;
    uint32_t tempo;    // microseconds per quarter note, or 0
    std::string lyric;
    bool isLyric;
    bool end = false;  // of a track
};

}  // namespace

std::vector<uint8_t> fxSysex(int channel, int key, const NoteFx& fx) {
    return {0x7D, 'C', 'W', 1, uint8_t(channel & 31), uint8_t(key & 127), uint8_t(fx.slide + 64),
            uint8_t(fx.arp >> 4), uint8_t(fx.arp & 15), fx.echo, fx.duty, 0xF7};
}

bool readFx(const std::vector<uint8_t>& d, int& channel, int& key, NoteFx& fx) {
    if (d.size() < 11 || d[0] != 0x7D || d[1] != 'C' || d[2] != 'W' || d[3] != 1) return false;
    channel = d[4] & 31;
    key = d[5] & 127;
    fx.slide = int8_t(std::clamp(int(d[6]) - 64, -24, 24));
    fx.arp = uint8_t((d[7] & 15) << 4 | (d[8] & 15));
    fx.echo = d[9] <= 3 ? d[9] : 0;
    fx.duty = d[10] <= 3 ? d[10] : 0;
    return true;
}

Song parseMidi(const std::vector<uint8_t>& data) {
    size_t start = 0;
    // RIFF (.rmi) and MacBinary files wrap an ordinary file in a short header.
    if (data.size() > 4 && !std::equal(data.begin(), data.begin() + 4, "MThd")) {
        const char tag[] = "MThd";
        const auto limit = data.begin() + std::min<size_t>(data.size(), 512);
        start = std::search(data.begin(), limit, tag, tag + 4) - data.begin();
    }
    Reader file{data.data() + start, data.data() + data.size()};
    if (data.size() < start + 14 || file.be(4) != 0x4D546864)
        throw std::runtime_error("Not a Standard MIDI File");
    const uint32_t headerSize = file.be(4);
    if (headerSize < 6) throw std::runtime_error("Invalid MIDI header");
    const uint32_t format = file.be(2);
    const uint32_t trackCount = file.be(2);
    const uint32_t division = file.be(2);
    file.take(headerSize - 6);
    if (format > 2 || division == 0) throw std::runtime_error("Unsupported MIDI header");

    Song song;
    std::vector<Raw> raw;
    int order = 0;
    bool cut = false;
    uint64_t trackStart = 0;  // format 2 plays its tracks one after another

    for (uint32_t t = 0; t < trackCount && size_t(file.end - file.p) >= 8;) {
        const uint32_t id = file.be(4);
        uint32_t length = file.be(4);
        length = std::min<uint32_t>(length, uint32_t(file.end - file.p));  // tolerate truncation
        Reader track{file.p, file.p + length};
        file.p += length;
        if (id != 0x4D54726B) continue;  // unknown chunk
        ++t;

        uint64_t tick = trackStart;
        uint8_t running = 0, port = 0;
        // A file that was cut short plays as far as it goes.
        try { while (!track.done()) {
            tick += track.varlen();
            uint8_t status = track.byte();
            if (status < 0x80) {
                if (!running) throw std::runtime_error("Data byte without a status byte");
                --track.p;
                status = running;
            }
            Raw r{tick, order++, {}, 0, {}, false};
            r.event.port = port;
            r.event.status = status;
            if (status == 0xFF) {
                const uint8_t type = track.byte();
                const auto body = track.take(track.varlen());
                if (type == 0x2F) {  // may come after a rest, which is part of the song
                    r.event.status = 0;
                    r.end = true;
                    raw.push_back(std::move(r));
                    break;
                }
                if (type == 0x51 && body.size() == 3) {
                    r.tempo = body[0] << 16 | body[1] << 8 | body[2];
                } else if (type == 0x05) {
                    r.isLyric = true;
                    r.lyric.assign(body.begin(), body.end());
                } else if (type == 0x03 && t == 1 && song.title.empty()) {
                    song.title.assign(body.begin(), body.end());
                    continue;
                } else if (type == 0x21 && !body.empty()) {
                    port = body[0] & 1;
                    continue;
                } else {
                    continue;
                }
                r.event.status = 0;
                raw.push_back(std::move(r));
            } else if (status == 0xF0 || status == 0xF7) {
                running = 0;
                r.event.status = 0xF0;
                r.event.sysex = track.take(track.varlen());
                raw.push_back(std::move(r));
            } else if (status < 0xF0) {
                running = status;
                r.event.d1 = track.byte() & 0x7F;
                const uint8_t kind = status & 0xF0;
                if (kind != 0xC0 && kind != 0xD0) r.event.d2 = track.byte() & 0x7F;
                raw.push_back(std::move(r));
            } else {
                throw std::runtime_error("Unexpected system message in track");
            }
        } } catch (const CutOff&) {
            cut = true;
        }
        if (format == 2) trackStart = tick;
    }
    if (cut && raw.empty()) throw CutOff();

    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) {
        return a.tick != b.tick ? a.tick < b.tick : a.order < b.order;
    });

    // Convert ticks to seconds. SMPTE divisions have a fixed tick length.
    const bool smpte = division & 0x8000;
    double perTick = 0;
    if (smpte) {
        const int fps = 256 - (division >> 8);
        const int sub = division & 0xFF;
        if (fps <= 0 || sub == 0) throw std::runtime_error("Invalid SMPTE division");
        perTick = 1.0 / ((fps == 29 ? 29.97 : fps) * sub);
    } else {
        perTick = 0.5 / division;  // 120 BPM until told otherwise
    }

    double time = 0, last = 0;
    uint64_t lastTick = 0;
    song.timeBase = smpte ? 0 : int(division);
    for (auto& r : raw) {
        time += double(r.tick - lastTick) * perTick;
        lastTick = r.tick;
        if (!r.end) last = time;
        if (r.tempo && !smpte) {
            perTick = r.tempo * 1e-6 / division;
            song.tempos.push_back({time, 6e7 / r.tempo});
        }
        if (r.isLyric) {
            if (!r.lyric.empty()) song.lyrics.push_back({time, std::move(r.lyric)});
        } else if (r.event.status) {
            r.event.time = time;
            song.events.push_back(std::move(r.event));
        }
    }
    // Some files end their tracks minutes after the music; that is not a rest.
    song.duration = time - last > 30 ? last : time;
    return song;
}

std::vector<uint8_t> readFile(const std::string& utf8Path) {
    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + utf8Path);
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > 64u * 1024 * 1024) throw std::runtime_error("File is too large or unreadable");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
    if (!in) throw std::runtime_error("Cannot read " + utf8Path);
    return data;
}

}  // namespace cw
