// Scream Tracker 3 (S3M) and Impulse Tracker (IT) playback. Their effects are
// alike, so both are read into one model. S3M's AdLib instruments and IT's MIDI
// output are not played.
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <stdexcept>

#include "chiptune.hpp"

namespace cw {
namespace {

constexpr int kNone = 255, kOff = 254, kCut = 253, kFade = 252;  // in place of a note or volume
constexpr double kPeriodClock = 8363.0 * 1712;

struct Bytes {  // reads past the end give zero
    const std::vector<uint8_t>& d;
    uint8_t u8(size_t at) const { return at < d.size() ? d[at] : 0; }
    int le16(size_t at) const { return u8(at) | u8(at + 1) << 8; }
    uint32_t le32(size_t at) const { return uint32_t(le16(at)) | uint32_t(le16(at + 2)) << 16; }
    bool tag(size_t at, const char* s) const {
        for (size_t i = 0; s[i]; ++i)
            if (u8(at + i) != uint8_t(s[i])) return false;
        return true;
    }
};

struct Loop {
    int start = 0, end = 0;
    bool pingPong = false;
    explicit operator bool() const { return end > start; }
};

struct Sample {
    std::vector<float> data;
    Loop loop, sustain;
    int volume = 64, level = 64, pan = -1;  // pan 0..64, or none of its own
    double rate = 8363;                     // at middle C
    int vibSpeed = 0, vibDepth = 0, vibRate = 0, vibType = 0;
};

struct Envelope {
    bool on = false, loop = false, sustain = false, filter = false;
    int count = 0, loopFrom = 0, loopTo = 0, holdFrom = 0, holdTo = 0;
    std::array<int, 25> x{}, y{};

    float at(int tick) const {
        for (int i = 1; i < count; ++i)
            if (tick < x[i])
                return float(y[i - 1]) + float(y[i] - y[i - 1]) * float(std::max(0, tick - x[i - 1])) /
                                             float(std::max(1, x[i] - x[i - 1]));
        return count ? float(y[count - 1]) : 0.0f;
    }
    bool advance(int& tick, bool keyOn) const {  // true once it has run out
        ++tick;
        if (sustain && keyOn) {
            if (tick > x[holdTo]) tick = x[holdFrom];
        } else if (loop) {
            if (tick > x[loopTo]) tick = x[loopFrom];
        } else if (count && tick >= x[count - 1]) {
            tick = x[count - 1];
            return true;
        }
        return false;
    }
};

struct Instrument {
    std::array<uint8_t, 120> note{}, sample{};  // sample 0: none
    int newNote = 0, check = 0, checkAction = 0, fadeout = 0, level = 128, pan = -1, spread = 0, centre = 60;
    int cutoff = 127, resonance = 0;
    Envelope volume, panning, pitch;
};

struct Cell {
    uint8_t note = kNone, instrument = 0, volume = kNone, effect = 0, param = 0;
};

struct Pattern {
    int rows = 64;
    std::vector<Cell> cells;
};

struct Song {
    bool it = false, linear = false, oldEffects = false, linkGlide = false, useInstruments = false, fastSlides = false;
    int channels = 1, speed = 6, bpm = 125, global = 128;
    double mix = 0.25;
    std::vector<uint8_t> order;
    std::vector<Pattern> patterns;
    std::vector<Sample> samples;
    std::vector<Instrument> instruments;
    std::vector<int> pans, levels;
};

struct Voice {  // one sounding note
    const Sample* sample = nullptr;
    const Instrument* instrument = nullptr;
    int host = 0, key = 0;
    bool playing = false, keyOn = false, fading = false;
    double position = 0, step = 0, frequency = 0;
    int direction = 1, fade = 1024;
    int volume = 64, channelLevel = 64, pan = 32;
    int volumeTick = 0, panTick = 0, pitchTick = 0;
    bool volumeOn = false, panOn = false, pitchOn = false;
    int autoAt = 0, autoDepth = 0;
    int cutoff = 127, resonance = 0;
    float level = 0, wanted = 0, place = 0.5f;
    float a = 1, b = 0, c = 0, y1 = 0, y2 = 0;  // filter
    bool filtered = false;
};

struct Channel {
    Voice voice;
    Cell cell;
    int instrument = 0;
    double target = 0;
    double bend = 1;  // vibrato and arpeggio, for this tick only
    int volumeShift = 0, panShift = 0;
    bool hush = false;  // tremor
    int channelLevel = 64, pan = 32, newNote = -1;
    int volumeKept = 64;  // for a note that names no instrument
    int any = 0;          // S3M: one memory for most effects
    int slide = 0, pitchSlide = 0, glide = 0, arpeggio = 0, tremor = 0, levelSlide = 0, offset = 0, high = 0,
        panSlide = 0, retrig = 0, globalSlide = 0, special = 0, tempo = 0, volumeColumn = 0;
    int vibSpeed = 0, vibDepth = 0, vibAt = 0, vibShape = 0, tremSpeed = 0, tremDepth = 0, tremAt = 0, tremShape = 0;
    int pbSpeed = 0, pbDepth = 0, pbAt = 0, pbShape = 0;
    int tremorAt = 0, retrigAt = 0, loopRow = 0, loops = 0;
    bool fineVibrato = false;
};

class ImpulseTune : public Tune {
public:
    ImpulseTune(std::shared_ptr<const Song> song, int rate)
        : Tune(rate, std::min(song->channels, kTuneChannels)), song_(std::move(song)), channels_(song_->channels) {
        gain_ = float(song_->mix);
        speed_ = song_->speed;
        bpm_ = song_->bpm;
        global_ = song_->global;
        for (int c = 0; c < song_->channels; ++c) {
            channels_[c].pan = song_->pans[c];
            channels_[c].channelLevel = song_->levels[c];
        }
        settleOrder();
    }

    // Plays through without sound to find where the song ends or repeats.
    double measure() {
        std::set<int> seen{order_ * 256};
        double seconds = 0;
        silent_ = true;
        while (seconds < 20 * 60) {
            const int order = order_, row = row_;
            tick();
            seconds += 2.5 / bpm_;
            if (wrapped_) break;
            if ((order_ != order || (tick_ == 0 && jumped_ && row_ <= row)) && !seen.insert(order_ * 256 + row_).second)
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
        for (size_t c = 0; c < channels_.size(); ++c) {  // past 32, channels share a lane
            const size_t lane = c % size_t(kTuneChannels);
            if (c < size_t(kTuneChannels)) pan[lane] = channels_[c].voice.place;
            value[lane] += next(channels_[c].voice);
        }
        for (Voice& v : old_) value[v.host % kTuneChannels] += next(v);
    }

private:
    static float next(Voice& v) {
        v.level += (v.wanted - v.level) * 0.02f;
        if (!v.playing) return 0;
        const Sample& s = *v.sample;
        const Loop& loop = v.keyOn && s.sustain ? s.sustain : s.loop;
        const size_t i = size_t(v.position);
        size_t after = i + 1;
        if (loop && int(after) >= loop.end) after = loop.pingPong ? i : size_t(loop.start);
        const float a = i < s.data.size() ? s.data[i] : 0, b = after < s.data.size() ? s.data[after] : 0;
        float out = a + (b - a) * float(v.position - double(i));
        v.position += v.step * v.direction;
        if (!loop) {
            if (v.position >= double(s.data.size()) || v.position < 0) v.playing = false;
        } else if (loop.pingPong) {
            const double end = loop.end - 1;
            if (v.direction > 0 && v.position > end) {
                v.direction = -1;
                v.position = std::max<double>(loop.start, 2 * end - v.position);
            } else if (v.direction < 0 && v.position < loop.start) {
                v.direction = 1;
                v.position = std::min(end, 2.0 * loop.start - v.position);
            }
        } else if (v.position >= loop.end || v.position < 0) {
            v.direction = 1;
            v.position = loop.start + std::fmod(std::abs(v.position - loop.start), double(loop.end - loop.start));
        }
        if (v.filtered) {
            out = std::clamp(out * v.a + v.y1 * v.b + v.y2 * v.c, -4.0f, 4.0f);
            v.y2 = v.y1;
            v.y1 = out;
        }
        return out * v.level;
    }

    // --- pitch
    void slidePitch(Voice& v, double sixteenths) const {  // of a semitone, upwards
        if (v.frequency <= 0) return;
        if (song_->linear) v.frequency *= std::pow(2.0, sixteenths / 192);
        else v.frequency = kPeriodClock / std::max(kPeriodClock / v.frequency - sixteenths * 4, 28.0);
        v.frequency = std::clamp(v.frequency, 16.0, 400000.0);
    }
    void glide(Channel& ch, int amount) const {
        Voice& v = ch.voice;
        if (ch.target <= 0 || v.frequency <= 0 || v.frequency == ch.target) return;
        const bool up = v.frequency < ch.target;
        slidePitch(v, up ? amount : -amount);
        if (up == (v.frequency > ch.target)) v.frequency = ch.target;
    }
    static double pitchOf(const Sample& s, int note) { return s.rate * std::pow(2.0, (note - 60) / 12.0); }

    static float shape(int kind, int at) {  // a cycle is 64 steps
        at &= 63;
        switch (kind & 3) {
            case 1: return float(32 - at) / 32;
            case 2: return at < 32 ? 1.0f : -1.0f;
            default: return float(std::sin(at * 6.283185307 / 64));
        }
    }

    // --- notes
    static void release(Voice& v) {
        v.keyOn = false;
        if (v.instrument && (!v.volumeOn || v.instrument->volume.loop)) v.fading = true;
    }
    static void act(Voice& v, int action) {  // 0 cut, 1 nothing, 2 off, 3 fade
        if (action == 0) v.playing = false;
        if (action == 2) release(v);
        if (action == 3) v.fading = true;
    }

    // A new note is coming: what becomes of the old one.
    void retire(Channel& ch, const Instrument* fresh, int key, const Sample* sample) {
        Voice& v = ch.voice;
        if (!fresh) return;
        auto same = [&](const Voice& o) {
            return o.instrument == fresh && (fresh->check == 3 || (fresh->check == 1 && o.key == key) ||
                                             (fresh->check == 2 && o.sample == sample));
        };
        static constexpr int kActions[4] = {0, 2, 3, 0};
        const int duplicate = kActions[fresh->checkAction & 3];
        for (Voice& o : old_)
            if (o.host == v.host && same(o)) act(o, duplicate);
        if (!v.playing || !v.instrument) return;
        int action = ch.newNote >= 0 ? ch.newNote : v.instrument->newNote;
        if (same(v)) action = duplicate;
        if (action == 0) return;
        Voice kept = v;
        act(kept, action);
        if (old_.size() >= 96) old_.erase(old_.begin());
        old_.push_back(kept);
    }

    void trigger(Channel& ch) {
        const Cell& c = ch.cell;
        Voice& v = ch.voice;
        if (c.instrument) ch.instrument = c.instrument;
        if (c.note == kOff) return release(v);
        if (c.note == kCut) { v.playing = false; return; }
        if (c.note == kFade) { v.fading = true; return; }
        if (c.note >= 120 && !c.instrument) return;

        const Instrument* in = nullptr;
        const Sample* s = nullptr;
        const int key = c.note < 120 ? c.note : v.key;
        int note = key, number = ch.instrument;
        if (song_->useInstruments) {
            if (number >= 1 && number <= int(song_->instruments.size())) {
                in = &song_->instruments[number - 1];
                note = in->note[key];
                number = in->sample[key];
            } else {
                number = 0;
            }
        }
        if (number >= 1 && number <= int(song_->samples.size())) s = &song_->samples[number - 1];
        if (c.note < 120) {
            const bool gliding = c.effect == 'G' || c.effect == 'L' || (song_->it && c.volume >= 193 && c.volume <= 202);
            if (gliding && v.playing && s) {
                ch.target = pitchOf(*v.sample, note);
            } else {
                retire(ch, in, key, s);
                const float before = v.playing ? v.level : 0;  // no click when a note takes over
                const int host = v.host;
                v = Voice{};
                v.host = host;
                if (!s || s->data.empty()) return;
                v.sample = s;
                v.instrument = in;
                v.key = key;
                v.level = before;
                v.frequency = ch.target = pitchOf(*s, note);
                v.playing = v.keyOn = true;
                v.volume = ch.volumeKept;
                if (c.effect == 'O') {
                    if (c.param) ch.offset = c.param;
                    const double at = ch.offset * 256.0 + ch.high * 65536.0;
                    if (at < double(s->data.size())) v.position = at;
                    else if (song_->oldEffects) v.position = double(s->data.size() - 1);
                }
                if (in) {
                    v.volumeOn = in->volume.on;
                    v.panOn = in->panning.on;
                    v.pitchOn = in->pitch.on;
                    v.cutoff = in->cutoff;
                    v.resonance = in->resonance;
                    if (in->pan >= 0) ch.pan = in->pan;
                }
                if (s->pan >= 0) ch.pan = s->pan;
                if (in && in->spread) ch.pan = std::clamp(ch.pan + (key - in->centre) * in->spread / 32, 0, 64);
                ch.vibAt = ch.tremAt = 0;
            }
        }
        if (c.instrument && s) ch.volumeKept = v.volume = s->volume;
    }

    // --- effects
    int memory(Channel& ch, int& own, int param) const {
        int& m = song_->it ? own : ch.any;
        if (param) m = param;
        return m;
    }
    static void both(int param, int& speed, int& depth) {
        if (param >> 4) speed = param >> 4;
        if (param & 15) depth = param & 15;
    }

    // D and its relatives: x up, y down, with F marking one step on the first tick.
    int slideStep(int p) const {
        const int x = p >> 4, y = p & 15;
        if (x && y == 15) return tick_ == 0 ? x : 0;
        if (y && x == 15) return tick_ == 0 ? -y : 0;
        if (tick_ == 0 && !song_->fastSlides) return 0;
        return x && !y ? x : y && !x ? -y : 0;
    }
    void pitchEffect(Channel& ch, int p, int sign) const {
        if (p >= 0xF0) { if (tick_ == 0) slidePitch(ch.voice, sign * (p & 15)); }
        else if (p >= 0xE0) { if (tick_ == 0) slidePitch(ch.voice, sign * (p & 15) / 4.0); }
        else if (tick_) slidePitch(ch.voice, sign * p);
    }
    void vibrato(Channel& ch) const {
        const bool finer = song_->it && !song_->oldEffects;
        const double depth = ch.vibDepth * (finer ? 1.0 : 2.0) / (ch.fineVibrato ? 4 : 1) * shape(ch.vibShape, ch.vibAt);
        Voice bent = ch.voice;
        slidePitch(bent, depth);
        if (ch.voice.frequency > 0) ch.bend *= bent.frequency / ch.voice.frequency;
        if (tick_ || finer) ch.vibAt = (ch.vibAt + ch.vibSpeed) & 63;
    }
    static void restart(Voice& v) {
        if (!v.sample || v.sample->data.empty()) return;
        v.position = 0;
        v.direction = 1;
        v.playing = true;
    }

    void volumeColumn(Channel& ch) const {
        const int c = ch.cell.volume;
        if (c == kNone) return;
        Voice& v = ch.voice;
        if (c <= 64) { if (tick_ == 0) v.volume = c; return; }
        if (c >= 128 && c <= 192) { if (tick_ == 0) ch.pan = c - 128; return; }
        if (!song_->it) return;
        if (c < 125) {
            const int n = (c - 65) % 10, kind = (c - 65) / 10;
            if (kind < 4) {  // 0 and 1 move once, 2 and 3 on every tick but the first
                if (n) ch.volumeColumn = n;
                if ((tick_ == 0) == (kind < 2))
                    v.volume = std::clamp(v.volume + (kind & 1 ? -ch.volumeColumn : ch.volumeColumn), 0, 64);
            } else {
                if (n) ch.pitchSlide = n * 4;
                if (tick_) slidePitch(v, kind == 4 ? -ch.pitchSlide : ch.pitchSlide);
            }
        } else if (c >= 193 && c <= 202) {
            static constexpr int kGlides[10] = {0, 1, 4, 8, 16, 32, 64, 96, 128, 255};
            if (c > 193) ch.glide = kGlides[c - 193];
            if (tick_) glide(ch, ch.glide);
        } else if (c >= 203 && c <= 212) {
            if (c > 203) ch.vibDepth = c - 203;
            ch.fineVibrato = false;
            vibrato(ch);
        }
    }

    void special(Channel& ch, int index) {
        Voice& v = ch.voice;
        const int p = memory(ch, ch.special, ch.cell.param), x = p >> 4, y = p & 15;
        if (x == 12 && tick_ == std::max(y, 1)) v.playing = false;
        if (x == 13 && tick_ == std::max(y, 1)) {
            trigger(ch);
            if (ch.cell.volume <= 64) v.volume = ch.cell.volume;
        }
        if (tick_) return;
        switch (x) {
            case 3: ch.vibShape = y; break;
            case 4: ch.tremShape = y; break;
            case 5: ch.pbShape = y; break;
            case 6: extraTicks_ += y; break;
            case 7:
                if (!song_->it) break;
                if (y < 3) {
                    static constexpr int kActions[3] = {0, 2, 3};
                    for (Voice& o : old_)
                        if (o.host == index) act(o, kActions[y]);
                } else if (y < 7) {
                    ch.newNote = y - 3;
                } else if (y < 9) {
                    v.volumeOn = y == 8;
                } else if (y < 11) {
                    v.panOn = y == 10;
                } else if (y < 13) {
                    v.pitchOn = y == 12;
                }
                break;
            case 8: ch.pan = y * 64 / 15; break;
            case 10: ch.high = y; break;
            case 11:
                if (!y) ch.loopRow = row_;
                else if (!ch.loops) { ch.loops = y; loopTo_ = ch.loopRow; }
                else if (--ch.loops) loopTo_ = ch.loopRow;
                else ch.loopRow = row_ + 1;
                break;
            case 14: if (!rowDelay_ && !delaying_) rowDelay_ = y; break;
            default: break;
        }
    }

    void effect(Channel& ch, int index) {
        Voice& v = ch.voice;
        const int p = ch.cell.param;
        ch.bend = 1;
        ch.volumeShift = ch.panShift = 0;
        ch.hush = false;
        volumeColumn(ch);
        auto volumeSlide = [&] { v.volume = std::clamp(v.volume + slideStep(memory(ch, ch.slide, p)), 0, 64); };
        switch (ch.cell.effect) {
            case 'A': if (!tick_ && p) speed_ = p; break;
            case 'B': if (!tick_) jumpOrder_ = p; break;
            case 'C': if (!tick_) breakRow_ = song_->it ? p : (p >> 4) * 10 + (p & 15); break;
            case 'D': volumeSlide(); break;
            case 'E': pitchEffect(ch, memory(ch, ch.pitchSlide, p), -1); break;
            case 'F': pitchEffect(ch, memory(ch, ch.pitchSlide, p), 1); break;
            case 'G': {
                int& own = song_->linkGlide ? ch.pitchSlide : ch.glide;
                if (p) own = p;
                if (tick_) glide(ch, own);
                break;
            }
            case 'H': case 'U':
                if (!tick_) both(p, ch.vibSpeed, ch.vibDepth);
                ch.fineVibrato = ch.cell.effect == 'U';
                vibrato(ch);
                break;
            case 'I': {
                const int m = memory(ch, ch.tremor, p), extra = song_->it && !song_->oldEffects ? 0 : 1;
                const int on = std::max(1, (m >> 4) + extra), off = std::max(1, (m & 15) + extra);
                ch.hush = ch.tremorAt % (on + off) >= on;
                ++ch.tremorAt;
                break;
            }
            case 'J': {
                const int m = memory(ch, ch.arpeggio, p);
                const int semitones = tick_ % 3 == 1 ? m >> 4 : tick_ % 3 == 2 ? m & 15 : 0;
                ch.bend *= std::pow(2.0, semitones / 12.0);
                break;
            }
            case 'K': ch.fineVibrato = false; vibrato(ch); volumeSlide(); break;
            case 'L': if (tick_) glide(ch, song_->linkGlide ? ch.pitchSlide : ch.glide); volumeSlide(); break;
            case 'M': if (!tick_ && p <= 64) ch.channelLevel = p; break;
            case 'N':
                ch.channelLevel = std::clamp(ch.channelLevel + slideStep(memory(ch, ch.levelSlide, p)), 0, 64);
                break;
            case 'P': ch.pan = std::clamp(ch.pan - slideStep(memory(ch, ch.panSlide, p)), 0, 64); break;
            case 'Q': {
                const int m = memory(ch, ch.retrig, p), every = std::max(1, m & 15);
                if (!tick_ && ch.cell.note < 120) {
                    ch.retrigAt = 0;
                } else if (++ch.retrigAt >= every) {
                    ch.retrigAt = 0;
                    static constexpr int kAdd[16] = {0, -1, -2, -4, -8, -16, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0};
                    int volume = v.volume + kAdd[m >> 4];
                    if (m >> 4 == 6) volume = volume * 2 / 3;
                    if (m >> 4 == 7) volume /= 2;
                    if (m >> 4 == 14) volume = volume * 3 / 2;
                    if (m >> 4 == 15) volume *= 2;
                    v.volume = std::clamp(volume, 0, 64);
                    restart(v);
                }
                break;
            }
            case 'R':
                if (!tick_) both(p, ch.tremSpeed, ch.tremDepth);
                ch.volumeShift = int(shape(ch.tremShape, ch.tremAt) * float(ch.tremDepth) * (song_->it ? 2 : 4));
                ch.tremAt = (ch.tremAt + ch.tremSpeed) & 63;
                break;
            case 'S': special(ch, index); break;
            case 'T': {
                const int m = memory(ch, ch.tempo, p);
                if (m >= 32) { if (!tick_) bpm_ = m; }
                else if (song_->it && tick_) bpm_ = std::clamp(bpm_ + (m < 16 ? -m : m & 15), 32, 255);
                break;
            }
            case 'V': if (!tick_) global_ = std::min(song_->it ? p : p * 2, 128); break;
            case 'W':
                global_ = std::clamp(global_ + slideStep(memory(ch, ch.globalSlide, p)) * (song_->it ? 1 : 2), 0, 128);
                break;
            case 'X': if (!tick_) ch.pan = song_->it ? (p + 1) / 4 : std::min(p, 128) / 2; break;
            case 'Y':
                if (!tick_) both(p, ch.pbSpeed, ch.pbDepth);
                ch.panShift = int(shape(ch.pbShape, ch.pbAt / 4) * float(ch.pbDepth) * 2);
                ch.pbAt = (ch.pbAt + ch.pbSpeed) & 255;
                break;
            case 'Z':  // the filter macros nearly every song uses
                if (!tick_ && song_->it) {
                    if (p < 0x80) v.cutoff = p;
                    else if (p < 0x90) v.resonance = (p & 15) * 8;
                }
                break;
            default: break;
        }
        ch.volumeKept = v.volume;
        v.pan = std::clamp(ch.pan + ch.panShift, 0, 64);
        v.channelLevel = ch.channelLevel;
    }

    void setFilter(Voice& v, float cutoff) const {
        v.filtered = cutoff < 127 || v.resonance > 0;
        if (!v.filtered) return;
        const double fc = std::min(110.0 * std::pow(2.0, cutoff / 24.0 + 0.25), rate_ / 2.0) * 6.283185307 / rate_;
        const double damp = std::pow(10.0, -v.resonance * (24.0 / 128) / 20);
        const double d = (2 * damp - std::min((1 - 2 * damp) * fc, 2.0)) / fc, e = 1 / (fc * fc);
        v.a = float(1 / (1 + d + e));
        v.b = float((d + e + e) / (1 + d + e));
        v.c = float(-e / (1 + d + e));
    }

    // Envelopes, fading and the final level and pitch of one voice for this tick.
    void shapeVoice(Voice& v, double bend, int shift, bool hush) const {
        if (!v.playing || silent_) return;
        const Sample& s = *v.sample;
        float level = float(std::clamp(v.volume + shift, 0, 64)) / 64 * float(v.channelLevel) / 64 * float(s.level) / 64 *
                      float(global_) / 128;
        float pan = float(v.pan), cutoff = float(v.cutoff);
        double frequency = v.frequency * bend;
        if (const Instrument* in = v.instrument) {
            level *= float(in->level) / 128;
            if (v.volumeOn) {
                const float y = in->volume.at(v.volumeTick);
                level *= y / 64;
                if (in->volume.advance(v.volumeTick, v.keyOn)) {
                    v.fading = true;
                    if (y <= 0) v.playing = false;
                }
            }
            if (v.panOn) {
                pan += in->panning.at(v.panTick) * (32 - std::abs(pan - 32)) / 32;
                in->panning.advance(v.panTick, v.keyOn);
            }
            if (v.pitchOn) {
                const float y = in->pitch.at(v.pitchTick);
                if (in->pitch.filter) cutoff *= std::clamp((y + 32) / 64, 0.0f, 1.0f);
                else frequency *= std::pow(2.0, y / 24.0);
                in->pitch.advance(v.pitchTick, v.keyOn);
            }
            level *= float(v.fade) / 1024;
            if (v.fading && (v.fade -= in->fadeout) <= 0) v.playing = false;
        }
        if (s.vibDepth) {
            v.autoDepth = std::min(v.autoDepth + s.vibRate, s.vibDepth * 256);
            const float swing = shape(s.vibType, v.autoAt / 4) * float(v.autoDepth) / 256;
            v.autoAt = (v.autoAt + s.vibSpeed) & 255;
            frequency *= std::pow(2.0, swing / 768);
        }
        v.wanted = hush ? 0 : level;
        v.place = std::clamp(pan, 0.0f, 64.0f) / 64;
        v.step = std::min(frequency / rate_, 4096.0);
        setFilter(v, cutoff);
    }

    // --- the song
    void settleOrder() {  // skips markers; past the end it starts over
        const int length = int(song_->order.size());
        for (int guard = 0; guard < 2 * length + 2; ++guard) {
            if (order_ >= length || song_->order[order_] == 255) {
                order_ = 0;
                wrapped_ = started_;
            } else if (song_->order[order_] == 254) {
                ++order_;
            } else {
                break;
            }
        }
        started_ = true;
    }
    const Pattern* pattern() const {
        const size_t index = order_ < int(song_->order.size()) ? song_->order[order_] : 255;
        return index < song_->patterns.size() ? &song_->patterns[index] : nullptr;
    }
    int rows() const { return pattern() ? pattern()->rows : 64; }

    void tick() {
        if (tick_ == 0 && !delaying_) {
            const Pattern* p = pattern();
            for (size_t c = 0; c < channels_.size(); ++c) {
                Channel& ch = channels_[c];
                ch.voice.host = int(c);
                ch.cell = p && row_ < p->rows ? p->cells[size_t(row_) * channels_.size() + c] : Cell{};
                const int param = ch.cell.param ? ch.cell.param : song_->it ? ch.special : ch.any;
                if (!(ch.cell.effect == 'S' && param >> 4 == 13)) trigger(ch);
            }
        }
        for (size_t c = 0; c < channels_.size(); ++c) effect(channels_[c], int(c));
        for (Channel& ch : channels_) shapeVoice(ch.voice, ch.bend, ch.volumeShift, ch.hush);
        for (Voice& v : old_) shapeVoice(v, 1, 0, false);
        std::erase_if(old_, [&](const Voice& v) { return !v.playing || silent_; });
        jumped_ = false;
        if (++tick_ < speed_ + extraTicks_) return;
        tick_ = extraTicks_ = 0;
        if (rowDelay_ > 0) {  // the row plays again without new notes
            --rowDelay_;
            delaying_ = true;
            return;
        }
        delaying_ = false;
        nextRow();
    }
    void nextRow() {
        if (jumpOrder_ >= 0 || breakRow_ >= 0) {
            order_ = jumpOrder_ >= 0 ? jumpOrder_ : order_ + 1;
            row_ = std::max(breakRow_, 0);
            jumpOrder_ = breakRow_ = loopTo_ = -1;
            jumped_ = true;
        } else if (loopTo_ >= 0) {
            row_ = loopTo_;
            loopTo_ = -1;
            return;
        } else if (++row_ < rows()) {
            return;
        } else {
            row_ = 0;
            ++order_;
        }
        for (Channel& ch : channels_) ch.loopRow = 0;
        settleOrder();
        if (row_ >= rows()) row_ = 0;
    }

    std::shared_ptr<const Song> song_;
    std::vector<Channel> channels_;
    std::vector<Voice> old_;  // notes running on under newer ones
    int order_ = 0, row_ = 0, tick_ = 0, speed_ = 6, bpm_ = 125, global_ = 128, extraTicks_ = 0;
    int jumpOrder_ = -1, breakRow_ = -1, loopTo_ = -1, rowDelay_ = 0;
    bool delaying_ = false, wrapped_ = false, jumped_ = false, started_ = false, silent_ = false;
    double untilTick_ = 0;
};

// Keeps only the channels that are used.
void compact(Song& song) {
    std::vector<bool> used(64, false);
    const int all = song.channels;
    for (const Pattern& p : song.patterns)
        for (size_t i = 0; i < p.cells.size(); ++i) {
            const Cell& c = p.cells[i];
            if (c.note != kNone || c.instrument || c.effect) used[i % size_t(all)] = true;
        }
    std::vector<int> keep, pans, levels;
    for (int c = 0; c < all; ++c)
        if (used[c]) keep.push_back(c);
    if (keep.empty()) keep.push_back(0);
    for (Pattern& p : song.patterns) {
        std::vector<Cell> cells;
        cells.reserve(size_t(p.rows) * keep.size());
        for (int r = 0; r < p.rows; ++r)
            for (int c : keep) cells.push_back(p.cells[size_t(r) * all + c]);
        p.cells = std::move(cells);
    }
    for (int c : keep) {
        pans.push_back(song.pans[c]);
        levels.push_back(song.levels[c]);
    }
    song.pans = std::move(pans);
    song.levels = std::move(levels);
    song.channels = int(keep.size());
}

std::shared_ptr<const Module> finish(std::shared_ptr<Song> song, const std::string& format, const std::string& title) {
    if (song->patterns.empty() ||
        std::none_of(song->order.begin(), song->order.end(), [](uint8_t o) { return o < 254; }))
        throw std::runtime_error("The module has no song in it");
    compact(*song);
    auto m = std::make_shared<Module>();
    m->format = format;
    m->title = title;
    while (!m->title.empty() && m->title.back() == ' ') m->title.pop_back();
    const double seconds = ImpulseTune(song, 8000).measure();
    m->seconds = [seconds](int) { return seconds; };
    m->open = [song](int rate, int) { return std::make_unique<ImpulseTune>(song, rate); };
    return m;
}

Loop loopOf(uint32_t start, uint32_t end, size_t size, bool pingPong) {
    end = uint32_t(std::min<size_t>(end, size));
    return end > 1 && start < end - 1 ? Loop{int(start), int(end), pingPong} : Loop{};
}

// IT's packed samples: differences stored in a varying number of bits.
std::vector<int> unpack(const Bytes& b, size_t& at, size_t length, bool wide, bool twice) {
    std::vector<int> out;
    const size_t block = wide ? 0x4000 : 0x8000;
    const int full = wide ? 17 : 9;
    while (out.size() < length && at + 2 <= b.d.size()) {
        const size_t end = at + 2 + size_t(b.le16(at));
        size_t bit = (at + 2) * 8;
        at = end;
        auto read = [&](int bits) {
            uint32_t v = 0;
            for (int i = 0; i < bits; ++i, ++bit)
                if (bit / 8 < end) v |= uint32_t(b.u8(bit / 8) >> (bit & 7) & 1) << i;
            return int(v);
        };
        int width = full, first = 0, second = 0;
        const size_t want = std::min(length - out.size(), block);
        for (size_t n = 0; n < want && bit / 8 < end;) {
            int v = read(width), change = 0;
            if (width < 7) {
                if (v == 1 << (width - 1)) change = read(wide ? 4 : 3) + 1;
            } else if (width < full) {
                const int half = wide ? 8 : 4, border = ((wide ? 0xFFFF : 0xFF) >> (full - width)) - half;
                if (v > border && v <= border + 2 * half) change = v - border;
            } else if (v & 1 << (full - 1)) {
                width = (v + 1) & 0xFF;
                if (width < 1 || width > full) return out;
                continue;
            }
            if (change) {
                width = change < width ? change : change + 1;
                if (width > full) return out;
                continue;
            }
            if (width < full && v & 1 << (width - 1)) v -= 1 << width;
            first = int16_t(first + v);
            second = int16_t(second + first);
            const int sum = twice ? second : first;
            out.push_back(wide ? int16_t(sum) : int8_t(sum));
            ++n;
        }
    }
    return out;
}

}  // namespace

std::shared_ptr<const Module> parseS3m(const std::vector<uint8_t>& data) {
    const Bytes b{data};
    if (data.size() < 0x60 || !b.tag(0x2C, "SCRM")) return nullptr;
    auto song = std::make_shared<Song>();
    const int orders = b.le16(0x20), instruments = b.le16(0x22), patterns = b.le16(0x24);
    song->channels = 32;
    song->fastSlides = b.le16(0x28) == 0x1300 || (b.le16(0x26) & 64);
    song->global = std::min<int>(b.u8(0x30), 64) * 2;
    if (b.u8(0x31)) song->speed = b.u8(0x31);
    if (b.u8(0x32) >= 32) song->bpm = b.u8(0x32);
    song->mix = std::max(b.u8(0x33) & 127, 16) / 128.0 * 0.6;
    const size_t lists = 0x60 + size_t(orders), pans = lists + size_t(instruments + patterns) * 2;
    const bool stereo = b.u8(0x33) & 128;
    for (int c = 0; c < 32; ++c) {
        const int own = b.u8(0x35) == 252 ? b.u8(pans + c) : 0;
        const int pan = own & 32 ? own & 15 : !stereo ? 7 : b.u8(0x40 + c) & 8 ? 12 : 3;
        song->pans.push_back(pan * 64 / 15);
        song->levels.push_back(64);
    }
    for (int i = 0; i < std::min(orders, 256); ++i) song->order.push_back(b.u8(0x60 + i));

    bool adlib = false;
    const int flip = b.le16(0x2A) == 1 ? 0 : 1;  // unsigned samples, the usual kind
    for (int i = 0; i < std::min(instruments, 255); ++i) {
        Sample s;
        const size_t at = size_t(b.le16(lists + i * 2)) * 16;
        if (at && b.u8(at) > 1) adlib = true;
        if (at && b.u8(at) == 1) {
            const size_t from = (size_t(b.u8(at + 13)) << 16 | size_t(b.le16(at + 14))) * 16;
            const int flags = b.u8(at + 31), width = flags & 4 ? 2 : 1;
            const size_t have = from < data.size() ? std::min<size_t>(b.le32(at + 16), (data.size() - from) / width) : 0;
            s.data.resize(have);
            for (size_t n = 0; n < have; ++n)
                s.data[n] = width == 2 ? float(int16_t(b.le16(from + n * 2) ^ flip * 0x8000)) / 32768
                                       : float(int8_t(b.u8(from + n) ^ flip * 0x80)) / 128;
            if (flags & 1) s.loop = loopOf(b.le32(at + 20), b.le32(at + 24), have, false);
            s.volume = std::min<int>(b.u8(at + 28), 64);
            if (b.le32(at + 32)) s.rate = std::min<uint32_t>(b.le32(at + 32), 200000);
        }
        song->samples.push_back(std::move(s));
    }
    for (int i = 0; i < std::min(patterns, 254); ++i) {
        Pattern p;
        p.cells.resize(64 * 32);
        size_t at = size_t(b.le16(lists + size_t(instruments) * 2 + i * 2)) * 16;
        if (at) {
            at += 2;
            for (int row = 0; row < 64 && at < data.size();) {
                const int what = b.u8(at++);
                if (!what) { ++row; continue; }
                Cell& c = p.cells[size_t(row) * 32 + (what & 31)];
                if (what & 32) {
                    const int note = b.u8(at++);
                    if (note == 254) c.note = kCut;
                    else if (note != 255) c.note = uint8_t(std::min((note >> 4) * 12 + (note & 15) + 12, 119));
                    c.instrument = b.u8(at++);
                }
                if (what & 64) c.volume = b.u8(at++);
                if (what & 128) {
                    const int effect = b.u8(at++);
                    c.param = b.u8(at++);
                    if (effect >= 1 && effect <= 26) c.effect = uint8_t('A' + effect - 1);
                }
                if (b.u8(0x40 + (what & 31)) >= 16) c.note = kNone, c.instrument = 0;  // switched off, or AdLib
            }
        }
        song->patterns.push_back(std::move(p));
    }
    return finish(std::move(song), adlib ? "S3M (AdLib instruments not played)" : "S3M", headerText(data, 0, 28));
}

std::shared_ptr<const Module> parseIt(const std::vector<uint8_t>& data) {
    const Bytes b{data};
    if (data.size() < 0xC0 || !b.tag(0, "IMPM")) return nullptr;
    auto song = std::make_shared<Song>();
    const int orders = b.le16(0x20), instruments = b.le16(0x22), samples = b.le16(0x24), patterns = b.le16(0x26);
    const int made = b.le16(0x2A), flags = b.le16(0x2C);
    song->it = true;
    song->channels = 64;
    song->useInstruments = flags & 4;
    song->linear = flags & 8;
    song->oldEffects = flags & 16;
    song->linkGlide = flags & 32;
    song->global = std::min<int>(b.u8(0x30), 128);
    song->mix = std::clamp<int>(b.u8(0x31), 16, 128) / 128.0 * 0.8;
    if (b.u8(0x32)) song->speed = b.u8(0x32);
    if (b.u8(0x33) >= 32) song->bpm = b.u8(0x33);
    for (int c = 0; c < 64; ++c) {
        const int pan = b.u8(0x40 + c) & 127;
        song->pans.push_back(pan <= 64 && (flags & 1) ? pan : 32);
        song->levels.push_back(b.u8(0x40 + c) & 128 ? 0 : std::min<int>(b.u8(0x80 + c), 64));
    }
    for (int i = 0; i < std::min(orders, 256); ++i) song->order.push_back(b.u8(0xC0 + i));
    const size_t lists = 0xC0 + size_t(orders);

    for (int i = 0; i < std::min(instruments, 255); ++i) {
        Instrument in;
        const size_t at = b.le32(lists + i * 4);
        for (int n = 0; n < 120; ++n) {
            in.note[n] = std::min<uint8_t>(b.u8(at + 0x40 + n * 2), 119);
            in.sample[n] = b.u8(at + 0x41 + n * 2);
        }
        if (made >= 0x200) {
            in.newNote = b.u8(at + 0x11) & 3;
            in.check = b.u8(at + 0x12) & 3;
            in.checkAction = b.u8(at + 0x13) & 3;
            in.fadeout = b.le16(at + 0x14);
            in.spread = int8_t(b.u8(at + 0x16));
            in.centre = b.u8(at + 0x17);
            in.level = std::min<int>(b.u8(at + 0x18), 128);
            if (!(b.u8(at + 0x19) & 128)) in.pan = std::min<int>(b.u8(at + 0x19), 64);
            if (b.u8(at + 0x3A) & 128) in.cutoff = b.u8(at + 0x3A) & 127;
            if (b.u8(at + 0x3B) & 128) in.resonance = b.u8(at + 0x3B) & 127;
            Envelope* const envelopes[3] = {&in.volume, &in.panning, &in.pitch};
            for (int k = 0; k < 3; ++k) {
                Envelope& e = *envelopes[k];
                const size_t from = at + 0x130 + size_t(k) * 82;
                e.count = std::min<int>(b.u8(from + 1), 25);
                const int last = std::max(e.count - 1, 0), f = b.u8(from);
                e.on = (f & 1) && e.count;
                e.loop = f & 2;
                e.sustain = f & 4;
                e.filter = f & 128;
                e.loopFrom = std::min<int>(b.u8(from + 2), last);
                e.loopTo = std::min<int>(b.u8(from + 3), last);
                e.holdFrom = std::min<int>(b.u8(from + 4), last);
                e.holdTo = std::min<int>(b.u8(from + 5), last);
                for (int n = 0; n < e.count; ++n) {
                    e.y[n] = std::clamp<int>(int8_t(b.u8(from + 6 + n * 3)), k ? -32 : 0, k ? 32 : 64);
                    e.x[n] = b.le16(from + 7 + n * 3);
                }
            }
        } else {  // the older layout has a volume envelope only
            Envelope& e = in.volume;
            const int f = b.u8(at + 0x11);
            in.fadeout = b.le16(at + 0x18) * 2;
            in.newNote = b.u8(at + 0x1A) & 3;
            in.check = b.u8(at + 0x1B) & 1;
            for (; e.count < 25 && b.u8(at + 0x1F8 + e.count * 2) != 255; ++e.count) {
                e.x[e.count] = b.u8(at + 0x1F8 + e.count * 2);
                e.y[e.count] = std::min<int>(b.u8(at + 0x1F9 + e.count * 2), 64);
            }
            const int last = std::max(e.count - 1, 0);
            e.on = (f & 1) && e.count;
            e.loop = f & 2;
            e.sustain = f & 4;
            e.loopFrom = std::min<int>(b.u8(at + 0x12), last);
            e.loopTo = std::min<int>(b.u8(at + 0x13), last);
            e.holdFrom = std::min<int>(b.u8(at + 0x14), last);
            e.holdTo = std::min<int>(b.u8(at + 0x15), last);
        }
        song->instruments.push_back(in);
    }
    for (int i = 0; i < std::min(samples, 255); ++i) {
        Sample s;
        const size_t at = b.le32(lists + size_t(instruments) * 4 + i * 4);
        const int f = b.u8(at + 0x12), convert = b.u8(at + 0x2E);
        if (at && b.tag(at, "IMPS") && (f & 1)) {
            size_t from = b.le32(at + 0x48);
            const bool wide = f & 2, packed = f & 8;
            const size_t width = wide ? 2 : 1, sides = f & 4 ? 2 : 1, left = from < data.size() ? data.size() - from : 0;
            // Packed data is smaller than the sound, but never by more than this.
            const size_t length = std::min<size_t>(b.le32(at + 0x30), packed ? left * 8 : left / width / sides);
            s.data.assign(length, 0.0f);
            for (size_t side = 0; side < sides; ++side) {  // a stereo sample is mixed down
                std::vector<int> v;
                if (packed) {
                    v = unpack(b, from, length, wide, convert & 4);
                } else {
                    v.resize(length);
                    int sum = 0;
                    for (size_t n = 0; n < length; ++n, from += width) {
                        int x = wide ? b.le16(from) : b.u8(from);
                        if (!(convert & 1)) x ^= wide ? 0x8000 : 0x80;
                        if (convert & 4) x = sum = (sum + x) & 0xFFFF;
                        v[n] = wide ? int16_t(x) : int8_t(x);
                    }
                }
                for (size_t n = 0; n < v.size() && n < length; ++n)
                    s.data[n] += float(v[n]) / (wide ? 32768.0f : 128.0f) / float(sides);
            }
            if (f & 16) s.loop = loopOf(b.le32(at + 0x34), b.le32(at + 0x38), length, f & 64);
            if (f & 32) s.sustain = loopOf(b.le32(at + 0x40), b.le32(at + 0x44), length, f & 128);
        }
        s.level = std::min<int>(b.u8(at + 0x11), 64);
        s.volume = std::min<int>(b.u8(at + 0x13), 64);
        if (b.u8(at + 0x2F) & 128) s.pan = std::min(b.u8(at + 0x2F) & 127, 64);
        if (b.le32(at + 0x3C)) s.rate = std::min<uint32_t>(b.le32(at + 0x3C), 400000);
        s.vibSpeed = b.u8(at + 0x4C);
        s.vibDepth = b.u8(at + 0x4D);
        s.vibRate = b.u8(at + 0x4E);
        s.vibType = b.u8(at + 0x4F);
        song->samples.push_back(std::move(s));
    }
    for (int i = 0; i < std::min(patterns, 254); ++i) {
        Pattern p;
        size_t at = b.le32(lists + size_t(instruments + samples) * 4 + i * 4);
        if (at) p.rows = std::clamp(b.le16(at + 2), 1, 200);
        p.cells.resize(size_t(p.rows) * 64);
        if (at) {
            const size_t end = std::min(data.size(), at + 8 + size_t(b.le16(at)));
            at += 8;
            std::array<uint8_t, 64> masks{};
            std::array<Cell, 64> before{};
            for (int row = 0; row < p.rows && at < end;) {
                const int what = b.u8(at++);
                if (!what) { ++row; continue; }
                const int channel = (what - 1) & 63;
                if (what & 128) masks[channel] = b.u8(at++);
                const int mask = masks[channel];
                Cell& old = before[channel];
                Cell& c = p.cells[size_t(row) * 64 + channel];
                if (mask & 1) {
                    const int note = b.u8(at++);
                    old.note = uint8_t(note < 120 ? note : note == 255 ? kOff : note == 254 ? kCut : kFade);
                }
                if (mask & 2) old.instrument = b.u8(at++);
                if (mask & 4) old.volume = b.u8(at++);
                if (mask & 8) {
                    const int effect = b.u8(at++);
                    old.effect = effect >= 1 && effect <= 26 ? uint8_t('A' + effect - 1) : uint8_t(0);
                    old.param = b.u8(at++);
                }
                // The high half of the mask repeats what the channel had last.
                if (mask & 0x11) c.note = old.note;
                if (mask & 0x22) c.instrument = old.instrument;
                if (mask & 0x44) c.volume = old.volume;
                if (mask & 0x88) c.effect = old.effect, c.param = old.param;
            }
        }
        song->patterns.push_back(std::move(p));
    }
    return finish(std::move(song), "IT", headerText(data, 4, 26));
}

}  // namespace cw
