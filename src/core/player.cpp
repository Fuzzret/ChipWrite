#include "player.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace cw {

void Player::load(std::shared_ptr<const Song> song) {
    song_ = std::move(song);
    playing_ = false;
    position_ = 0;
    next_ = 0;
    synth.reset();
}

void Player::play() {
    if (!song_) return;
    if (finished()) seek(0);
    playing_ = true;
}

void Player::stop() {
    playing_ = false;
    seek(0);
}

bool Player::finished() const {
    return song_ && next_ >= song_->events.size() && position_ >= song_->duration &&
           synth.activeVoices() == 0 && !synth.tailing();
}

void Player::dispatch(const Event& e) {
    if (e.status == 0xF0) synth.sysex(e.sysex);
    else synth.message(e.port, e.status, e.d1, e.d2);
}

void Player::seek(double seconds) {
    if (!song_) return;
    position_ = std::clamp(seconds, 0.0, song_->duration);
    synth.beginChase(position_);
    next_ = 0;
    // Events exactly at the target are left for render() to play normally.
    while (next_ < song_->events.size() && song_->events[next_].time < position_) {
        synth.chaseTime(song_->events[next_].time);
        dispatch(song_->events[next_++]);
    }
    synth.endChase();
}

void Player::render(float* stereo, int frames) {
    if (!song_ || !playing_) {
        std::fill(stereo, stereo + frames * 2, 0.0f);
        return;
    }
    const double perFrame = speed / synth.sampleRate();
    while (frames > 0) {
        while (next_ < song_->events.size() && song_->events[next_].time <= position_ + perFrame / 2)
            dispatch(song_->events[next_++]);

        int chunk = std::min(frames, 256);
        if (next_ < song_->events.size()) {
            const double until = (song_->events[next_].time - position_) / perFrame;
            chunk = std::clamp(int(std::lround(until)), 1, chunk);
        }
        synth.render(stereo, chunk);
        stereo += chunk * 2;
        frames -= chunk;
        position_ += chunk * perFrame;

        if (next_ >= song_->events.size() && position_ >= song_->duration) {
            if (loop && song_->duration > 0) {
                seek(0);
            } else if (synth.activeVoices() == 0 && !synth.tailing()) {
                playing_ = false;
                std::fill(stereo, stereo + frames * 2, 0.0f);
                return;
            }
        }
    }
}

bool exportAudio(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path,
                 const std::function<bool(double)>& progress) {
    if (!song) return false;
    const AudioFormat* format = formatForPath(utf8Path);  // checked before any file is touched
    if (!format) throw std::runtime_error("Unsupported export format: " + utf8Path);
    const int rate = exportRate(*format, source.sampleRate());
    Player player(rate);
    player.synth.copySetup(source);
    player.load(song);
    player.play();

    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    auto writer = openWriter(*format, utf8Path, rate);
    auto discard = [&] {
        writer.reset();  // close first
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    };
    try {
        // Stop eight seconds past the song even if a note was never released.
        const uint64_t limit = uint64_t((song->duration + 8.0) * rate);
        std::vector<float> buffer(2048);
        uint64_t written = 0;
        while (player.playing() && written < limit) {
            const int frames = int(std::min<uint64_t>(1024, limit - written));
            player.render(buffer.data(), frames);
            writer->write(buffer.data(), frames);
            written += frames;
            if (progress && !progress(std::min(1.0, double(written) / limit))) {
                discard();
                return false;
            }
        }
        writer->finish();
    } catch (...) {
        discard();
        throw;
    }
    return true;
}

bool exportVideo(std::shared_ptr<const Song> song, const Synth& source, const Theme& theme, const std::string& utf8Path,
                 int width, int height, const std::function<bool(double)>& progress) {
    if (!song) return false;
    constexpr int kRate = 48000, kFps = 30, kPerFrame = kRate / kFps;
    Player player(kRate);
    player.synth.copySetup(source);
    player.load(song);
    player.play();
    const std::vector<Note> notes = songNotes(*song);

    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    auto writer = openVideo(utf8Path, width, height, kFps, kRate);
    auto discard = [&] {
        writer.reset();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    };
    try {
        const uint64_t limit = uint64_t((song->duration + 8.0) * kFps);
        std::vector<float> sound(kPerFrame * 2);
        std::vector<uint32_t> pixels;
        for (uint64_t frame = 0; player.playing() && frame < limit; ++frame) {
            drawVideoFrame(pixels, width, height, notes, double(frame) / kFps, song->duration, theme);
            writer->frame(pixels.data());
            player.render(sound.data(), kPerFrame);
            writer->audio(sound.data(), kPerFrame);
            if (progress && !progress(std::min(1.0, double(frame + 1) / limit))) {
                discard();
                return false;
            }
        }
        writer->finish();
    } catch (...) {
        discard();
        throw;
    }
    return true;
}

}  // namespace cw
