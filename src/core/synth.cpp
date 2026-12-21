#include "synth.hpp"

#include <algorithm>
#include <cmath>

#include "smooth.hpp"

namespace cw {
namespace {
constexpr double kTau = 6.283185307179586;
constexpr int kBlock = 128;  // pitch, tone and filters move this often, in samples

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
        if (v.stage != Voice::Stage::Off && v.userWave < 0 && !v.region)
            v.inst = instrumentFor(v.channel, v.key, v.drum);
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
                if (v.region && v.channel == ch && v.region->exclusive == r.exclusive && v.serial < first)
                    v.stage = Voice::Stage::Off;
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
        if (++layers == 8) break;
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

    const double pan = std::clamp((std::clamp(c.pan, 1, 127) - 1) / 126.0 + r.pan / 2.0, 0.0, 1.0);
    const float left = settings_.mono ? 0.7071f : float(std::cos(pan * kTau / 4));
    const float right = settings_.mono ? 0.7071f : float(std::sin(pan * kTau / 4));
    const int wheel = std::max(c.mod, c.pressure);
    const double bend = v.drum ? 0 : settings_.transpose + c.bend / 8192.0 * c.bendRange + c.coarseTune - 64 +
                                     (c.fineTune - 8192) / 8192.0;
    const double vib = wheel / 127.0 * 0.5 * std::sin(lfo_ * kTau);
    const double semitones = (v.key - r.rootKey) * r.keyScale + r.tune + bend + vib;
    const double step = r.sampleRate * std::pow(2.0, semitones / 12) * dt;

    // Envelope times are for a 100 dB fall.
    const float decayFactor = float(std::pow(1e-5, dt / std::max(r.decay, 0.001f)));
    const float releaseFactor = float(std::pow(1e-5, dt / std::max(r.release, 0.008f)));
    const float a = r.cutoff > 0 && r.cutoff < rate_ * 0.45f
                        ? float(1 - std::exp(-kTau * r.cutoff * dt)) : 1.0f;
    const float* data = font_->samples.data();
    const float toReverb = c.reverb / 127.0f * settings_.reverb, toChorus = c.chorus / 127.0f * settings_.chorus;

    for (int n = 0; n < frames; ++n) {
        switch (v.stage) {
            case Voice::Stage::Attack:
                if (v.age >= r.delay) v.level += float(dt / std::max(r.attack, 0.001f));
                if (v.level >= 1) { v.level = 1; v.stage = Voice::Stage::Decay; }
                break;
            case Voice::Stage::Decay:
                if (v.age >= r.delay + r.attack + r.hold) v.level *= decayFactor;
                if (v.level <= r.sustain) {
                    v.level = r.sustain;
                    v.stage = r.sustain > 1e-4f ? Voice::Stage::Sustain : Voice::Stage::Off;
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
        const size_t next = loops && i + 1 >= r.loopEnd ? r.loopStart : i + 1;
        const float t = float(v.samplePos - double(i));
        const float raw = data[i] * (1 - t) + data[next] * t;
        v.low += (raw - v.low) * a;
        v.samplePos += step;
        v.age += dt;
        v.gain += (target - v.gain) * smooth;
        const float amp = v.level * v.velocity * v.velocity * v.gain * r.gain;
        const float out = v.low * amp * settings_.masterGain * 2.0f;
        stereo[2 * n] += out * left;
        stereo[2 * n + 1] += out * right;
        reverbSend_[2 * n] += out * left * toReverb;
        reverbSend_[2 * n + 1] += out * right * toReverb;
        chorusSend_[2 * n] += out * left * toChorus;
        chorusSend_[2 * n + 1] += out * right * toChorus;
        if (capture_) block_[size_t(v.channel) * frames + n] += v.low * amp * 2.0f;
        peak = std::max(peak, std::abs(v.low * amp * 2.0f));
    }
}

void Synth::noteOn(int ch, int key, int velocity) {
    const Channel& c = channels_[ch];
    if (chasing_ && c.drums) return;  // a drum hit in the past is not replayed

    // Retriggering a key releases the old voice; drums replace it outright.
    for (auto& v : voices_) {
        if (v.stage == Voice::Stage::Off || v.channel != ch || v.key != key) continue;
        if (c.drums) cut(v);
        else if (v.held) release(v);
    }
    if (c.drums && (key == 42 || key == 44))  // closing the hi-hat ends the open one
        for (auto& v : voices_)
            if (v.stage != Voice::Stage::Off && v.channel == ch && v.drum && v.key == 46 && !v.region) cut(v);
    if (fontActive(ch) && startFontVoices(ch, key, velocity)) return;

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
}

// Ends a drum at once, but without the click of stopping dead.
void Synth::cut(Voice& v) {
    if (v.region) {
        v.stage = Voice::Stage::Off;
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
        release(v);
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

void Synth::renderBlock(float* stereo, int frames) {
    std::fill(stereo, stereo + frames * 2, 0.0f);
    const double dt = 1.0 / rate_;
    const float smooth = float(1 - std::exp(-dt / 0.004));  // 4 ms, avoids zipper noise
    std::array<float, kChannels> peak{};
    reverbSend_.assign(size_t(frames) * 2, 0.0f);
    chorusSend_.assign(size_t(frames) * 2, 0.0f);
    if (capture_) block_.assign(size_t(kChannels) * frames, 0.0f);

    for (auto& v : voices_) {
        if (v.stage == Voice::Stage::Off) continue;
        if (v.region) {
            renderFontVoice(v, stereo, frames, peak[v.channel]);
            continue;
        }
        const Channel& c = channels_[v.channel];
        const Instrument& in = v.inst;
        const float target = audible(v.channel) ? channelGain(v.channel) : 0.0f;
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
        const double note = v.key + in.transpose + arp + bend + detune + tune + vib;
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
        const double width = in.duty + in.pwm * std::sin(v.age * kTau * 0.9);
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
                if (in.steps > 0 && level * in.steps > 1) level = std::ceil(level * in.steps - 0.001f) / in.steps;
                v.shape += (level - v.shape) * round;
                amp = v.shape * v.velocity * v.gain;
            } else if (in.steps > 0 && !scc && !fm) {
                amp = std::ceil(amp * in.steps - 0.001f) / in.steps;  // up, so quiet notes do not vanish
            }
            // The chip sets are level matched to the wavetable one.
            // Set order: Full, Pulse, Chip, NES, Amiga, SNES, Genesis, GB, GBA, X16, SF2, Triangle.
            static constexpr float kTrim[] = {1, 1, 1, .92f, .97f, 1.18f, .80f, .96f, .95f, .72f, 1, .78f, .9f};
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
