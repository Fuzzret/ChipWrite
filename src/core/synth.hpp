// SCC-style wavetable synthesiser: 32-step waveforms, two 16-channel ports.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "consoles.hpp"
#include "effects.hpp"
#include "engines.hpp"
#include "eq.hpp"
#include <memory>

#include "instruments.hpp"
#include "midi.hpp"
#include "pack.hpp"
#include "soundfont.hpp"

namespace cw {

constexpr int kChannels = 32;
constexpr int kVoices = 64;
constexpr int kTraceSize = 4096;  // samples kept per channel for the scopes
constexpr int kDrumChannel = 9;
constexpr int kFmVoices = 36;   // melodic voices in FM mode, plus five rhythm

enum class System { GM, GM2, GS, GS88, XG };  // last reset message seen

struct Settings {
    Engine engine = Engine::Wavetable;
    InstrumentSet instruments = InstrumentSet::Full;
    DrumSet drums = DrumSet::Standard;
    float detuneCents = 4.0f;   // spread between channels, avoids phase cancelling
    bool envelopes = true;      // false: notes hold at full level, like the bare chip
    std::shared_ptr<const InstrumentPack> pack;  // the user's own instruments, if any
    bool mono = false;
    bool hardwareLimits = false;  // console sets: only as many notes as the machine had
    float lowpassHz = 0;        // 0 disables the filter
    float masterGain = 0.16f;
    float reverb = 1.0f;        // scales every channel's CC91 send
    float chorus = 1.0f;        // and CC93
    int transpose = 0;          // semitones, drums stay put
    std::array<float, kBands> eq{};  // dB per band
    bool normalize = false;     // bring every song to a similar loudness
    double tempo = 1.0;         // carried to exports; the player's speed follows it
    EngineParams params{};
    Wave custom{127, 112, 96, 80, 64, 48, 32, 16, 0, -16, -32, -48, -64, -80, -96, -112,
                127, 112, 96, 80, 64, 48, 32, 16, 0, -16, -32, -48, -64, -80, -96, -112};
};

struct Channel {
    int program = 0, volume = 100, expression = 127, pan = 64, mod = 0;
    int bend = 0;               // -8192..8191
    int bendRange = 2;          // semitones
    int rpnMsb = 127, rpnLsb = 127;
    int bankMsb = 0, pressure = 0;
    int fineTune = 8192;        // RPN 1, 14 bit, centre is in tune
    int coarseTune = 64;        // RPN 2, semitones around 64
    bool sustain = false;
    bool drums = false;
    int reverb = 40, chorus = 0;  // CC91, CC93
    std::array<uint8_t, 128> cc = [] {  // every controller as last sent, for SoundFonts
        std::array<uint8_t, 128> v{};
        v[7] = 100, v[8] = v[10] = 64, v[11] = 127, v[91] = 40;
        return v;
    }();
};

struct Voice {
    enum class Stage { Off, Attack, Decay, Sustain, Release };
    Stage stage = Stage::Off;
    int channel = 0, key = 0;
    float velocity = 0;
    bool held = false;          // key is down
    bool pedalled = false;      // key released while the sustain pedal is down
    bool drum = false;
    Instrument inst{};
    int userWave = -1;          // SCC mode 1 waveform number
    double modPhase = 0;        // FM modulator
    float feedback = 0;
    float low = 0, band = 0;    // voice filter state
    FmState fm{};               // Genesis operators
    double chorusPhase = 0;
    float holdSample = 0;       // sample-and-hold output
    double holdPhase = 1;
    double phase = 0;
    double age = 0;             // seconds since note-on
    float level = 0;            // envelope
    float gain = -1;            // smoothed channel gain
    uint32_t noise = 0x1234567;
    float noiseValue = 0;
    double noisePhase = 0;
    uint64_t serial = 0;
    const Region* region = nullptr;  // set for SoundFont voices
    double samplePos = 0;
    float modLevel = 0, tremolo = 1, filter = 0;  // SoundFont: modulation envelope, and as the last block ended
    bool fading = false;                          // SoundFont: ends in a few milliseconds
    bool silenced = false;      // no hardware channel for it just now
    NoteFx fx{};
    bool echo = false;          // a quieter repeat of a note
    float wait = 0;             // seconds before it starts
    float late = 0, offIn = -1; // how far behind the key it is, and until it lets go
    // As the last block ended, for writing the song out for a sound chip.
    float pitch = 0, loud = 0;  // semitones as a MIDI key; 0..1
    float toneHz = 0;           // a drum's tone
    const Sample* recording = nullptr;  // set for the SNES and Amiga styled sets
    int source = -1;                    // which of them it is
    float offset = 0;                   // the constant part of an FM voice, taken out
    float shape = 0;                    // the stepped envelope, its corners rounded
    EngineState engine{};       // analog, phase, pluck and organ voices
    Engine kind = Engine::Wavetable;
};

class Synth {
public:
    explicit Synth(int sampleRate = 48000);

    void reset();                                   // state back to power-on
    void message(uint8_t port, uint8_t status, uint8_t d1, uint8_t d2);
    void sysex(const std::vector<uint8_t>& data);
    void render(float* stereo, int frames);         // overwrites the buffer

    // Seeking. While chasing, note-offs free voices at once. endChase() then
    // moves each surviving note's envelope to where it would be by `now`.
    void beginChase(double now);
    void chaseTime(double eventTime) { chaseEvent_ = eventTime; }
    void endChase();

    void setSettings(const Settings& s);
    const Settings& settings() const { return settings_; }
    int sampleRate() const { return rate_; }

    void setMute(int channel, bool mute) { mute_[channel] = mute; }
    void setSolo(int channel, bool solo) { solo_[channel] = solo; }
    bool muted(int channel) const { return mute_[channel]; }
    bool soloed(int channel) const { return solo_[channel]; }

    const Channel& channel(int i) const { return channels_[i]; }
    const std::array<Voice, kVoices>& voices() const { return voices_; }
    float meter(int channel) const { return meter_[channel]; }
    int activeVoices() const;
    bool tailing() const { return tail_ > 0 || effects_.ringing(); }  // echo or reverb still sounding
    // A channel plays the global engine unless given its own (-1 to follow).
    void setChannelEngine(int channel, int engine);
    int channelEngine(int channel) const { return channelEngine_[channel]; }
    Engine engineFor(int channel) const;
    // Settings, SoundFont, mutes, solos and channel engines of another synth.
    void copySetup(const Synth& other);
    // Used when the instrument set is SoundFont. Without one, the full
    // wavetable set plays instead.
    void setSoundFont(std::shared_ptr<const SoundFont> font);
    const std::shared_ptr<const SoundFont>& soundFont() const { return font_; }
    const Preset* preset(int channel) const;  // null unless a SoundFont is in use
    bool sccMode() const { return sccMode_; }   // switched by SysEx
    bool userWaveDefined(int i) const { return userDefined_[i & 127]; }
    System system() const { return system_; }
    // One cycle of what the channel is playing now; false if it is silent.
    bool channelWave(int channel, Wave& out) const;
    // Keeps each channel's own output, for drawing oscilloscopes.
    void setCapture(bool on);
    // The latest `count` samples (about -1..1), starting at a rising zero
    // crossing so a steady tone stands still. False if the channel is silent.
    bool trace(int channel, int count, std::vector<float>& out) const;

private:
    void noteOn(int channel, int key, int velocity);
    void noteOff(int channel, int key);
    void release(Voice& v);
    void cut(Voice& v);
    void releasePedalled(int channel);
    void control(int channel, int controller, int value);
    float channelGain(int channel) const;
    bool audible(int channel) const;
    void resetChannels();
    void silence();
    void sccMessage(const std::vector<uint8_t>& data);
    Instrument instrumentFor(int channel, int key, bool drum) const;
    bool fontActive(int channel) const;
    Voice* allocate(bool full);
    void shareChannels();
    void addEffects(uint64_t after, const NoteFx& fx);
    bool startFontVoices(int channel, int key, int velocity);
    void renderBlock(float* stereo, int frames);
    void renderFontVoice(Voice& v, float* stereo, int frames, float& peak);

    int rate_;
    Settings settings_;
    std::array<Channel, kChannels> channels_{};
    std::array<Voice, kVoices> voices_{};
    std::array<bool, kChannels> mute_{}, solo_{};
    std::array<float, kChannels> meter_{};
    uint64_t serial_ = 0;
    bool chasing_ = false;
    double chaseNow_ = 0, chaseEvent_ = 0;
    std::array<double, kVoices> chaseStart_{};
    float lpLeft_ = 0, lpRight_ = 0;
    double lfo_ = 0;
    std::array<NoteFx, kChannels * 128> fx_{};  // for the next note on each key
    uint64_t clock_ = 0;  // samples rendered, which paces the arpeggios
    bool sccMode_ = false;
    std::array<Wave, 128> userWaves_{};
    std::array<bool, 128> userDefined_{};
    System system_ = System::GM;
    std::vector<float> echo_;   // stereo delay line for the SNES set
    size_t echoPos_ = 0;
    float echoLeft_ = 0, echoRight_ = 0;
    int tail_ = 0;
    std::shared_ptr<const SoundFont> font_;
    int stringSize_ = 0;
    Effects effects_{48000};
    bool capture_ = false;
    std::vector<float> block_, traces_;  // this render call; a ring per channel
    size_t tracePos_ = 0;
    Equalizer equalizer_;
    std::vector<float> reverbSend_, chorusSend_;
    std::array<int, kChannels> channelEngine_{};
    std::vector<float> strings_;  // one delay line per voice, for Engine::Pluck
};

}  // namespace cw
