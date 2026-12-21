#include "synth.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "smooth.hpp"

namespace cw {
namespace {
constexpr double kTau = 6.283185307179586;
constexpr int kBlock = 128;  // pitch, tone and filters move this often, in samples
constexpr int kArpRate = 30;  // notes a second when they take turns on one channel
constexpr float kEchoApart[] = {0.12f, 0.25f, 0.375f};  // seconds
constexpr double kSlideTime = 0.15;                     // seconds to arrive at the note

// Semitones a note's own effects put it away from its key just now.
double fxPitch(const NoteFx& fx, double age) {
    double away = fx.slide * std::max(0.0, 1 - age / kSlideTime);
    if (fx.arp) {
        const int x = fx.arp >> 4, y = fx.arp & 15, turn = int(age * kArpRate) % (y ? 3 : 2);
        away += turn == 0 ? 0 : turn == 1 ? x : y;
    }
    return away;
}

// Gives a pulse sound another width; anything else is left as it is.
void applyDuty(Instrument& in, int duty) {
    if (!duty) return;
    if (in.osc == Osc::PsgPulse) {
        in.duty = duty == 1 ? 0.125f : duty == 2 ? 0.25f : 0.5f;
        in.pwm = 0;
    } else if (in.osc == Osc::Table && (in.wave == kSquare || in.wave == kPulse25 || in.wave == kPulse12)) {
        in.wave = duty == 1 ? kPulse12 : duty == 2 ? kPulse25 : kSquare;
        in.strikeWave = -1;
        in.strikeTime = 0;
    }
}

const SmoothWave& smoothWave(int id) {
    static const std::vector<SmoothWave> waves = [] {
        std::vector<SmoothWave> all;
        for (int i = 0; i < kWaveCount; ++i) all.emplace_back(wave(i));
        return all;
    }();
    return waves[size_t(std::clamp(id, 0, int(kWaveCount) - 1))];
}

// Full below 0.8, then bends towards 1: loud passages press instead of crackling.
float soften(float v) {
    const float a = std::abs(v);
    return a <= 0.8f ? v : std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), v);
}
}

Synth::Synth(int sampleRate) : rate_(sampleRate), stringSize_(sampleRate / 25 + 2) {
    strings_.assign(size_t(stringSize_) * kVoices, 0.0f);
    effects_ = Effects(sampleRate);
    channelEngine_.fill(-1);
    reset();
}

void Synth::resetChannels() {
    for (int i = 0; i < kChannels; ++i) {
        channels_[i] = Channel{};
        channels_[i].drums = i % 16 == kDrumChannel;
    }
}

void Synth::setCapture(bool on) {
    if (on == capture_) return;
    capture_ = on;
    traces_.assign(on ? size_t(kChannels) * kTraceSize : 0, 0.0f);
    tracePos_ = 0;
}

bool Synth::trace(int channel, int count, std::vector<float>& out) const {
    out.clear();
    if (!capture_ || count <= 0 || count > kTraceSize / 2) return false;
    const float* ring = traces_.data() + size_t(channel) * kTraceSize;
    auto at = [&](int back) { return ring[(tracePos_ + kTraceSize - back) % kTraceSize]; };  // 1 is the newest
    int start = count;
    for (int back = count; back < count * 2; ++back)
        if (at(back + 1) <= 0 && at(back) > 0) {
            start = back;
            break;
        }
    bool heard = false;
    out.resize(count);
    for (int i = 0; i < count; ++i) {
        out[i] = at(start - i);
        heard |= std::abs(out[i]) > 1e-4f;
    }
    return heard;
}

void Synth::silence() {
    for (auto& v : voices_) v.stage = Voice::Stage::Off;
}

void Synth::reset() {
    resetChannels();
    for (auto& v : voices_) v = Voice{};
    sccMode_ = false;
    fx_ = {};
    userWaves_ = {};
    userDefined_ = {};
    system_ = System::GM;
    echo_.assign(size_t(rate_ * 0.16) * 2, 0.0f);
    echoPos_ = 0;
    echoLeft_ = echoRight_ = 0;
    tail_ = 0;
    meter_.fill(0);
    effects_.clear();
    equalizer_.clear();
    serial_ = 0;
    lpLeft_ = lpRight_ = 0;
    lfo_ = 0;
}

Engine Synth::engineFor(int ch) const {
    return channelEngine_[ch] < 0 ? settings_.engine : Engine(channelEngine_[ch]);
}

void Synth::setChannelEngine(int ch, int engine) {
    if (channelEngine_[ch] == engine) return;
    channelEngine_[ch] = engine;
    for (auto& v : voices_)
        if (v.channel == ch) v.stage = Voice::Stage::Off;
}

void Synth::copySetup(const Synth& other) {
    setSettings(other.settings_);
    setSoundFont(other.font_);
    mute_ = other.mute_;
    solo_ = other.solo_;
    channelEngine_ = other.channelEngine_;
}

Instrument Synth::instrumentFor(int ch, int key, bool drum) const {
    if (drum) return percussion(settings_.drums, key);
    const int program = channels_[ch].program;
    if (sccMode_) {  // the bare waveform, gated by the key
        Instrument i;
        i.attack = 0.001f;
        i.decay = 0.01f;
        i.sustain = 1;
        i.release = 0.005f;
        return i;
    }
    if (settings_.pack)
        if (const UserInstrument* u = settings_.pack->find(program)) {
            Instrument i;
            i.attack = u->attack;
            i.decay = u->decay;
            i.sustain = u->sustain;
            i.release = u->release;
            i.transpose = u->octave * 12;
            i.user = program;
            return i;
        }
    const Engine engine = engineFor(ch);
    if (engine == Engine::Fm) return fmMelodic(program);
    if (engine != Engine::Wavetable) return engineInstrument(engine, program);
    if (settings_.instruments == InstrumentSet::Custom) {  // full-set envelopes, the user's wave
        Instrument i = melodic(InstrumentSet::Full, program);
        i.wave = kCustomWave;
        return i;
    }
    return melodic(settings_.instruments, program);
}

void Synth::setSettings(const Settings& s) {
    const bool engineChanged = s.engine != settings_.engine;
    if (s.instruments != settings_.instruments)
        for (auto& v : voices_)
            if (v.region) v.stage = Voice::Stage::Off;
    settings_ = s;
    if (s.instruments == InstrumentSet::Snes || s.instruments == InstrumentSet::Gba || s.instruments == InstrumentSet::Amiga)
        sample(0, 440);  // made now, not while a note is waiting
    if (engineChanged) silence();
    for (auto& v : voices_)
        if (v.stage != Voice::Stage::Off && v.userWave < 0 && !v.region) {
            v.inst = instrumentFor(v.channel, v.key, v.drum);
            applyDuty(v.inst, v.fx.duty);
        }
}

void Synth::message(uint8_t port, uint8_t status, uint8_t d1, uint8_t d2) {
    // FM mode has one set of 16 parts.
    if (settings_.engine == Engine::Fm && !sccMode_ && (port & 1)) return;
    const int ch = (port & 1) * 16 + (status & 0x0F);
    d1 &= 127;
    d2 &= 127;
    switch (status & 0xF0) {
        case 0x80: noteOff(ch, d1); break;
        case 0x90: d2 ? noteOn(ch, d1, d2) : noteOff(ch, d1); break;
        case 0xB0: control(ch, d1, d2); break;
        case 0xC0: channels_[ch].program = d1; break;
        case 0xD0: channels_[ch].pressure = d1; break;
        case 0xE0: channels_[ch].bend = (d2 << 7 | d1) - 8192; break;
        default: break;
    }
}

// F0 7D 77 57 33 function data... checksum F7, without the leading F0 here.
void Synth::sccMessage(const std::vector<uint8_t>& data) {
    size_t size = data.size();
    if (size && data[size - 1] == 0xF7) --size;
    if (size < 7) return;
    const int function = data[4];
    const size_t count = size - 6;  // header 4, function, checksum
    unsigned sum = 0;
    for (size_t i = 4; i < size; ++i) sum += data[i];
    if (sum & 0x7F) return;
    const uint8_t* d = data.data() + 5;

    if (function == 0x00 && count == 1 && d[0] <= 1) {
        silence();
        resetChannels();
        sccMode_ = d[0] == 1;
        userWaves_ = {};
        userDefined_ = {};
        if (sccMode_)
            for (auto& c : channels_) c.drums = false;  // no noise generator yet
    } else if (sccMode_ && ((function == 0x01 && count == 65) || (function == 0x11 && count == 33))) {
        const int number = d[0] & 127;
        for (int i = 0; i < 32; ++i) {
            const int high = d[1 + (function == 0x01 ? 2 * i : i)] & 15;
            const int low = function == 0x01 ? d[2 + 2 * i] & 15 : 0;
            userWaves_[number][i] = int8_t(uint8_t(high << 4 | low));
        }
        userDefined_[number] = true;
    }
}

void Synth::sysex(const std::vector<uint8_t>& data) {
    {
        int channel = 0, key = 0;
        NoteFx fx;
        if (readFx(data, channel, key, fx)) {
            fx_[size_t(channel) * 128 + size_t(key)] = fx;
            return;
        }
    }
    if (data.size() >= 4 && data[0] == 0x7D && data[1] == 0x77 && data[2] == 0x57 && data[3] == 0x33) {
        sccMessage(data);
        return;
    }
    // GM, GS and XG reset messages (without the leading F0).
    const bool gm = data.size() >= 4 && data[0] == 0x7E && data[2] == 0x09;
    const bool gs = data.size() >= 7 && data[0] == 0x41 && data[2] == 0x42 && data[4] == 0x40 && data[5] == 0x00 && data[6] == 0x7F;
    const bool xg = data.size() >= 6 && data[0] == 0x43 && data[2] == 0x4C && data[3] == 0x00 && data[4] == 0x00 && data[5] == 0x7E;
    const bool sc88 = data.size() >= 7 && data[0] == 0x41 && data[2] == 0x42 && data[4] == 0x00 &&
                      data[5] == 0x00 && data[6] == 0x7F;
    if (gm || gs || xg || sc88) {
        system_ = xg ? System::XG : sc88 ? System::GS88 : gs ? System::GS
                  : data[3] == 0x03 ? System::GM2 : System::GM;
        resetChannels();
        if (sccMode_)
            for (auto& c : channels_) c.drums = false;
        silence();
        return;
    }
    // GS "use for rhythm part".
    if (data.size() >= 8 && data[0] == 0x41 && data[2] == 0x42 && data[3] == 0x12 && data[4] == 0x40 &&
        (data[5] & 0xF0) == 0x10 && data[6] == 0x15) {
        const int block = data[5] & 0x0F;
        const int part = block == 0 ? 9 : block <= 9 ? block - 1 : block;
        channels_[part].drums = data[7] != 0;
    }
}

// Free voice, else the oldest released one, else the oldest of all.
Voice* Synth::allocate(bool full) {
    Voice* best = nullptr;
    for (auto& v : voices_)
        if (!full && v.stage == Voice::Stage::Off) { best = &v; break; }
    if (!best) {
        for (auto& v : voices_)
            if (v.stage == Voice::Stage::Release && !(full && v.drum) && (!best || v.serial < best->serial))
                best = &v;
    }
    if (!best) {
        for (auto& v : voices_)
            if (!(full && (v.drum || v.stage == Voice::Stage::Off)) && (!best || v.serial < best->serial))
                best = &v;
    }
    return best;
}

bool Synth::fontActive(int ch) const {
    return font_ && !sccMode_ && engineFor(ch) == Engine::Wavetable &&
           settings_.instruments == InstrumentSet::SoundFont;
}

void Synth::setSoundFont(std::shared_ptr<const SoundFont> font) {
    silence();
    for (auto& v : voices_) v.region = nullptr;  // they pointed into the old one
    font_ = std::move(font);
}

const Preset* Synth::preset(int ch) const {
    if (!fontActive(ch)) return nullptr;
    const Channel& c = channels_[ch];
    return font_->find(system_ == System::XG && c.drums ? 0 : c.bankMsb, c.program, c.drums);
}

// A note may start several layers. False if the font has nothing for it.
bool Synth::startFontVoices(int ch, int key, int velocity) {
    const Preset* p = preset(ch);
    if (!p) return false;
    const uint64_t first = serial_ + 1;
    int layers = 0;
    for (const Region& r : p->regions) {
        if (key < r.keyLow || key > r.keyHigh || velocity < r.velLow || velocity > r.velHigh) continue;
        if (r.exclusive)
            for (auto& v : voices_)
                if (v.stage != Voice::Stage::Off && v.region && v.channel == ch && v.region->exclusive == r.exclusive && v.serial < first)
                    cut(v);
        Voice v;
        v.stage = Voice::Stage::Attack;
        v.channel = ch;
        v.key = key;
        v.velocity = velocity / 127.0f;
        v.held = true;
        v.drum = channels_[ch].drums;
        v.region = &r;
        v.samplePos = r.start;
        v.serial = ++serial_;
        Voice* slot = allocate(false);
        *slot = v;
        if (chasing_) chaseStart_[slot - voices_.data()] = chaseEvent_;
        if (++layers == 16) break;
    }
    return layers > 0;
}

void Synth::renderFontVoice(Voice& v, float* stereo, int frames, float& peak) {
    const Region& r = *v.region;
    const Channel& c = channels_[v.channel];
    const double dt = 1.0 / rate_;
    const float smooth = float(1 - std::exp(-dt / 0.004));
    const float target = audible(v.channel) ? channelGain(v.channel) : 0.0f;
    if (v.gain < 0) v.gain = target;

    // The settings as the modulators have them now.
    std::array<float, kGenerators> g;
    for (size_t i = 0; i < g.size(); ++i) g[i] = r.gen[i];
    const int key = r.fixedKey >= 0 ? r.fixedKey : v.key;
    const float velocity = r.fixedVelocity >= 0 ? r.fixedVelocity / 127.0f : v.velocity;
    auto source = [&](uint16_t kind) {
        const int number = kind & 127;
        if (kind & 128) return modulatorCurve(kind, c.cc[size_t(number)] / 127.0f);
        switch (number) {
            case 2: return modulatorCurve(kind, velocity);
            case 3: return modulatorCurve(kind, key / 127.0f);
            case 13: return modulatorCurve(kind, c.pressure / 127.0f);
            case 14: return modulatorCurve(kind, (c.bend + 8192) / 16384.0f);
            case 16: return modulatorCurve(kind, c.bendRange / 127.0f);
            case 0: return 1.0f;
            default: return 0.0f;
        }
    };
    for (const Modulator& m : r.modulators) {
        const float value = source(m.source) * source(m.amountSource) * m.amount;
        g[m.target] += m.transform == 2 ? std::abs(value) : value;
    }
    auto seconds = [](float timecents) { return std::exp2(std::clamp(timecents, -12000.0f, 8000.0f) / 1200); };
    const float byKey = float(60 - key);
    const float delay = seconds(g[33]), attack = seconds(g[34]), hold = seconds(g[35] + byKey * g[39]);

    // The modulation envelope goes by the age of the note until it is let go.
    if (v.stage == Voice::Stage::Release) {
        v.modLevel = std::max(0.0f, v.modLevel - float(frames * dt) / seconds(g[30]));
    } else {
        double t = v.age - seconds(g[25]);
        const float modAttack = seconds(g[26]), modHold = seconds(g[27] + byKey * g[31]);
        const float floor = 1 - std::clamp(g[29], 0.0f, 1000.0f) / 1000;
        if (t <= 0) v.modLevel = 0;
        else if (t < modAttack) v.modLevel = modulatorCurve(2 << 10, float(t / modAttack));  // convex
        else if ((t -= modAttack + modHold) <= 0) v.modLevel = 1;
        else v.modLevel = std::max(floor, 1 - float(t / seconds(g[28] + byKey * g[32])));
    }
    auto swing = [&](float from, float cents) {  // a triangle, from the middle upwards
        const double t = v.age - seconds(from);
        if (t <= 0) return 0.0;
        const double phase = t * 8.176 * std::exp2(std::clamp(cents, -16000.0f, 4500.0f) / 1200) + 0.25;
        return 1 - 4 * std::abs(phase - std::floor(phase) - 0.5);
    };
    const double modLfo = swing(g[21], g[22]), vibLfo = swing(g[23], g[24]);

    const double pan = std::clamp((std::clamp(c.pan, 1, 127) - 1) / 126.0 + g[17] / 1000.0, 0.0, 1.0);
    const float left = settings_.mono ? 0.7071f : float(std::cos(pan * kTau / 4));
    const float right = settings_.mono ? 0.7071f : float(std::sin(pan * kTau / 4));
    const double bend = v.drum ? 0 : settings_.transpose + c.bend / 8192.0 * c.bendRange + c.coarseTune - 64 +
                                     (c.fineTune - 8192) / 8192.0;
    const double cents = g[7] * v.modLevel + g[5] * modLfo +
                         (g[6] + 50 * (r.byWheel * c.mod + r.byPressure * c.pressure) / 127) * vibLfo;
    const double semitones = (key - r.rootKey) * r.keyScale + g[51] + g[52] / 100 + bend + cents / 100 + (v.drum ? 0 : fxPitch(v.fx, v.age));
    const double step = r.sampleRate * std::pow(2.0, std::min(semitones, 96.0) / 12) * dt;

    // Envelope times are for a 100 dB fall.
    const float sustain = std::pow(10.0f, -std::clamp(g[37], 0.0f, 1000.0f) / 200);
    const float decayFactor = float(std::pow(1e-5, dt / std::max(seconds(g[36] + byKey * g[40]), 0.001f)));
    const float releaseFactor = float(std::pow(1e-5, dt / (v.fading ? 0.01f : std::max(seconds(g[38]), 0.008f))));
    // Hardware SoundFont players apply 40% of the attenuation a sound has written in it.
    const float quieter = 0.4f * std::clamp(float(r.gen[48]), 0.0f, 1440.0f) + std::max(g[48] - r.gen[48], -200.0f);
    const float loud = std::pow(velocity, 2 * r.byVelocity) * std::pow(10.0f, -quieter / 200);
    const float tremolo = float(std::pow(10.0, g[13] * modLfo / 200));
    if (v.age <= 0) v.tremolo = tremolo;
    const float tremoloStep = (tremolo - v.tremolo) / float(frames);

    // A resonant low-pass filter, out of the way while it is fully open.
    const float opening = g[8] + g[11] * v.modLevel + g[10] * float(modLfo);
    const bool filtered = v.filter > 0 || opening < 13500 || g[9] > 0;
    const double hz = 8.176 * std::exp2(std::clamp(opening, 1500.0f, 13500.0f) / 1200);
    const float wanted = filtered ? float(std::tan(kTau / 2 * std::min(hz, rate_ * 0.45) / rate_)) : 0;
    const float peakDb = std::clamp(g[9], 0.0f, 960.0f) / 10;
    const float damping = std::pow(10.0f, -(peakDb - 3.01f) / 20), level = std::pow(10.0f, -peakDb / 40);
    if (v.filter <= 0) v.filter = wanted;
    const float filterStep = (wanted - v.filter) / float(frames);
    const float* data = font_->samples.data();
    const float toReverb = std::clamp(c.reverb / 127.0f * r.toReverb + g[16] / 1000, 0.0f, 1.0f) * settings_.reverb;
    const float toChorus = std::clamp(c.chorus / 127.0f * r.toChorus + g[15] / 1000, 0.0f, 1.0f) * settings_.chorus;

    for (int n = 0; n < frames; ++n) {
        switch (v.stage) {
            case Voice::Stage::Attack:
                if (v.age >= delay) v.level += float(dt / std::max(attack, 0.001f));
                if (v.level >= 1) { v.level = 1; v.stage = Voice::Stage::Decay; }
                break;
            case Voice::Stage::Decay:
                if (v.age >= delay + attack + hold) v.level *= decayFactor;
                if (v.level <= sustain) {
                    v.level = sustain;
                    v.stage = sustain > 1e-4f ? Voice::Stage::Sustain : Voice::Stage::Off;
                }
                break;
            case Voice::Stage::Release:
                v.level *= releaseFactor;
                if (v.level < 1e-4f) v.stage = Voice::Stage::Off;
                break;
            default: break;
        }
        const bool loops = r.loopMode == 1 || (r.loopMode == 3 && v.stage != Voice::Stage::Release);
        if (loops && v.samplePos >= r.loopEnd)
            v.samplePos = r.loopStart + std::fmod(v.samplePos - r.loopStart, double(r.loopEnd - r.loopStart));
        if (v.stage == Voice::Stage::Off) break;
        const size_t i = size_t(v.samplePos);
        if (i + 1 >= r.end) { v.stage = Voice::Stage::Off; break; }
        const float t = float(v.samplePos - double(i));
        auto at = [&](size_t k) {
            return loops && k >= r.loopEnd ? data[k - (r.loopEnd - r.loopStart)] : k < r.end ? data[k] : 0.0f;
        };
        const float before = i > r.start ? data[i - 1] : data[i], here = data[i], next = at(i + 1), after = at(i + 2);
        float raw = here + 0.5f * t * (next - before + t * (2 * before - 5 * here + 4 * next - after +
                                                             t * (3 * (here - next) + after - before)));
        if (filtered) {
            const float f = v.filter;
            const float high = (raw - (damping + f) * v.band - v.low) / (1 + damping * f + f * f);
            const float bandOut = f * high + v.band, lowOut = f * bandOut + v.low;
            v.band = f * high + bandOut;
            v.low = f * bandOut + lowOut;
            v.filter += filterStep;
            raw = lowOut * level;
        }
        v.tremolo += tremoloStep;
        v.samplePos += step;
        v.age += dt;
        v.gain += (target - v.gain) * smooth;
        const float amp = v.level * loud * v.tremolo * v.gain;
        const float out = raw * amp * settings_.masterGain * 2.0f;
        stereo[2 * n] += out * left;
        stereo[2 * n + 1] += out * right;
        reverbSend_[2 * n] += out * left * toReverb;
        reverbSend_[2 * n + 1] += out * right * toReverb;
        chorusSend_[2 * n] += out * left * toChorus;
        chorusSend_[2 * n + 1] += out * right * toChorus;
        if (capture_) block_[size_t(v.channel) * frames + n] += raw * amp * 2.0f;
        peak = std::max(peak, std::abs(raw * amp * 2.0f));
    }
}

void Synth::noteOn(int ch, int key, int velocity) {
    const Channel& c = channels_[ch];
    if (chasing_ && c.drums) return;  // a drum hit in the past is not replayed

    // Retriggering a key releases the old voice; drums replace it outright.
    for (auto& v : voices_) {
        if (v.stage == Voice::Stage::Off || v.channel != ch || v.key != key) continue;
        if (v.echo) {
            if (v.held && v.offIn < 0) v.offIn = v.late;
            continue;
        }
        if (c.drums) cut(v);
        else if (v.held) release(v);
    }
    if (c.drums && (key == 42 || key == 44))  // closing the hi-hat ends the open one
        for (auto& v : voices_)
            if (v.stage != Voice::Stage::Off && v.channel == ch && v.drum && v.key == 46 && !v.region) cut(v);
    const NoteFx fx = std::exchange(fx_[size_t(ch) * 128 + size_t(key & 127)], NoteFx{});
    const uint64_t before = serial_;
    if (fontActive(ch) && startFontVoices(ch, key, velocity)) {
        addEffects(before, fx);
        return;
    }

    // Free voice, else the oldest released one, else the oldest of all.
    const bool fm = engineFor(ch) == Engine::Fm && !sccMode_;
    if (fm && c.drums)
        for (auto& v : voices_)
            if (v.drum && rhythmGroup(v.key) == rhythmGroup(key)) v.stage = Voice::Stage::Off;
    const bool full = fm && !c.drums &&
                      std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) {
                          return v.stage != Voice::Stage::Off && !v.drum;
                      }) >= kFmVoices;

    Voice* best = allocate(full);

    Voice v;
    v.stage = Voice::Stage::Attack;
    v.channel = ch;
    v.key = key;
    v.velocity = velocity / 127.0f;
    v.held = true;
    v.drum = c.drums;
    v.kind = engineFor(ch);
    v.inst = instrumentFor(ch, key, c.drums);
    if (sccMode_) v.userWave = c.program;
    v.serial = ++serial_;
    v.noise = 0x2545F491u + uint32_t(key) * 977u;
    v.engine.noise = v.noise;
    *best = v;
    if (chasing_) chaseStart_[best - voices_.data()] = chaseEvent_;
    addEffects(before, fx);
}

// Puts a note's effects on the voices it has just started.
void Synth::addEffects(uint64_t after, const NoteFx& fx) {
    if (!fx.any()) return;
    std::array<Voice*, 16> started{};
    int count = 0;
    for (auto& v : voices_)
        if (v.stage != Voice::Stage::Off && v.serial > after && !v.echo && count < 16) started[size_t(count++)] = &v;
    for (int i = 0; i < count; ++i) {
        Voice& v = *started[size_t(i)];
        v.fx = fx;
        if (!v.region && v.userWave < 0) applyDuty(v.inst, fx.duty);
    }
    if (!fx.echo || chasing_) return;
    for (int i = 0; i < count; ++i)
        for (int n = 1; n <= 2; ++n) {
            Voice again = *started[size_t(i)];
            again.echo = true;
            again.wait = again.late = kEchoApart[fx.echo - 1] * float(n);
            again.velocity *= n == 1 ? 0.5f : 0.25f;
            *allocate(false) = again;
        }
}

// Ends a drum at once, but without the click of stopping dead.
void Synth::cut(Voice& v) {
    if (v.region) {
        v.held = v.pedalled = false;
        v.fading = true;
        v.stage = Voice::Stage::Release;
        return;
    }
    v.held = v.pedalled = false;
    v.inst.release = 0.006f;
    v.stage = Voice::Stage::Release;
}

void Synth::noteOff(int ch, int key) {
    for (auto& v : voices_) {
        if (v.stage == Voice::Stage::Off || v.channel != ch || v.key != key || !v.held) continue;
        if (v.drum && !(v.region && v.region->loopMode)) { v.held = false; continue; }  // drums ring out
        if (!v.echo) release(v);
        else if (v.offIn < 0) v.offIn = v.late;  // lets go as far behind as it began
    }
}

void Synth::release(Voice& v) {
    v.held = false;
    if (channels_[v.channel].sustain) {
        v.pedalled = true;
    } else {
        v.pedalled = false;
        v.stage = chasing_ ? Voice::Stage::Off : Voice::Stage::Release;
    }
}

void Synth::releasePedalled(int ch) {
    for (auto& v : voices_)
        if (v.stage != Voice::Stage::Off && v.channel == ch && v.pedalled) {
            v.pedalled = false;
            v.stage = chasing_ ? Voice::Stage::Off : Voice::Stage::Release;
        }
}

void Synth::control(int ch, int controller, int value) {
    Channel& c = channels_[ch];
    c.cc[size_t(controller & 127)] = uint8_t(value);
    switch (controller) {
        case 0:
            c.bankMsb = value;
            if (system_ == System::XG && !sccMode_) c.drums = value == 127 || ch % 16 == kDrumChannel;
            break;
        case 1: c.mod = value; break;
        case 6:
            if (c.rpnMsb != 0) break;
            if (c.rpnLsb == 0) c.bendRange = std::min(value, 24);
            else if (c.rpnLsb == 1) c.fineTune = value << 7 | (c.fineTune & 127);
            else if (c.rpnLsb == 2) c.coarseTune = value;
            break;
        case 38:
            if (c.rpnMsb == 0 && c.rpnLsb == 1) c.fineTune = (c.fineTune & ~127) | value;
            break;
        case 7: c.volume = value; break;
        case 10: c.pan = value; break;
        case 11: c.expression = value; break;
        case 64:
            c.sustain = value >= 64;
            if (!c.sustain) releasePedalled(ch);
            break;
        case 98: case 99: c.rpnMsb = c.rpnLsb = 127; break;  // NRPN selected
        case 91: c.reverb = value; break;
        case 93: c.chorus = value; break;
        case 100: c.rpnLsb = value; break;
        case 101: c.rpnMsb = value; break;
        case 120:
            for (auto& v : voices_)
                if (v.channel == ch) v.stage = Voice::Stage::Off;
            break;
        case 121:
            c.mod = 0;
            c.pressure = 0;
            c.bend = 0;
            c.expression = 127;
            for (size_t i : {1, 2, 4, 64, 65, 66, 67}) c.cc[i] = 0;
            c.cc[11] = 127;
            c.sustain = false;
            c.rpnMsb = c.rpnLsb = 127;
            releasePedalled(ch);
            break;
        case 123: case 124: case 125: case 126: case 127:
            for (auto& v : voices_)
                if (v.stage != Voice::Stage::Off && v.channel == ch && v.held) release(v);
            break;
        default: break;
    }
}

// Read every block, so volume and expression changes reach sounding notes.
float Synth::channelGain(int ch) const {
    const Channel& c = channels_[ch];
    const float volume = c.volume / 127.0f, expression = c.expression / 127.0f;
    return volume * expression;
}

bool Synth::audible(int ch) const {
    const bool anySolo = std::find(solo_.begin(), solo_.end(), true) != solo_.end();
    return !mute_[ch] && (!anySolo || solo_[ch]);
}

bool Synth::channelWave(int ch, Wave& out) const {
    const Voice* latest = nullptr;
    for (const auto& v : voices_)
        if (v.stage != Voice::Stage::Off && v.channel == ch && (!latest || v.serial > latest->serial))
            latest = &v;
    if (!latest || latest->drum) return false;
    if (!latest->region && latest->userWave < 0 && latest->kind > Engine::Fm) {
        // One cycle of a fresh voice; a string is shown as it is now.
        const size_t slot = size_t(latest - voices_.data());
        std::vector<float> string(strings_.begin() + ptrdiff_t(slot * stringSize_),
                                  strings_.begin() + ptrdiff_t((slot + 1) * stringSize_));
        constexpr int kPoints = 256;
        EngineState state = latest->engine;
        state.phase = state.phase2 = 0;
        const double hz = 440.0 * std::pow(2.0, (latest->key - 69) / 12.0);
        EngineBlock block{latest->kind, channels_[ch].program, 1.0 / kPoints, latest->age, latest->velocity,
                          int(hz * kPoints), string.data(), stringSize_, &settings_.params};
        prepare(block, state);
        const int cycles = latest->kind == Engine::Organ ? 2 : 1;  // let a 16' bar finish
        for (int i = 0; i < kPoints * cycles; ++i) {
            const float s = engineSample(block, state);
            if (i % (8 * cycles) == 0) out[i / (8 * cycles)] = int8_t(std::lround(std::clamp(s, -1.0f, 1.0f) * 127));
        }
        return true;
    }
    if (latest->region) {  // one period of the sample around where it is playing
        const Region& r = *latest->region;
        const double period = r.sampleRate / (440.0 * std::pow(2.0, (r.rootKey - 69) / 12.0));
        for (int i = 0; i < 32; ++i) {
            const size_t at = std::min<size_t>(size_t(latest->samplePos + i * period / 32), r.end - 1);
            out[i] = int8_t(std::lround(std::clamp(font_->samples[at], -1.0f, 1.0f) * 127));
        }
    } else if (latest->userWave >= 0) {
        out = userWaves_[latest->userWave];
    } else if (latest->kind == Engine::Fm) {
        const Instrument& in = latest->inst;
        for (int i = 0; i < 32; ++i) {
            const double a = kTau * i / 32;
            double s = std::sin(a + in.index * in.indexSustain * std::sin(a * in.ratio));
            if (in.halfSine) s = std::max(0.0, s) * 2 - 0.64;
            out[i] = int8_t(std::lround(std::clamp(s, -1.0, 1.0) * 127));
        }
    } else {
        const Instrument& in = latest->inst;
        if (const UserInstrument* u = in.user >= 0 && settings_.pack ? settings_.pack->find(in.user) : nullptr) {
            out = u->wave;
            return true;
        }
        out = in.wave == kCustomWave ? settings_.custom : wave(in.wave);
        if (in.osc == Osc::Sampled) {
            const double hz = 440.0 * std::pow(2.0, (latest->key - 69) / 12.0);
            const Sample& s = latest->recording ? *latest->recording : sample(in.source, hz);
            for (int i = 0; i < 32; ++i)  // one cycle of the loop
                out[i] = int8_t(std::lround(std::clamp(readSmooth(s, kSampleLength + i * kSampleRate / s.root / 32), -1.0f, 1.0f) * 127));
            return true;
        }
        if (in.osc == Osc::Fm4) {
            const Patch& p = patch(in.source);
            FmState state;
            float levels[4];
            operatorLevels(p, latest->age, 1, levels);
            for (int i = 0; i < 32; ++i)
                out[i] = int8_t(std::lround(std::clamp(fm4(p, state, levels, 1.0 / 32), -1.0f, 1.0f) * 127));
            return true;
        }
        for (int i = 0; i < 32 && in.osc != Osc::Table; ++i) {
            const double x = i / 32.0;
            const double s = in.osc == Osc::PsgPulse ? (x < in.duty ? 0.7 : -0.7)
                           : in.osc == Osc::PsgSaw ? 1 - 2 * x
                           : x < 0.5 ? 4 * x - 1 : 3 - 4 * x;
            out[i] = int8_t(std::lround(s * 127));
        }
    }
    return true;
}

int Synth::activeVoices() const {
    return int(std::count_if(voices_.begin(), voices_.end(),
                             [](const Voice& v) { return v.stage != Voice::Stage::Off; }));
}

void Synth::beginChase(double now) {
    reset();
    chasing_ = true;
    chaseNow_ = now;
}

void Synth::endChase() {
    chasing_ = false;
    for (int i = 0; i < kVoices; ++i) {
        Voice& v = voices_[i];
        if (v.stage == Voice::Stage::Off) continue;
        const double age = std::max(0.0, chaseNow_ - chaseStart_[i]);
        v.age = age;
        if (v.region) {
            const Region& r = *v.region;
            const double semitones = (v.key - r.rootKey) * r.keyScale + r.tune;
            v.samplePos = r.start + age * r.sampleRate * std::pow(2.0, semitones / 12);
            if (r.loopMode && v.samplePos >= r.loopEnd)
                v.samplePos = r.loopStart + std::fmod(v.samplePos - r.loopStart, double(r.loopEnd - r.loopStart));
            if (age < r.delay + r.attack) {
                v.stage = Voice::Stage::Attack;
                v.level = float(std::max(0.0, age - r.delay) / std::max(r.attack, 0.001f));
            } else {
                const double fallen = std::max(0.0, age - r.delay - r.attack - r.hold) / std::max(r.decay, 0.001f);
                v.level = std::max(r.sustain, float(std::pow(1e-5, std::min(fallen, 1.0))));
                v.stage = v.level > r.sustain ? Voice::Stage::Decay : Voice::Stage::Sustain;
                if (v.level <= 1e-4f) v.stage = Voice::Stage::Off;
            }
            if (v.samplePos + 1 >= r.end) v.stage = Voice::Stage::Off;
            continue;
        }
        if (!settings_.envelopes) {
            v.stage = Voice::Stage::Sustain;
            v.level = 1;
        } else if (age < v.inst.attack) {
            v.stage = Voice::Stage::Attack;
            v.level = float(age / v.inst.attack);
        } else if (age < v.inst.attack + v.inst.decay) {
            v.stage = Voice::Stage::Decay;
            v.level = float(1 - (1 - v.inst.sustain) * (age - v.inst.attack) / v.inst.decay);
        } else if (v.inst.sustain > 0) {
            v.stage = Voice::Stage::Sustain;
            v.level = v.inst.sustain;
        } else {
            v.stage = Voice::Stage::Off;  // already died away
        }
    }
}

void Synth::render(float* stereo, int frames) {
    // Short blocks, so the sound does not depend on how much is asked for at once.
    for (; frames > 0; frames -= kBlock, stereo += kBlock * 2) renderBlock(stereo, std::min(frames, kBlock));
}

// Decides which voices have a hardware channel for this block. When a chord has
// more notes than there are channels, the top note keeps one to itself, then the
// bottom one, and the others take turns on the last: the chiptune arpeggio.
void Synth::shareChannels() {
    const Hardware machine = hardware(settings_.instruments);
    const bool limited = settings_.hardwareLimits && machine.main > 0;
    std::array<Voice*, kVoices> tones[2], drums;
    int toneCount[2] = {0, 0}, drumCount = 0;
    for (auto& v : voices_) {
        v.silenced = false;
        if (!limited || v.stage == Voice::Stage::Off || v.wait > 0 || v.region || v.userWave >= 0 || v.kind != Engine::Wavetable)
            continue;
        if (!v.drum) {
            const int kind = usesSecond(settings_.instruments, v.inst) ? 1 : 0;
            tones[kind][size_t(toneCount[kind]++)] = &v;
        } else if (v.stage != Voice::Stage::Release) {
            drums[size_t(drumCount++)] = &v;
        }
    }
    if (!limited) return;

    // A new hit takes over from an old one; of hits together, the weightier wins.
    auto rank = [](int key) {
        if (key == 35 || key == 36) return 0;
        if (key == 38 || key == 40) return 1;
        return key >= 41 && key <= 50 && key != 42 && key != 44 && key != 46 && key != 49 ? 2 : 3;
    };
    std::sort(drums.begin(), drums.begin() + drumCount, [&](const Voice* a, const Voice* b) {
        const int ageA = int(a->age * 100), ageB = int(b->age * 100);
        if (ageA != ageB) return ageA < ageB;
        return rank(a->key) != rank(b->key) ? rank(a->key) < rank(b->key) : a->serial > b->serial;
    });
    for (int i = machine.drums; i < drumCount; ++i) cut(*drums[size_t(i)]);
    drumCount = std::min(drumCount, machine.drums);

    for (int kind = 0; kind < 2; ++kind) {
        int free = kind ? machine.second : machine.main;
        auto* first = tones[kind].data();
        auto* last = first + toneCount[kind];
        // Keys still down come first; release tails and pedalled notes fill what is spare, newest first.
        auto* tails = std::partition(first, last, [](const Voice* v) { return v->held && !v->echo; });
        int held = int(tails - first);
        if (machine.shared && kind == 0) {
            // A drum that has mostly died away gives its channel back if a note wants it.
            for (int i = 0; i < drumCount; ++i)
                if (held > free - drumCount && drums[size_t(i)]->stage == Voice::Stage::Decay &&
                    drums[size_t(i)]->level < 0.15f) {
                    cut(*drums[size_t(i)]);
                    drums[size_t(i--)] = drums[size_t(--drumCount)];
                }
            free -= drumCount;
        }
        if (held <= free) {
            std::sort(tails, last, [](const Voice* a, const Voice* b) { return a->serial > b->serial; });
            for (auto* v = tails + std::min<ptrdiff_t>(free - held, last - tails); v < last; ++v) (*v)->silenced = true;
            continue;
        }
        for (auto* v = tails; v < last; ++v) (*v)->silenced = true;
        std::sort(first, tails, [](const Voice* a, const Voice* b) {
            return a->key != b->key ? a->key < b->key : a->serial > b->serial;
        });
        // Two parts on the same note need only one channel.
        std::array<Voice*, kVoices> notes;
        int count = 0;
        for (auto* v = first; v < tails; ++v) {
            if (count && notes[size_t(count - 1)]->key == (*v)->key) (*v)->silenced = true;
            else notes[size_t(count++)] = *v;
        }
        if (count <= free) continue;
        int low = 0, high = count - 1;
        for (int own = 0; own < free - 1; ++own) own % 2 ? ++low : --high;
        const int turns = high - low + 1;
        const int now = low + int(clock_ / uint64_t(rate_ / kArpRate) % uint64_t(turns));
        for (int i = low; i <= high; ++i) notes[size_t(i)]->silenced = i != now || free <= 0;
    }
}

void Synth::renderBlock(float* stereo, int frames) {
    shareChannels();
    std::fill(stereo, stereo + frames * 2, 0.0f);
    const double dt = 1.0 / rate_;
    const float smooth = float(1 - std::exp(-dt / 0.004));  // 4 ms, avoids zipper noise
    std::array<float, kChannels> peak{};
    reverbSend_.assign(size_t(frames) * 2, 0.0f);
    chorusSend_.assign(size_t(frames) * 2, 0.0f);
    if (capture_) block_.assign(size_t(kChannels) * frames, 0.0f);

    for (auto& v : voices_) {
        if (v.stage == Voice::Stage::Off) continue;
        if (v.offIn >= 0 && (v.offIn -= float(frames * dt)) <= 0) {
            v.offIn = -1;
            if (v.held) release(v);
        }
        if (v.wait > 0 && (v.wait -= float(frames * dt)) > 0) continue;
        if (v.region) {
            renderFontVoice(v, stereo, frames, peak[v.channel]);
            continue;
        }
        const Channel& c = channels_[v.channel];
        const Instrument& in = v.inst;
        const float target = audible(v.channel) && !v.silenced ? channelGain(v.channel) : 0.0f;
        if (v.gain < 0) v.gain = target;
        double pan = (std::clamp(c.pan, 1, 127) - 1) / 126.0;
        // Some machines could only place a voice in a few positions.
        if (settings_.instruments == InstrumentSet::GameBoy || settings_.instruments == InstrumentSet::X16)
            pan = c.pan < 43 ? 0.0 : c.pan > 85 ? 1.0 : 0.5;
        else if (settings_.instruments == InstrumentSet::Amiga)  // Paula: left, right, right, left
            pan = (v.channel % 4 == 0 || v.channel % 4 == 3) ? 0.22 : 0.78;
        const float left = settings_.mono ? 0.7071f : float(std::cos(pan * kTau / 4));
        const float right = settings_.mono ? 0.7071f : float(std::sin(pan * kTau / 4));

        // Pitch is fixed for the block; vibrato is slow enough for that.
        const bool scc = v.userWave >= 0;
        const UserInstrument* own = in.user >= 0 && settings_.pack ? settings_.pack->find(in.user) : nullptr;
        const bool fm = !scc && !own && !v.drum && v.kind == Engine::Fm;
        const bool extra = !scc && !own && !v.drum && v.kind > Engine::Fm;
        const float toReverb = c.reverb / 127.0f * settings_.reverb, toChorus = c.chorus / 127.0f * settings_.chorus;
        const bool nes = !v.drum && !fm && !scc && !extra && settings_.instruments == InstrumentSet::Famicom;
        const double detune = scc || nes ? 0 : settings_.detuneCents / 100.0 * ((v.channel % 5) - 2) / 2.0;
        const int wheel = std::max(c.mod, c.pressure);
        const double depth = in.vibrato + wheel / 127.0 * 0.5;
        const double tune = v.drum ? 0 : settings_.transpose + c.coarseTune - 64 + (c.fineTune - 8192) / 8192.0;
        const double bend = c.bend / 8192.0 * c.bendRange;
        double vib = v.age > 0.2 || wheel ? depth * std::sin(lfo_ * kTau) : 0;
        if (in.natural)  // comes in gently
            vib = (in.vibrato * std::clamp((v.age - 0.18) / 0.35, 0.0, 1.0) + wheel / 127.0 * 0.5) * std::sin(lfo_ * kTau);
        int arp = 0;
        if (own) {  // its own vibrato and arpeggio; the mod wheel still works
            vib = wheel / 127.0 * 0.5 * std::sin(lfo_ * kTau);
            if (v.age > own->vibratoDelay)
                vib += own->vibrato * std::sin((v.age - own->vibratoDelay) * own->vibratoRate * kTau);
            if (own->arpLength > 1) arp = own->arp[size_t(v.age * own->arpRate) % own->arpLength];
        }
        const double note = v.key + in.transpose + arp + bend + detune + tune + vib + (v.drum ? 0 : fxPitch(v.fx, v.age));
        v.pitch = float(note);
        const double step = 440.0 * std::pow(2.0, (note - 69) / 12) * dt;
        const Wave& w = scc ? userWaves_[v.userWave] : own ? own->wave : in.wave == kCustomWave ? settings_.custom : wave(in.wave);
        const double index = fm ? in.index * (in.indexSustain + (1 - in.indexSustain) *
                                              std::exp(-v.age / std::max(in.indexDecay, 0.01f)))
                                : 0;
        const float damping = 2.0f - 1.8f * std::clamp(in.resonance, 0.0f, 1.0f);
        float filterF = 0;
        if (in.cutoff > 0 && !scc && !fm) {
            const double t = std::min(1.0, v.age / std::max(in.decay, 0.001f));
            const double hz = in.cutoff + (in.cutoffEnd - in.cutoff) * t;
            filterF = float(std::tan(kTau / 2 * std::min(hz, rate_ * 0.45) / rate_));
        }
        const double width = in.duty + in.pwm * std::sin(v.age * kTau * in.pwmRate);
        const bool psg = (in.osc == Osc::PsgPulse || in.osc == Osc::PsgSaw || in.osc == Osc::PsgTriangle) &&
                         !scc && !fm;
        const bool sampled = in.osc == Osc::Sampled && !scc && !fm;
        const bool chip4 = in.osc == Osc::Fm4 && !scc && !fm;
        float levels[4] = {}, levelSteps[4] = {};
        if (chip4) {  // the overtones fall smoothly across the block
            const double hz = step / dt;
            const float bright = float((0.85 + 0.65 * v.velocity) * std::clamp(std::pow(400 / hz, 0.3), 0.35, 1.3));
            float after[4];
            operatorLevels(patch(in.source), v.age, bright, levels);
            operatorLevels(patch(in.source), v.age + frames * dt, bright, after);
            for (int i = 0; i < 4; ++i) levelSteps[i] = (after[i] - levels[i]) / float(frames);
        }
        if (sampled && (!v.recording || v.source != in.source)) {
            v.source = in.source;
            v.recording = &cw::sample(in.source, step / dt);
            v.samplePos = v.chorusPhase = v.age > 0.05 ? kSampleLength : 0;  // joined part way: past its start
        }
        const double pace = sampled ? step / dt / v.recording->root * kSampleRate * dt : 0;  // samples per sample
        const SmoothWave* clean = in.natural && in.osc == Osc::Table && !scc && !fm && !own
            ? &smoothWave(in.strikeWave >= 0 && v.age < in.strikeTime ? in.strikeWave : in.wave) : nullptr;
        const float stepDown = in.stepDb > 0 ? std::pow(10.0f, -in.stepDb / 20) : 1;
        const double aboveRatio = in.aboveMix > 0 ? std::pow(2.0, in.above / 12.0) : 1;
        const float round = float(1 - std::exp(-dt / 0.0008));
        const size_t slot = size_t(&v - voices_.data());
        EngineBlock block{v.kind, c.program, step, v.age, v.velocity, rate_,
                          strings_.data() + slot * stringSize_, stringSize_, &settings_.params};
        if (extra) prepare(block, v.engine);
        auto oscillator = [&](double phase, double by) -> float {
            if (clean) return float(clean->at(phase, by));
            if (!psg) return w[int(phase * 32) & 31] / 127.0f;
            if (in.osc == Osc::PsgPulse) return float(0.6 * smoothPulse(phase, by, width));
            if (in.osc == Osc::PsgSaw) return float(0.8 * smoothSaw(phase, by));
            return float(phase < 0.5 ? 4 * phase - 1 : 3 - 4 * phase);
        };

        for (int n = 0; n < frames && v.stage != Voice::Stage::Off; ++n) {
            switch (v.stage) {
                case Voice::Stage::Attack:
                    v.level += float(dt / std::max(in.attack, 0.001f));
                    if (v.level >= 1) { v.level = 1; v.stage = Voice::Stage::Decay; }
                    break;
                case Voice::Stage::Decay: {
                    const float floor = settings_.envelopes || v.drum ? in.sustain : 1.0f;
                    v.level -= float((1 - floor) * dt / std::max(in.decay, 0.001f));
                    if (v.level <= floor) {
                        v.level = floor;
                        v.stage = floor > 0 ? Voice::Stage::Sustain : Voice::Stage::Off;
                    }
                    break;
                }
                case Voice::Stage::Release:
                    v.level -= float(dt / std::max(in.release, 0.005f));
                    if (v.level <= 0) v.stage = Voice::Stage::Off;
                    break;
                default: break;
            }
            if (v.stage == Voice::Stage::Off) break;

            float sample;
            if (v.drum) {
                float tone = 0;
                if (in.pitch > 0) {
                    const double progress = std::min(1.0, v.age / std::max(in.decay, 0.001f));
                    // A drum's pitch drops fast at first, then settles.
                    const double drop = in.natural ? 1 - std::exp(-5 * progress) : progress;
                    const double hz = in.pitch + (in.pitchEnd - in.pitch) * drop;
                    v.toneHz = float(hz);
                    v.phase += hz * dt;
                    v.phase -= std::floor(v.phase);
                    tone = oscillator(v.phase, hz * dt);
                }
                if (in.noise > 0) {
                    v.noisePhase += in.noiseHz * dt;
                    float sum = 0;
                    int count = 0;
                    while (v.noisePhase >= 1) {
                        v.noisePhase -= 1;
                        if (in.lfsr) {  // 15-bit register, short mode taps bit 6
                            uint32_t r = v.noise & 0x7FFF;
                            if (!r) r = 1;
                            const uint32_t bit = (r ^ (r >> (in.shortNoise ? 6 : 1))) & 1;
                            v.noise = (r >> 1) | (bit << 14);
                        } else {
                            v.noise ^= v.noise << 13;
                            v.noise ^= v.noise >> 17;
                            v.noise ^= v.noise << 5;
                        }
                        v.noiseValue = (v.noise & 1) ? 0.65f : -0.65f;
                        sum += v.noiseValue;
                        ++count;
                    }
                    if (in.natural && count > 1) v.noiseValue = sum / float(count);  // faster than the output: its average
                }
                sample = tone * (1 - in.noise) + v.noiseValue * in.noise;
                if (in.click > 0 && v.age < in.click) {
                    const float before = sample;
                    v.noisePhase += 14000 * dt;
                    while (v.noisePhase >= 1) {
                        v.noisePhase -= 1;
                        v.noise ^= v.noise << 13;
                        v.noise ^= v.noise >> 17;
                        v.noise ^= v.noise << 5;
                        v.noiseValue = (v.noise & 1) ? 0.65f : -0.65f;
                    }
                    // The noise gives way to the drum rather than being switched off.
                    const float share = in.natural ? float(1 - v.age / in.click) : 1.0f;
                    sample = before + (v.noiseValue - before) * share;
                }
            } else if (fm) {
                const float mod = float(std::sin(v.modPhase * kTau + v.feedback * in.feedback));
                v.feedback = mod;
                double s = std::sin(v.phase * kTau + index * mod);
                if (in.halfSine) s = std::max(0.0, s) * 2 - 0.64;
                sample = std::round(float(std::clamp(s, -1.0, 1.0)) * 255) / 255 * 0.7f;  // chip-like steps, level matched
                v.modPhase += step * in.ratio;
                v.modPhase -= std::floor(v.modPhase);
                v.phase += step;
                v.phase -= std::floor(v.phase);
            } else if (extra) {
                sample = engineSample(block, v.engine);
            } else if (chip4) {
                sample = fm4(patch(in.source), v.fm, levels, step);
                for (int i = 0; i < 4; ++i) levels[i] += levelSteps[i];
                v.offset += (sample - v.offset) * float(120 * dt);  // FM leaves a constant offset, which thumps
                sample -= v.offset;
            } else if (sampled) {
                auto read = [&](double at, double by) {
                    return in.stepped ? readStepped(*v.recording, at, by) : readSmooth(*v.recording, at);
                };
                sample = read(v.samplePos, pace);
                if (in.chorus > 0) {
                    const double by = pace * (1 + in.chorus * 0.0595);
                    sample = (sample + read(v.chorusPhase, by)) * 0.7f;
                    v.chorusPhase += by;
                    wrapSample(v.chorusPhase);
                }
                v.samplePos += pace;
                wrapSample(v.samplePos);
            } else {
                sample = oscillator(v.phase, step);
                if (in.ring > 0) {
                    sample *= float(smoothPulse(v.modPhase, step * in.ring, 0.5));
                    v.modPhase += step * in.ring;
                    v.modPhase -= std::floor(v.modPhase);
                }
                if (in.natural && in.chorus > 0) {  // a second generator beside the first
                    const double by = step * (1 + in.chorus * 0.0595);
                    sample = (sample + oscillator(v.chorusPhase, by)) * 0.7f;
                    v.chorusPhase += by;
                    v.chorusPhase -= std::floor(v.chorusPhase);
                }
                if (in.aboveMix > 0 && step * aboveRatio < 0.45) {
                    sample = (sample + oscillator(v.modPhase, step * aboveRatio) * in.aboveMix) / (1 + in.aboveMix * 0.5f);
                    v.modPhase += step * aboveRatio;
                    v.modPhase -= std::floor(v.modPhase);
                }
                v.phase += step;
                v.phase -= std::floor(v.phase);
            }
            if (in.hold > 0) {  // lower sample rate, 8 bit
                v.holdPhase += in.hold * dt;
                if (v.holdPhase >= 1) {
                    v.holdPhase -= std::floor(v.holdPhase);
                    v.holdSample = std::round(sample * 127) / 127;
                }
                sample = v.holdSample;
            }
            if (filterF > 0) {  // state variable low-pass, stable at any cutoff
                const float high = (sample - (damping + filterF) * v.band - v.low) /
                                   (1 + damping * filterF + filterF * filterF);
                const float bandOut = filterF * high + v.band;
                const float lowOut = filterF * bandOut + v.low;
                v.band = filterF * high + bandOut;
                v.low = filterF * bandOut + lowOut;
                sample = lowOut;
            }
            v.age += dt;
            v.gain += (target - v.gain) * smooth;
            float amp = v.level * v.velocity * v.gain;
            if (in.natural && !scc && !fm) {
                // Only the envelope moves in steps, and its last one fades, so notes end without a tick.
                float level = v.level * v.level;
                if (in.stepDb > 0) {  // each step lowers it by the same share
                    float held = 1;
                    for (int down = 1; down < in.steps && held * stepDown >= level; ++down) held *= stepDown;
                    if (held * stepDown < level) level = held;
                } else if (in.steps > 0 && level * in.steps > 1) level = std::ceil(level * in.steps - 0.001f) / in.steps;
                v.shape += (level - v.shape) * round;
                amp = v.shape * v.velocity * v.gain;
            } else if (in.steps > 0 && !scc && !fm) {
                amp = std::ceil(amp * in.steps - 0.001f) / in.steps;  // up, so quiet notes do not vanish
            }
            v.loud = amp;
            // The chip sets are level matched to the wavetable one.
            // Set order: Full, Pulse, Chip, NES, Amiga, SNES, Genesis, GB, GBA, X16, SF2, Triangle, own, C64, PC Engine, SMS.
            static constexpr float kTrim[] = {1, 1, 1, .92f, .97f, 1.18f, .80f, .96f, .95f, .72f, 1, .78f, .9f, .9f, .85f, .75f};
            static constexpr float kEngineTrim[] = {1, 1, 1.25f, 1, 3.0f, 0.88f};
            const float trim = scc || fm ? 1.0f
                               : v.kind > Engine::Fm ? kEngineTrim[int(v.kind)]
                                                               : kTrim[int(settings_.instruments)];
            const float out = sample * amp * settings_.masterGain * trim;
            stereo[2 * n] += out * left;
            stereo[2 * n + 1] += out * right;
            reverbSend_[2 * n] += out * left * toReverb;
            reverbSend_[2 * n + 1] += out * right * toReverb;
            chorusSend_[2 * n] += out * left * toChorus;
            chorusSend_[2 * n + 1] += out * right * toChorus;
            if (capture_) block_[size_t(v.channel) * frames + n] += sample * amp;
            peak[v.channel] = std::max(peak[v.channel], std::abs(sample * amp));
        }
    }

    if (capture_) {
        for (int ch = 0; ch < kChannels; ++ch) {
            float* ring = traces_.data() + size_t(ch) * kTraceSize;
            for (int n = 0; n < frames; ++n) ring[(tracePos_ + n) % kTraceSize] = block_[size_t(ch) * frames + n];
        }
        tracePos_ = (tracePos_ + frames) % kTraceSize;
    }
    lfo_ = std::fmod(lfo_ + 5.5 * frames * dt, 1.0);
    clock_ += uint64_t(frames);
    for (int i = 0; i < kChannels; ++i)
        meter_[i] = std::max(peak[i], meter_[i] * float(std::exp(-frames * dt / 0.15)));

    // The SNES set is heard through a light echo.
    if (settings_.instruments == InstrumentSet::Snes && settings_.engine == Engine::Wavetable && !sccMode_ &&
        !echo_.empty()) {
        for (int n = 0; n < frames; ++n) {
            const float l = echo_[echoPos_], r = echo_[echoPos_ + 1];
            echoLeft_ += (l - echoLeft_) * 0.85f;
            echoRight_ += (r - echoRight_) * 0.85f;
            echo_[echoPos_] = stereo[2 * n] + echoRight_ * 0.25f;  // crosses sides
            echo_[echoPos_ + 1] = stereo[2 * n + 1] + echoLeft_ * 0.25f;
            stereo[2 * n] += echoLeft_ * 0.2f;
            stereo[2 * n + 1] += echoRight_ * 0.2f;
            echoPos_ = (echoPos_ + 2) % echo_.size();
        }
        tail_ = activeVoices() ? rate_ : std::max(0, tail_ - frames);
    } else {
        tail_ = 0;
    }

    effects_.process(stereo, reverbSend_.data(), chorusSend_.data(), frames);

    equalizer_.process(stereo, frames, settings_.eq, rate_);

    const float a = settings_.lowpassHz > 0
                        ? float(1 - std::exp(-kTau * settings_.lowpassHz * dt)) : 1.0f;
    for (int n = 0; n < frames; ++n) {
        lpLeft_ += (stereo[2 * n] - lpLeft_) * a;
        lpRight_ += (stereo[2 * n + 1] - lpRight_) * a;
        stereo[2 * n] = soften(lpLeft_);
        stereo[2 * n + 1] = soften(lpRight_);
    }
}

}  // namespace cw
