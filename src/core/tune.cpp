#include "tune.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <stdexcept>

#include "midi.hpp"

namespace cw {

bool TraceRing::read(int count, std::vector<float>& out) const {
    out.clear();
    const int size = int(samples.size());
    if (count <= 0 || count * 2 >= size) return false;
    auto back = [&](int n) { return samples[(at + size - n) % size]; };  // 1 is the newest
    int start = count;
    for (int n = count; n < count * 2; ++n)
        if (back(n + 1) <= 0 && back(n) > 0) {
            start = n;
            break;
        }
    bool heard = false;
    out.resize(count);
    for (int i = 0; i < count; ++i) {
        out[i] = back(start - i);
        heard |= std::abs(out[i]) > 1e-4f;
    }
    return heard;
}

Tune::Tune(int rate, int channels) : rate_(rate), channels_(std::clamp(channels, 1, kTuneChannels)) {}

void Tune::setCapture(bool on) {
    if (on != traces_.empty()) return;
    traces_.assign(on ? channels_ : 0, TraceRing{std::vector<float>(4096, 0.0f), 0});
}

bool Tune::trace(int channel, int count, std::vector<float>& out) const {
    out.clear();
    return channel >= 0 && channel < int(traces_.size()) && traces_[channel].read(count, out);
}

void Tune::render(float* stereo, int frames, double speed) {
    float value[kTuneChannels], pan[kTuneChannels], peak[kTuneChannels] = {};
    for (int n = 0; n < frames; ++n) {
        std::fill(value, value + channels_, 0.0f);
        std::fill(pan, pan + channels_, 0.5f);
        sample(speed, value, pan);
        float left = 0, right = 0;
        for (int c = 0; c < channels_; ++c) {
            if (!traces_.empty()) traces_[c].push(value[c]);
            peak[c] = std::max(peak[c], std::abs(value[c]));
            if (mute_[c]) continue;
            left += value[c] * (1 - pan[c]);
            right += value[c] * pan[c];
        }
        stereo[2 * n] = std::clamp(left * gain_ * 2, -1.0f, 1.0f);
        stereo[2 * n + 1] = std::clamp(right * gain_ * 2, -1.0f, 1.0f);
    }
    for (int c = 0; c < channels_; ++c)
        meter_[c] = std::max(peak[c], meter_[c] * float(std::exp(-double(frames) / rate_ / 0.15)));
}

void Tune::skip(double seconds, double speed) {
    float scratch[2 * 512];
    for (int64_t left = int64_t(seconds * rate_ / speed); left > 0; left -= 512)
        render(scratch, int(std::min<int64_t>(left, 512)), speed);
}

const std::array<const char*, 9> kModuleTypes = {"mod", "xm", "s3m", "it", "nsf", "gbs", "spc", "vgm", "vgz"};

bool isModuleFile(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return std::find(kModuleTypes.begin(), kModuleTypes.end(), e) != kModuleTypes.end();
}

std::shared_ptr<const Module> parseModule(const std::vector<uint8_t>& data) {
    if (auto m = parseXm(data)) return m;
    if (auto m = parseNsf(data)) return m;
    if (auto m = parseGbs(data)) return m;
    if (auto m = parseIt(data)) return m;
    if (auto m = parseS3m(data)) return m;
    if (auto m = parseSpc(data)) return m;
    if (auto m = parseVgm(data)) return m;
    return parseMod(data);  // last: its signature is in the middle of the file
}

Song trackOf(std::shared_ptr<const Module> module, int track, double seconds) {
    Song song;
    song.track = std::clamp(track, 0, module->tracks - 1);
    song.title = module->title;
    song.duration = module->guessed && seconds > 0 ? seconds : module->seconds(song.track);
    song.module = std::move(module);
    return song;
}

Song loadSongFile(const std::string& path) {
    const std::vector<uint8_t> data = readFile(path);
    if (auto module = parseModule(data)) {
        const int first = module->firstTrack;
        return trackOf(std::move(module), first);
    }
    if (isModuleFile(path)) throw std::runtime_error("Not a module this player knows");
    return parseMidi(data);
}

}  // namespace cw
