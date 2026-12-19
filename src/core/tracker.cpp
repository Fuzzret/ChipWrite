// ProTracker-style MOD and FastTracker II XM playback. Both are read into the
// same model: MOD periods become notes, so one replayer serves them.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <stdexcept>

#include "tune.hpp"

namespace cw {
namespace {

struct Sample {
    std::vector<float> data;
    int loopStart = 0, loopLength = 0;  // 0 length: plays once
    bool pingPong = false;
    int volume = 64, finetune = 0, relative = 0, pan = 128;
};

struct Envelope {
    bool on = false, sustain = false, loop = false;
    int count = 0, hold = 0, from = 0, to = 0;
    std::array<int, 12> x{}, y{};

    int at(int tick) const {
        for (int i = 1; i < count; ++i)
            if (tick < x[i]) {
                const int width = std::max(1, x[i] - x[i - 1]);
                return y[i - 1] + (y[i] - y[i - 1]) * std::max(0, tick - x[i - 1]) / width;
            }
        return count ? y[count - 1] : 64;
    }
    void advance(int& tick, bool keyOn) const {
        if (sustain && keyOn && tick == x[hold]) return;
        ++tick;
        if (loop && tick >= x[to]) tick = x[from];
        if (count && tick > x[count - 1]) tick = x[count - 1];
    }
};

struct Instrument {
    std::vector<Sample> samples;
    std::array<uint8_t, 96> map{};
    Envelope volume, pan;
    int fadeout = 0;
};

struct Cell {
    uint8_t note = 0, instrument = 0, volume = 0, effect = 0, param = 0;  // note 97 releases
};

struct Pattern {
    int rows = 64;
    std::vector<Cell> cells;
};

struct Song {
    std::vector<uint8_t> order;
    std::vector<Pattern> patterns;
    std::vector<Instrument> instruments;
    std::vector<int> pans;
    int channels = 4, restart = 0, speed = 6, bpm = 125;
    bool linear = false, xm = false;
};

struct Voice {
    const Instrument* instrument = nullptr;
    const Sample* sample = nullptr;
    double position = 0, step = 0;
    int direction = 1;
    bool playing = false, keyOn = false;
    float period = 0, target = 0, periodOffset = 0;
    int note = 0, finetune = 0, volume = 0, volumeOffset = 0, pan = 128, fade = 65536;
    int volumeTick = 0, panTick = 0;
    float level = 0, wanted = 0, place = 0.5f;  // smoothed volume, to avoid clicks
    Cell cell;
    // Effects remember their last non-zero argument.
    int up = 0, down = 0, slide = 0, porta = 0, vibSpeed = 0, vibDepth = 0, vibAt = 0, tremSpeed = 0,
        tremDepth = 0, tremAt = 0, offset = 0, retrig = 0, fineUp = 0, fineDown = 0, global = 0, panSlide = 0;
    int loopRow = 0, loops = 0;
};

class TrackerTune : public Tune {
public:
    TrackerTune(std::shared_ptr<const Song> song, int rate)
        : Tune(rate, song->channels), song_(std::move(song)), voices_(song_->channels) {
        gain_ = float(std::min(0.35, 0.8 / std::sqrt(double(song_->channels))));
        speed_ = song_->speed;
        bpm_ = song_->bpm;
        for (int c = 0; c < song_->channels; ++c) voices_[c].pan = song_->pans[c];
    }

    // Plays through without sound to find where the song ends or repeats.
    double measure() {
        std::set<int> seen{0};
        double seconds = 0;
        while (seconds < 20 * 60 && !stopped_) {
            const int order = order_, row = row_;
            tick();
            seconds += 2.5 / bpm_;
            if (wrapped_) break;
            if ((order_ != order || (tick_ == 0 && row_ <= row && jumped_)) && !seen.insert(order_ * 256 + row_).second)
                break;
        }
        return seconds;
    }

protected:
    void sample(double speed, float* value, float* pan) override {
        if (untilTick_ <= 0) {
            tick();
            untilTick_ += rate_ * 2.5 / bpm_ / std::max(speed, 0.05);
        }
        untilTick_ -= 1;
        for (size_t c = 0; c < voices_.size(); ++c) {
            Voice& v = voices_[c];
            v.level += (v.wanted - v.level) * 0.02f;
            pan[c] = v.place;
            if (!v.playing || stopped_) continue;
            const Sample& s = *v.sample;
            const size_t i = size_t(v.position);
            size_t next = i + 1;
            if (s.loopLength && next >= size_t(s.loopStart + s.loopLength))
                next = s.pingPong ? i : size_t(s.loopStart);
            const float a = i < s.data.size() ? s.data[i] : 0, b = next < s.data.size() ? s.data[next] : 0;
            value[c] = (a + (b - a) * float(v.position - double(i))) * v.level;
            v.position += v.step * v.direction;
            if (!s.loopLength) {
                if (v.position >= s.data.size()) v.playing = false;
            } else if (s.pingPong) {
                const double end = s.loopStart + s.loopLength - 1;
                if (v.direction > 0 && v.position > end) {
                    v.direction = -1;
                    v.position = std::max<double>(s.loopStart, 2 * end - v.position);
                } else if (v.direction < 0 && v.position < s.loopStart) {
                    v.direction = 1;
                    v.position = std::min(end, 2.0 * s.loopStart - v.position);
                }
            } else if (v.position >= s.loopStart + s.loopLength) {
                v.position = s.loopStart + std::fmod(v.position - s.loopStart, double(s.loopLength));
            }
        }
    }

private:
    float periodFor(int note, int finetune) const {  // note 0 is C-0
        const double n = note + finetune / 128.0;
        return float(song_->linear ? 7680 - n * 64 : 1712 * std::pow(2.0, (48 - n) / 12));
    }
    double frequency(double period) const {
        if (song_->linear) return 8363 * std::pow(2.0, (4608 - period) / 768);
        return 8363 * 1712 / std::max(period, 20.0);
    }

    const Pattern* pattern() const {
        const size_t index = song_->order[order_];
        return index < song_->patterns.size() ? &song_->patterns[index] : nullptr;
    }
    int rows() const { return pattern() ? pattern()->rows : 64; }

    void trigger(Voice& v) {
        const Cell& c = v.cell;
        if (c.effect == 9 && c.param) v.offset = c.param;  // takes effect on this very note
        const bool glide = c.effect == 3 || c.effect == 5 || (song_->xm && c.volume >= 0xF0);
        if (c.instrument)
            v.instrument = c.instrument <= song_->instruments.size() ? &song_->instruments[c.instrument - 1] : nullptr;
        if (c.note == 97) {
            release(v);
        } else if (c.note && v.instrument && !v.instrument->samples.empty()) {
            const size_t which = v.instrument->map[std::clamp<int>(c.note - 1, 0, 95)];
            const Sample* s = which < v.instrument->samples.size() ? &v.instrument->samples[which] : nullptr;
            if (s) {
                const int note = c.note - 1 + s->relative;
                const int fine = c.effect == 14 && c.param >> 4 == 5 ? ((c.param & 15) - 8) * 16 : s->finetune;
                if (glide && v.playing) {
                    v.target = periodFor(note, fine);
                } else {
                    v.sample = s;
                    v.note = note;
                    v.finetune = fine;
                    v.period = v.target = periodFor(note, fine);
                    v.position = c.effect == 9 ? v.offset * 256.0 : 0;
                    v.direction = 1;
                    v.playing = !s->data.empty() && v.position < s->data.size();
                    v.vibAt = v.tremAt = 0;
                }
            }
        }
        if (c.instrument && c.note != 97 && v.sample) {
            v.volume = v.sample->volume;
            if (song_->xm) v.pan = v.sample->pan;
            v.keyOn = true;
            v.fade = 65536;
            v.volumeTick = v.panTick = 0;
        }
    }

    void release(Voice& v) {
        v.keyOn = false;
        if (!v.instrument || !v.instrument->volume.on) v.volume = 0;
    }

    void rowStart(Voice& v) {
        const Cell& c = v.cell;
        const int x = c.param >> 4, y = c.param & 15, p = c.param;
        auto keep = [p](int& memory) { if (p) memory = p; };
        switch (c.effect) {
            case 1: keep(v.up); break;
            case 2: keep(v.down); break;
            case 3: keep(v.porta); break;
            case 4: if (x) v.vibSpeed = x; if (y) v.vibDepth = y; break;
            case 7: if (x) v.tremSpeed = x; if (y) v.tremDepth = y; break;
            case 8: v.pan = p; break;
            case 5: case 6: case 10: keep(v.slide); break;
            case 17: keep(v.global); break;
            case 25: keep(v.panSlide); break;
            case 27: keep(v.retrig); break;
            default: break;
        }
        const int column = c.volume;
        if (song_->xm) {
            if (column >= 0x10 && column <= 0x50) v.volume = column - 0x10;
            else if (column >> 4 == 8) v.volume = std::max(0, v.volume - (column & 15));
            else if (column >> 4 == 9) v.volume = std::min(64, v.volume + (column & 15));
            else if (column >> 4 == 10) { if (column & 15) v.vibSpeed = column & 15; }
            else if (column >> 4 == 11) { if (column & 15) v.vibDepth = column & 15; }
            else if (column >> 4 == 12) v.pan = (column & 15) * 17;
            else if (column >> 4 == 15) { if (column & 15) v.porta = (column & 15) * 16; }
        }
        switch (c.effect) {
            case 11: jumpOrder_ = p; break;
            case 12: v.volume = std::min<int>(p, 64); break;
            case 13: breakRow_ = x * 10 + y; break;
            case 15:
                if (p == 0) stopped_ = true;
                else if (p < 32) speed_ = p;
                else bpm_ = p;
                break;
            case 16: globalVolume_ = std::min<int>(p, 64); break;
            case 33:
                if (x == 1) v.period -= y;
                if (x == 2) v.period += y;
                break;
            case 14:
                if (x == 1) { if (y) v.fineUp = y; v.period -= v.fineUp * 4; }
                if (x == 2) { if (y) v.fineDown = y; v.period += v.fineDown * 4; }
                if (x == 10) v.volume = std::min(64, v.volume + y);
                if (x == 11) v.volume = std::max(0, v.volume - y);
                if (x == 14 && !delaying_) rowDelay_ = y;
                if (x == 6) {
                    if (!y) v.loopRow = row_;
                    else if (!v.loops) { v.loops = y; loopTo_ = v.loopRow; }
                    else if (--v.loops) loopTo_ = v.loopRow;
                }
                break;
            default: break;
        }
    }

    static int slideBy(int value, int argument, int most) {
        const int up = argument >> 4, down = argument & 15;
        return std::clamp(value + (up ? up : -down), 0, most);
    }

    void everyTick(Voice& v) {
        const Cell& c = v.cell;
        const int x = c.param >> 4, y = c.param & 15;
        v.periodOffset = 0;
        v.volumeOffset = 0;
        const int column = song_->xm ? c.volume : 0;
        auto glide = [&] {
            const float by = float(v.porta * 4);
            if (v.period < v.target) v.period = std::min(v.target, v.period + by);
            else v.period = std::max(v.target, v.period - by);
        };
        auto vibrato = [&] {
            v.periodOffset = float(std::sin(v.vibAt * 6.2831853 / 64) * v.vibDepth * 8);
            if (tick_) v.vibAt = (v.vibAt + v.vibSpeed) & 63;
        };
        if (tick_) {
            if (column >> 4 == 6) v.volume = std::max(0, v.volume - (column & 15));
            if (column >> 4 == 7) v.volume = std::min(64, v.volume + (column & 15));
            if (column >> 4 == 13) v.pan = std::max(0, v.pan - (column & 15));
            if (column >> 4 == 14) v.pan = std::min(255, v.pan + (column & 15));
        }
        if (column >> 4 == 15 && tick_) glide();
        if (column >> 4 == 11) vibrato();
        switch (c.effect) {
            case 0:
                if (c.param) {
                    const int semitones = tick_ % 3 == 1 ? x : tick_ % 3 == 2 ? y : 0;
                    if (semitones) v.periodOffset = periodFor(v.note + semitones, v.finetune) - periodFor(v.note, v.finetune);
                }
                break;
            case 1: if (tick_) v.period -= v.up * 4; break;
            case 2: if (tick_) v.period += v.down * 4; break;
            case 3: if (tick_) glide(); break;
            case 5: if (tick_) { glide(); v.volume = slideBy(v.volume, v.slide, 64); } break;
            case 4: vibrato(); break;
            case 6: vibrato(); if (tick_) v.volume = slideBy(v.volume, v.slide, 64); break;
            case 10: if (tick_) v.volume = slideBy(v.volume, v.slide, 64); break;
            case 7:
                v.volumeOffset = int(std::sin(v.tremAt * 6.2831853 / 64) * v.tremDepth * 4);
                if (tick_) v.tremAt = (v.tremAt + v.tremSpeed) & 63;
                break;
            case 14:
                if (x == 9 && y && tick_ && tick_ % y == 0) restart(v);
                if (x == 12 && tick_ == y) v.volume = 0;
                if (x == 13 && y && tick_ == y) trigger(v);
                break;
            case 17: if (tick_) globalVolume_ = slideBy(globalVolume_, v.global, 64); break;
            case 20: if (tick_ == c.param) release(v); break;
            case 25: if (tick_) v.pan = slideBy(v.pan, v.panSlide, 255); break;
            case 27:
                if ((v.retrig & 15) && tick_ && tick_ % (v.retrig & 15) == 0) restart(v);
                break;
            default: break;
        }
        v.period = std::clamp(v.period, 20.0f, 32000.0f);
    }

    void restart(Voice& v) {
        if (!v.sample) return;
        v.position = 0;
        v.direction = 1;
        v.playing = !v.sample->data.empty();
    }

    // One tick of the song: new notes on the first of a row, then effects.
    void tick() {
        if (stopped_) {
            for (auto& v : voices_) v.wanted = 0;
            return;
        }
        if (tick_ == 0 && !delaying_) {
            const Pattern* p = pattern();
            for (size_t c = 0; c < voices_.size(); ++c) {
                Voice& v = voices_[c];
                v.cell = p && row_ < p->rows ? p->cells[size_t(row_) * voices_.size() + c] : Cell{};
                const bool later = v.cell.effect == 14 && v.cell.param >> 4 == 13 && (v.cell.param & 15);
                if (!later) trigger(v);
                rowStart(v);
            }
        }
        for (auto& v : voices_) {
            everyTick(v);
            const Instrument* in = v.instrument;
            float level = std::clamp(v.volume + v.volumeOffset, 0, 64) / 64.0f * globalVolume_ / 64.0f;
            int pan = v.pan;
            if (in && in->volume.on) {
                level *= in->volume.at(v.volumeTick) / 64.0f * v.fade / 65536.0f;
                in->volume.advance(v.volumeTick, v.keyOn);
                if (!v.keyOn) v.fade = std::max(0, v.fade - in->fadeout * 2);
            }
            if (in && in->pan.on) {
                pan += (in->pan.at(v.panTick) - 32) * (128 - std::abs(v.pan - 128)) / 32;
                in->pan.advance(v.panTick, v.keyOn);
            }
            v.wanted = level;
            v.place = std::clamp(pan, 0, 255) / 255.0f;
            v.step = frequency(v.period + v.periodOffset) / rate_;
        }
        jumped_ = false;
        if (++tick_ < speed_) return;
        tick_ = 0;
        if (rowDelay_ > 0) {  // the row plays again without new notes
            --rowDelay_;
            delaying_ = true;
            return;
        }
        delaying_ = false;
        nextRow();
    }

    void nextRow() {
        const int length = int(song_->order.size());
        if (jumpOrder_ >= 0 || breakRow_ >= 0) {
            const int to = jumpOrder_ >= 0 ? jumpOrder_ : order_ + 1;
            order_ = to;
            row_ = std::max(breakRow_, 0);
            jumpOrder_ = breakRow_ = loopTo_ = -1;
            jumped_ = true;
        } else if (loopTo_ >= 0) {
            row_ = loopTo_;
            loopTo_ = -1;
            return;
        } else if (++row_ >= rows()) {
            row_ = 0;
            ++order_;
        } else {
            return;
        }
        if (order_ >= length) {
            order_ = song_->restart < length ? song_->restart : 0;
            wrapped_ = true;
        }
        if (row_ >= rows()) row_ = 0;
    }

    std::shared_ptr<const Song> song_;
    std::vector<Voice> voices_;
    int order_ = 0, row_ = 0, tick_ = 0, speed_ = 6, bpm_ = 125, globalVolume_ = 64;
    int jumpOrder_ = -1, breakRow_ = -1, loopTo_ = -1, rowDelay_ = 0;
    bool delaying_ = false, stopped_ = false, wrapped_ = false, jumped_ = false;
    double untilTick_ = 0;
};

// Reads past the end give zero, so a cut-off file cannot go out of bounds.
struct Bytes {
    const std::vector<uint8_t>& d;
    uint8_t u8(size_t at) const { return at < d.size() ? d[at] : 0; }
    int le16(size_t at) const { return u8(at) | u8(at + 1) << 8; }
    uint32_t le32(size_t at) const { return uint32_t(le16(at)) | uint32_t(le16(at + 2)) << 16; }
    int be16(size_t at) const { return u8(at) << 8 | u8(at + 1); }
    std::string text(size_t at, size_t length) const {
        std::string out;
        for (size_t i = 0; i < length && u8(at + i); ++i)
            out += u8(at + i) >= 32 && u8(at + i) < 127 ? char(u8(at + i)) : ' ';
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }
};

std::shared_ptr<const Module> module(std::shared_ptr<const Song> song, const std::string& format,
                                     const std::string& title) {
    if (song->order.empty()) throw std::runtime_error("The module has no song in it");
    auto m = std::make_shared<Module>();
    m->format = format;
    m->title = title;
    const double seconds = TrackerTune(song, 8000).measure();
    m->seconds = [seconds](int) { return seconds; };
    m->open = [song](int rate, int) { return std::make_unique<TrackerTune>(song, rate); };
    return m;
}

void fixLoop(Sample& s, long long start, long long length) {
    const long long size = static_cast<long long>(s.data.size());
    if (start < 0 || start >= size || length < 2) return;
    s.loopStart = int(start);
    s.loopLength = int(std::min(length, size - start));
}

}  // namespace

std::shared_ptr<const Module> parseMod(const std::vector<uint8_t>& data) {
    if (data.size() < 1084) return nullptr;
    const Bytes b{data};
    const std::string tag(data.begin() + 1080, data.begin() + 1084);
    int channels = 0;
    if (tag == "M.K." || tag == "M!K!" || tag == "FLT4" || tag == "M&K!") channels = 4;
    else if (tag == "OCTA" || tag == "CD81") channels = 8;
    else if (tag[1] == 'C' && tag[2] == 'H' && tag[3] == 'N' && tag[0] >= '1' && tag[0] <= '9') channels = tag[0] - '0';
    else if (tag[2] == 'C' && tag[3] == 'H' && tag[0] >= '1' && tag[0] <= '3' && tag[1] >= '0' && tag[1] <= '9')
        channels = (tag[0] - '0') * 10 + tag[1] - '0';
    if (channels < 1 || channels > kTuneChannels) return nullptr;

    auto song = std::make_shared<Song>();
    song->channels = channels;
    for (int c = 0; c < channels; ++c) song->pans.push_back(c % 4 == 0 || c % 4 == 3 ? 56 : 200);
    const int length = std::min<int>(b.u8(950), 128);
    int patterns = 0;
    for (int i = 0; i < 128; ++i) patterns = std::max(patterns, b.u8(952 + i) + 1);
    for (int i = 0; i < length; ++i) song->order.push_back(b.u8(952 + i));
    size_t at = 1084;
    if (at + size_t(patterns) * 64 * channels * 4 > data.size()) throw std::runtime_error("The MOD file is cut off");
    for (int p = 0; p < patterns; ++p) {
        Pattern pattern;
        pattern.cells.resize(size_t(64) * channels);
        for (Cell& c : pattern.cells) {
            const int period = (b.u8(at) & 15) << 8 | b.u8(at + 1);
            c.instrument = uint8_t((b.u8(at) & 0xF0) | b.u8(at + 2) >> 4);
            c.effect = b.u8(at + 2) & 15;
            c.param = b.u8(at + 3);
            if (period) c.note = uint8_t(std::clamp(int(std::lround(48 - 12 * std::log2(period / 428.0))) + 1, 1, 96));
            at += 4;
        }
        song->patterns.push_back(std::move(pattern));
    }
    for (int i = 0; i < 31; ++i) {
        const size_t header = 20 + size_t(i) * 30;
        Instrument instrument;
        Sample s;
        const size_t size = size_t(b.be16(header + 22)) * 2;
        const int fine = b.u8(header + 24) & 15;
        s.finetune = (fine < 8 ? fine : fine - 16) * 16;
        s.volume = std::min<int>(b.u8(header + 25), 64);
        const size_t have = at < data.size() ? std::min(size, data.size() - at) : 0;
        s.data.resize(have);
        for (size_t n = 0; n < have; ++n) s.data[n] = int8_t(data[at + n]) / 128.0f;
        at += size;
        if (b.be16(header + 28) > 1) fixLoop(s, b.be16(header + 26) * 2LL, b.be16(header + 28) * 2LL);
        instrument.samples.push_back(std::move(s));
        song->instruments.push_back(std::move(instrument));
    }
    return module(std::move(song), "MOD", b.text(0, 20));
}

std::shared_ptr<const Module> parseXm(const std::vector<uint8_t>& data) {
    if (data.size() < 80 || std::memcmp(data.data(), "Extended Module: ", 17) != 0) return nullptr;
    const Bytes b{data};
    if (b.le16(58) < 0x0104) throw std::runtime_error("This XM file is in an old version that is not supported");
    auto song = std::make_shared<Song>();
    song->xm = true;
    const int length = std::min(b.le16(64), 256), channels = b.le16(68), patterns = std::min(b.le16(70), 256),
              instruments = std::min(b.le16(72), 255);
    if (channels < 1 || channels > kTuneChannels) throw std::runtime_error("Too many channels in the XM file");
    song->channels = channels;
    song->pans.assign(channels, 128);
    song->restart = b.le16(66);
    song->linear = b.le16(74) & 1;
    song->speed = std::clamp(b.le16(76), 1, 31);
    song->bpm = std::clamp(b.le16(78), 32, 255);
    for (int i = 0; i < length; ++i) song->order.push_back(b.u8(80 + i));

    size_t at = 60 + size_t(b.le32(60));
    for (int p = 0; p < patterns && at < data.size(); ++p) {
        Pattern pattern;
        pattern.rows = std::clamp(b.le16(at + 5), 1, 256);
        const size_t packed = b.le16(at + 7);
        size_t from = at + b.le32(at);
        const size_t end = from + packed;
        pattern.cells.resize(size_t(pattern.rows) * channels);
        for (Cell& c : pattern.cells) {
            if (from >= end) break;
            const uint8_t first = b.u8(from);
            const int mask = first & 0x80 ? first : 0x1F;
            if (first & 0x80) ++from;
            if (mask & 1) c.note = b.u8(from++);
            if (mask & 2) c.instrument = b.u8(from++);
            if (mask & 4) c.volume = b.u8(from++);
            if (mask & 8) c.effect = b.u8(from++);
            if (mask & 16) c.param = b.u8(from++);
            if (c.note > 97) c.note = 0;
        }
        song->patterns.push_back(std::move(pattern));
        if (end <= at) break;
        at = end;
    }

    for (int i = 0; i < instruments && at < data.size(); ++i) {
        Instrument in;
        const size_t start = at, size = b.le32(at);
        const int samples = std::min(b.le16(at + 27), 32);
        at = start + std::max<size_t>(size, 29);
        if (samples == 0) {
            song->instruments.push_back(std::move(in));
            continue;
        }
        const size_t headerSize = std::max<size_t>(b.le32(start + 29), 40);
        for (int n = 0; n < 96; ++n) in.map[n] = b.u8(start + 33 + n);
        auto envelope = [&](Envelope& e, size_t points, size_t count, size_t marks, size_t type) {
            e.count = std::min<int>(b.u8(start + count), 12);
            for (int n = 0; n < e.count; ++n) {
                e.x[n] = b.le16(start + points + n * 4);
                e.y[n] = std::min(b.le16(start + points + n * 4 + 2), 64);
            }
            const int flags = b.u8(start + type), last = std::max(e.count - 1, 0);
            e.on = (flags & 1) && e.count > 0;
            e.sustain = flags & 2;
            e.loop = flags & 4;
            e.hold = std::min<int>(b.u8(start + marks), last);
            e.from = std::min<int>(b.u8(start + marks + 1), last);
            e.to = std::min<int>(b.u8(start + marks + 2), last);
        };
        envelope(in.volume, 129, 225, 227, 233);
        envelope(in.pan, 177, 226, 230, 234);
        in.fadeout = b.le16(start + 239);

        struct Header { size_t length, loopStart, loopLength; int type; };
        std::vector<Header> headers;
        for (int n = 0; n < samples; ++n) {
            const size_t h = at + size_t(n) * headerSize;
            Sample s;
            s.volume = std::min<int>(b.u8(h + 12), 64);
            s.finetune = int8_t(b.u8(h + 13));
            s.pan = b.u8(h + 15);
            s.relative = int8_t(b.u8(h + 16));
            headers.push_back({b.le32(h), b.le32(h + 4), b.le32(h + 8), b.u8(h + 14)});
            in.samples.push_back(std::move(s));
        }
        at += size_t(samples) * headerSize;
        for (int n = 0; n < samples; ++n) {  // stored as differences
            const Header& h = headers[n];
            Sample& s = in.samples[n];
            const int width = h.type & 16 ? 2 : 1;
            const size_t have = at < data.size() ? std::min(h.length, data.size() - at) / width : 0;
            s.data.resize(have);
            uint16_t sum = 0;
            for (size_t k = 0; k < have; ++k) {
                sum = uint16_t(sum + (width == 2 ? b.le16(at + k * 2) : b.u8(at + k)));
                s.data[k] = width == 2 ? int16_t(sum) / 32768.0f : int8_t(sum & 255) / 128.0f;
            }
            at += h.length;
            if (h.type & 3) fixLoop(s, static_cast<long long>(h.loopStart / width), static_cast<long long>(h.loopLength / width));
            s.pingPong = (h.type & 3) >= 2;
        }
        song->instruments.push_back(std::move(in));
    }
    return module(std::move(song), "XM", b.text(17, 20));
}

}  // namespace cw
