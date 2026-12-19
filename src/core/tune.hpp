// Music that brings its own instruments and player: tracker modules (MOD, XM,
// S3M, IT) and console rips (NSF, GBS, SPC, VGM). A Song holds one in place of MIDI events.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cw {

constexpr int kTuneChannels = 32;

// The last samples of one channel, for oscilloscopes.
struct TraceRing {
    std::vector<float> samples;
    size_t at = 0;
    void push(float v) {
        samples[at] = v;
        at = (at + 1) % samples.size();
    }
    // `count` samples starting at a rising zero crossing, so a steady tone
    // stands still. False if silent. Needs a ring of at least 2 * count + 1.
    bool read(int count, std::vector<float>& out) const;
};

// One playing instance. It only runs forwards; to go back, open another.
class Tune {
public:
    Tune(int rate, int channels);
    virtual ~Tune() = default;

    // Overwrites `stereo`. `speed` makes the music faster without changing pitch.
    void render(float* stereo, int frames, double speed);
    void skip(double seconds, double speed);  // for seeking

    int channels() const { return channels_; }
    virtual std::string channelName(int channel) const { return "Channel " + std::to_string(channel + 1); }
    void setMute(int channel, bool mute) { mute_[channel] = mute; }
    bool muted(int channel) const { return mute_[channel]; }
    float meter(int channel) const { return meter_[channel]; }
    void setCapture(bool on);
    bool trace(int channel, int count, std::vector<float>& out) const;

protected:
    // The next output sample: each channel's value (about -1..1) and its place
    // from left (0) to right (1).
    virtual void sample(double speed, float* value, float* pan) = 0;
    float gain_ = 0.25f;  // per channel, in the mix
    const int rate_;

private:
    int channels_;
    std::array<bool, kTuneChannels> mute_{};
    std::array<float, kTuneChannels> meter_{};
    std::vector<TraceRing> traces_;
};

// A loaded file, which can be played any number of times.
struct Module {
    std::string format, title, author;
    int tracks = 1, firstTrack = 0;  // console rips hold several songs
    bool fade = false;               // fade out at the end; they would loop for ever
    bool guessed = false;            // `seconds` is only a default: the file does not say
    std::function<double(int track)> seconds;
    std::function<std::unique_ptr<Tune>(int rate, int track)> open;
};

// Extensions of the files parseModule reads, lower case without the dot.
extern const std::array<const char*, 9> kModuleTypes;
bool isModuleFile(const std::string& utf8Path);
// Null if the data is none of these formats; throws std::runtime_error if it
// is one but cannot be played.
std::shared_ptr<const Module> parseModule(const std::vector<uint8_t>& data);

// The per-format readers, used by parseModule. Each returns null for other data.
std::shared_ptr<const Module> parseMod(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseXm(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseNsf(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseGbs(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseS3m(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseIt(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseSpc(const std::vector<uint8_t>& data);
std::shared_ptr<const Module> parseVgm(const std::vector<uint8_t>& data);

}  // namespace cw
