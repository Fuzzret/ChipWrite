// Feeds a Song to the Synth with sample-accurate timing, seeking and export.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "encode.hpp"
#include "midi.hpp"
#include "synth.hpp"
#include "visual.hpp"

namespace cw {

class Player {
public:
    explicit Player(int sampleRate = 48000) : synth(sampleRate) {}

    void load(std::shared_ptr<const Song> song);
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
    Synth synth;

private:
    void dispatch(const Event& e);

    std::shared_ptr<const Song> song_;
    size_t next_ = 0;
    double position_ = 0;
    bool playing_ = false;
};

// Renders the whole song with `source`'s settings and mutes to a stereo audio
// file; the extension picks the format (see exportFormats). `progress` gets
// 0..1 and returns false to cancel.
bool exportAudio(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path,
               const std::function<bool(double)>& progress = {});

// The same render with a falling-notes picture, as an MP4 at 30 frames a second.
bool exportVideo(std::shared_ptr<const Song> song, const Synth& source, const Theme& theme, const std::string& utf8Path,
                 int width, int height, const std::function<bool(double)>& progress = {});

}  // namespace cw
