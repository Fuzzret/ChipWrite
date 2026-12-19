// Feeds a Song to the Synth with sample-accurate timing, seeking and export.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "encode.hpp"
#include "midi.hpp"
#include "synth.hpp"
#include "tune.hpp"
#include "visual.hpp"

namespace cw {

class Player {
public:
    explicit Player(int sampleRate = 48000) : synth(sampleRate) {}

    void load(std::shared_ptr<const Song> song);
    void replace(std::shared_ptr<const Song> song);  // edited song: keeps position and state
    void play();
    void pause() { playing_ = false; }
    void stop();
    void seek(double seconds);       // restores notes held across the target
    void render(float* stereo, int frames);

    bool playing() const { return playing_; }
    bool finished() const;
    double position() const { return position_; }
    double duration() const { return song_ ? song_->duration : 0; }
    const Song* song() const { return song_.get(); }
    std::shared_ptr<const Song> sharedSong() const { return song_; }

    double speed = 1.0;
    bool loop = false;
    double loopFrom = 0, loopTo = 0;  // repeats this section while loopTo > loopFrom
    Synth synth;

    // The module being played, or null for MIDI. Its channels are muted and
    // soloed through `synth`.
    const Tune* tune() const { return tune_.get(); }
    void setCapture(bool on);  // for oscilloscopes, either kind of song
    bool trace(int channel, int count, std::vector<float>& out) const;

private:
    void renderTune(float* stereo, int frames);
    std::shared_ptr<Tune> tune_;
    Equalizer equalizer_;
    bool capture_ = false;
    void dispatch(const Event& e);

    std::shared_ptr<const Song> song_;
    size_t next_ = 0;
    double position_ = 0;
    bool playing_ = false;
    double quiet_ = 0;  // seconds a rip has been silent
};

// Renders the whole song with `source`'s settings and mutes to a stereo audio
// file; the extension picks the format (see exportFormats). `progress` gets
// 0..1 and returns false to cancel.
bool exportAudio(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path,
               const std::function<bool(double)>& progress = {});

// Gain that brings the song to a common loudness without clipping. 1 for silence.
float loudnessGain(std::shared_ptr<const Song> song, const Synth& source,
                   const std::function<bool(double)>& progress = {});

// One file per channel that plays notes, named "<stem> - chNN <instrument>".
// Returns how many were written; muted channels are left out.
int exportStems(std::shared_ptr<const Song> song, const Synth& source, const std::string& folder,
                const std::string& stem, const std::string& extension,
                const std::function<bool(double)>& progress = {});

// Lets one song run on under the start of the next.
class Crossfader {
public:
    // Call before loading the next song into `current`. With 0 seconds nothing
    // is faded: the old song just finishes its last notes (gapless).
    void begin(const Player& current, double seconds);
    void stop() { old_.reset(); }
    bool active() const { return old_ != nullptr; }
    // `stereo` holds the new song: fades it in and adds the old one.
    void mix(float* stereo, int frames);

private:
    std::unique_ptr<Player> old_;
    double length_ = 0, done_ = 0;  // seconds
    std::vector<float> buffer_;
};

struct VideoLook {
    Visual style = Visual::Notes;
    Image background;  // empty for the theme's colour
    Image title;       // alpha is the text; empty for none
    TextDrawer text;   // draws the words of the song; unset for none
    int fps = 30;      // or 60
};

// The same render with a falling-notes picture, as an MP4.
bool exportVideo(std::shared_ptr<const Song> song, const Synth& source, const Theme& theme, const std::string& utf8Path,
                 int width, int height, const std::function<bool(double)>& progress = {},
                 const VideoLook& look = {});

}  // namespace cw
