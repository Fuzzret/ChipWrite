#include "player.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace cw {

void Player::load(std::shared_ptr<const Song> song) {
    song_ = std::move(song);
    playing_ = false;
    position_ = 0;
    next_ = 0;
    loopFrom = loopTo = 0;
    synth.reset();
    equalizer_.clear();
    tune_.reset();
    if (song_ && song_->module) {
        tune_ = song_->module->open(synth.sampleRate(), song_->track);
        tune_->setCapture(capture_);
    }
}

void Player::setCapture(bool on) {
    capture_ = on;
    synth.setCapture(on);
    if (tune_) tune_->setCapture(on);
}

bool Player::trace(int channel, int count, std::vector<float>& out) const {
    return tune_ ? tune_->trace(channel, count, out) : synth.trace(channel, count, out);
}

void Player::renderTune(float* stereo, int frames) {
    const int rate = synth.sampleRate();
    bool solo = false;
    for (int c = 0; c < tune_->channels(); ++c) solo = solo || synth.soloed(c);
    for (int c = 0; c < tune_->channels(); ++c) tune_->setMute(c, synth.muted(c) || (solo && !synth.soloed(c)));
    tune_->render(stereo, frames, speed);
    const bool section = loopTo > loopFrom && loopFrom < song_->duration;
    for (int i = 0; i < frames; ++i) {
        float fade = 1;
        if (song_->module->fade && !section)
            fade = float(std::clamp((song_->duration - position_ - i * speed / rate) / 5, 0.0, 1.0));
        float left = stereo[2 * i] * fade, right = stereo[2 * i + 1] * fade;
        if (synth.settings().mono) left = right = (left + right) / 2;
        stereo[2 * i] = left;
        stereo[2 * i + 1] = right;
    }
    equalizer_.process(stereo, frames, synth.settings().eq, rate);
    position_ += frames * speed / rate;
    if (section) {
        if (position_ >= std::min(loopTo, song_->duration)) seek(loopFrom);
    } else if (position_ >= song_->duration) {
        if (loop && song_->duration > 0) seek(0);
        else playing_ = false;
    }
}

void Player::replace(std::shared_ptr<const Song> song) {
    const bool was = playing_;
    song_ = std::move(song);
    seek(position_);
    playing_ = was;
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
    if (tune_) return position_ >= song_->duration;
    return song_ && next_ >= song_->events.size() && position_ >= song_->duration &&
           synth.activeVoices() == 0 && !synth.tailing();
}

void Player::dispatch(const Event& e) {
    if (e.status == 0xF0) synth.sysex(e.sysex);
    else synth.message(e.port, e.status, e.d1, e.d2);
}

void Player::seek(double seconds) {
    if (!song_) return;
    const double to = std::clamp(seconds, 0.0, song_->duration);
    if (tune_) {  // a module only runs forwards
        if (to < position_) {
            tune_ = song_->module->open(synth.sampleRate(), song_->track);
            tune_->setCapture(capture_);
            position_ = 0;
        }
        tune_->skip(to - position_, 1);
        position_ = to;
        return;
    }
    position_ = to;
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
    if (tune_) {
        renderTune(stereo, frames);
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
        const bool section = loopTo > loopFrom && loopFrom < song_->duration;
        if (section) {
            if (position_ >= std::min(loopTo, song_->duration) - perFrame / 2) {
                seek(loopFrom);
                continue;
            }
            const double left = (std::min(loopTo, song_->duration) - position_) / perFrame;
            chunk = std::clamp(int(std::lround(left)), 1, chunk);
        }
        synth.render(stereo, chunk);
        stereo += chunk * 2;
        frames -= chunk;
        position_ += chunk * perFrame;

        if (!section && next_ >= song_->events.size() && position_ >= song_->duration) {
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

void Crossfader::begin(const Player& current, double seconds) {
    old_ = std::make_unique<Player>(current);
    old_->loop = false;
    old_->loopFrom = old_->loopTo = 0;
    length_ = std::max(0.0, seconds);
    done_ = 0;
}

void Crossfader::mix(float* stereo, int frames) {
    if (!old_) return;
    buffer_.resize(size_t(frames) * 2);
    old_->render(buffer_.data(), frames);
    const double dt = 1.0 / old_->synth.sampleRate();
    for (int i = 0; i < frames; ++i, done_ += dt) {
        const float t = length_ > 0 ? float(std::min(1.0, done_ / length_)) : 1.0f;
        const float in = length_ > 0 ? std::sin(t * 1.5707963f) : 1.0f;  // equal power
        const float out = length_ > 0 ? std::cos(t * 1.5707963f) : 1.0f;
        for (int side = 0; side < 2; ++side) {
            float& s = stereo[2 * i + side];
            s = std::clamp(s * in + buffer_[2 * i + side] * out, -1.0f, 1.0f);
        }
    }
    if (!old_->playing() || (length_ > 0 && done_ >= length_)) old_.reset();
}

namespace {

// A player set up like `source`, ready at the start of the song.
void prepare(Player& player, std::shared_ptr<const Song> song, const Synth& source) {
    player.synth.copySetup(source);
    player.load(std::move(song));
    player.speed = source.settings().tempo;
    player.play();
}

// Stop eight seconds past the song even if a note was never released.
uint64_t limitFor(const Player& player, int rate) {
    return uint64_t((player.duration() / player.speed + 8.0) * rate);
}

bool writeAudio(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path, float gain,
                const std::function<bool(double)>& progress) {
    const AudioFormat* format = formatForPath(utf8Path);  // checked before any file is touched
    if (!format) throw std::runtime_error("Unsupported export format: " + utf8Path);
    const int rate = exportRate(*format, source.sampleRate());
    Player player(rate);
    prepare(player, song, source);

    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    auto writer = openWriter(*format, utf8Path, rate);
    auto discard = [&] {
        writer.reset();  // close first
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    };
    try {
        const uint64_t limit = limitFor(player, rate);
        std::vector<float> buffer(2048);
        uint64_t written = 0;
        while (player.playing() && written < limit) {
            const int frames = int(std::min<uint64_t>(1024, limit - written));
            player.render(buffer.data(), frames);
            for (int i = 0; i < frames * 2; ++i) buffer[i] *= gain;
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

}  // namespace

float loudnessGain(std::shared_ptr<const Song> song, const Synth& source,
                   const std::function<bool(double)>& progress) {
    if (!song) return 1;
    constexpr int kRate = 24000, kBlock = 9600;  // 400 ms blocks
    Player player(kRate);
    prepare(player, std::move(song), source);
    const uint64_t limit = limitFor(player, kRate);
    std::vector<float> buffer(kBlock * 2);
    double sum = 0;
    float peak = 0;
    int blocks = 0;
    for (uint64_t done = 0; player.playing() && done < limit; done += kBlock) {
        player.render(buffer.data(), kBlock);
        double energy = 0;
        for (float v : buffer) {
            energy += double(v) * v;
            peak = std::max(peak, std::abs(v));
        }
        energy /= buffer.size();
        if (energy > 1e-6) { sum += energy; ++blocks; }  // rests do not count
        if (progress && !progress(std::min(1.0, double(done) / limit))) return 1;
    }
    if (!blocks || peak <= 0) return 1;
    const double wanted = 0.14 / std::sqrt(sum / blocks);  // about -17 dBFS
    return float(std::clamp(std::min(wanted, 0.97 / peak), 0.1, 10.0));
}

bool exportAudio(std::shared_ptr<const Song> song, const Synth& source, const std::string& utf8Path,
                 const std::function<bool(double)>& progress) {
    if (!song) return false;
    const float gain = source.settings().normalize ? loudnessGain(song, source) : 1.0f;
    return writeAudio(std::move(song), source, utf8Path, gain, progress);
}

int exportStems(std::shared_ptr<const Song> song, const Synth& source, const std::string& folder,
                const std::string& stem, const std::string& extension,
                const std::function<bool(double)>& progress) {
    if (!song) return 0;
    std::array<int, kChannels> program{};
    std::array<bool, kChannels> used{};
    for (const Event& e : song->events) {
        const int channel = (e.port & 1) * 16 + (e.status & 15);
        if ((e.status & 0xF0) == 0xC0 && !used[channel]) program[channel] = e.d1 & 127;
        if ((e.status & 0xF0) == 0x90 && e.d2) used[channel] = true;
    }
    std::vector<int> channels;
    for (int c = 0; c < kChannels; ++c)
        if (used[c] && !source.muted(c)) channels.push_back(c);
    std::unique_ptr<Tune> names;
    if (song->module) {
        names = song->module->open(8000, song->track);
        for (int c = 0; c < names->channels(); ++c)
            if (!source.muted(c)) channels.push_back(c);
    }

    // One gain for all stems, so that together they still add up to the mix.
    const float gain = source.settings().normalize ? loudnessGain(song, source) : 1.0f;
    int written = 0;
    for (size_t i = 0; i < channels.size(); ++i) {
        const int c = channels[i];
        auto solo = std::make_unique<Synth>(source);
        for (int other = 0; other < kChannels; ++other) solo->setSolo(other, other == c);
        std::string name = c % 16 == kDrumChannel ? "Drums" : programName(program[c]);
        for (char& ch : name)
            if (std::string("\\/:*?\"<>|").find(ch) != std::string::npos) ch = '-';
        char number[8];
        std::snprintf(number, sizeof number, "ch%02d", c + 1);
        std::string base = folder + "/" + stem + " - " + number + " " + name, path = base + "." + extension;
        std::error_code error;
        for (int n = 2; std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), error); ++n)
            path = base + " (" + std::to_string(n) + ")." + extension;  // existing files are kept
        if (!writeAudio(song, *solo, path, gain, [&](double p) {
                return !progress || progress((double(i) + p) / double(channels.size()));
            }))
            break;
        ++written;
    }
    return written;
}

bool exportVideo(std::shared_ptr<const Song> song, const Synth& source, const Theme& theme, const std::string& utf8Path,
                 int width, int height, const std::function<bool(double)>& progress, const VideoLook& look) {
    if (!song) return false;
    constexpr int kRate = 48000, kFps = 30, kPerFrame = kRate / kFps;
    const float gain = source.settings().normalize ? loudnessGain(song, source) : 1.0f;
    Player player(kRate);
    prepare(player, song, source);
    const std::vector<Note> notes = songNotes(*song);
    // A module has no notes to fall, so it gets the oscilloscopes instead.
    const Visual style = song->module && look.style == Visual::Notes ? Visual::Scopes : look.style;
    player.setCapture(style == Visual::Scopes);
    const Image background = fitBackground(look.background, width, height, theme);
    Scene scene;
    scene.style = style;
    scene.notes = &notes;
    scene.duration = song->duration;
    scene.sampleRate = kRate;
    if (background.width) scene.background = &background;
    if (look.title.width) scene.title = &look.title;
    std::vector<float> bars;
    std::vector<int> channels = usedChannels(notes);
    if (player.tune())
        for (int c = 0; c < player.tune()->channels(); ++c) channels.push_back(c);

    const std::filesystem::path path(std::u8string(utf8Path.begin(), utf8Path.end()));
    auto writer = openVideo(utf8Path, width, height, kFps, kRate);
    auto discard = [&] {
        writer.reset();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    };
    try {
        const uint64_t limit = limitFor(player, kFps);
        std::vector<float> sound(kPerFrame * 2);
        std::vector<uint32_t> pixels;
        for (uint64_t frame = 0; player.playing() && frame < limit; ++frame) {
            scene.time = double(frame) / kFps * player.speed;
            player.render(sound.data(), kPerFrame);
            for (float& v : sound) v *= gain;
            if (style == Visual::Spectrum) {  // the last two frames of sound, in mono
                if (scene.sound.size() >= size_t(kPerFrame) * 2)
                    scene.sound.erase(scene.sound.begin(), scene.sound.begin() + kPerFrame);
                for (int i = 0; i < kPerFrame; ++i) scene.sound.push_back((sound[2 * i] + sound[2 * i + 1]) / 2);
            }
            if (style == Visual::Scopes) {
                scene.traces.resize(channels.size());
                for (size_t i = 0; i < channels.size(); ++i) {
                    scene.traces[i].channel = channels[i];
                    if (!player.trace(channels[i], kTraceShown, scene.traces[i].samples))
                        scene.traces[i].samples.clear();
                }
            }
            drawScene(pixels, width, height, scene, theme, bars);
            writer->frame(pixels.data());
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
