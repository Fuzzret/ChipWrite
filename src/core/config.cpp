#include "config.hpp"

#include "files.hpp"
#include "visual.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <locale>
#include <sstream>

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

// Reads a number ignoring the locale, so a saved file reads the same everywhere.
std::from_chars_result parse(const char* from, const char* end, double& out) {
#if defined(__cpp_lib_to_chars)
    return std::from_chars(from, end, out);
#else  // some libraries (Apple's) only read whole numbers this way
    const char* stop = from;
    while (stop < end && *stop != ',') ++stop;
    std::istringstream in(std::string(from, stop));
    in.imbue(std::locale::classic());
    if (!(in >> out)) return {from, std::errc::invalid_argument};
    return {stop, std::errc()};
#endif
}

template <class T>
void number(const std::string& text, T& out, double low, double high) {
    double v = 0;
    const auto r = parse(text.data(), text.data() + text.size(), v);
    if (r.ec == std::errc() && v >= low && v <= high) out = static_cast<T>(v);
}

// Comma-separated numbers; anything after an unreadable entry is skipped.
template <class F>
void list(const std::string& text, int count, F store) {
    size_t at = 0;
    for (int i = 0; i < count && at < text.size(); ++i) {
        double v = 0;
        const auto r = parse(text.data() + at, text.data() + text.size(), v);
        if (r.ec != std::errc()) return;
        store(i, v);
        at = size_t(r.ptr - text.data()) + 1;
    }
}

}  // namespace

Config loadConfig(const std::string& utf8Path) {
    Config c;
    std::ifstream in(toPath(utf8Path));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        int n = -1;
        number(value, n, 0, 1000000);
        if (key == "engine" && n >= 0 && n < kEngineCount) c.synth.engine = Engine(n);
        else if (key == "instruments" && n >= 0 && n <= int(InstrumentSet::MasterSystem)) c.synth.instruments = InstrumentSet(n) == InstrumentSet::Gba ? InstrumentSet::Snes : InstrumentSet(n);
        else if (key == "drums" && n >= 0 && n <= int(DrumSet::MasterSystem)) c.synth.drums = DrumSet(n) == DrumSet::Gba ? DrumSet::Snes : DrumSet(n);
        else if (key == "detune") number(value, c.synth.detuneCents, 0, 20);
        else if (key == "envelopes" && n >= 0) c.synth.envelopes = n != 0;
        else if (key == "mono" && n >= 0) c.synth.mono = n != 0;
        else if (key == "hardwarelimits" && n >= 0) c.synth.hardwareLimits = n != 0;
        else if (key == "lowpass") number(value, c.synth.lowpassHz, 0, 96000);
        else if (key == "volume") number(value, c.volume, 0, 1);
        else if (key == "loop" && n >= 0) c.loop = n != 0;
        else if (key == "framerate") number(value, c.frameRate, 10, 240);
        else if (key == "samplerate") number(value, c.sampleRate, 22050, 192000);
        else if (key == "buffer") number(value, c.bufferFrames, 0, 8192);
        else if (key == "waveforms" && n >= 0) c.waveforms = n != 0;
        else if (key == "soundfont") c.soundFont = value;
        else if (key == "reverb") number(value, c.synth.reverb, 0, 2);
        else if (key == "chorus") number(value, c.synth.chorus, 0, 2);
        else if (key == "transpose") number(value, c.synth.transpose, -24, 24);
        else if (key == "normalize" && n >= 0) c.synth.normalize = n != 0;
        else if (key == "tempo") number(value, c.synth.tempo, 0.25, 4);
        else if (key == "eq") list(value, kBands, [&](int i, double v) {
            if (v >= -120 && v <= 120) c.synth.eq[i] = float(v / 10); });
        else if (key == "pack") c.pack = value;
        else if (key == "visual" && n >= 0 && n <= 2) c.visual = n;
        else if (key == "videosize" && n >= 0 && n <= 3) c.videoSize = n;
        else if (key == "videotitle") c.videoTitle = value.substr(0, 120);
        else if (key == "videobackground") c.videoBackground = value;
        else if (key == "between") c.between = value.rfind("-", 0) == 0 ? -1 : std::min(12.0, std::max(0, n) * 1.0);
        else if (key == "language" && n >= 0 && n <= 2) c.language = n;
        else if (key == "mediakeys" && n >= 0) c.mediaKeys = n != 0;
        else if (key == "songpreset" && c.songPresets.size() < 500) c.songPresets.push_back(value);
        else if (key == "cutoff") number(value, c.synth.params.cutoff, 0.1, 8);
        else if (key == "resonance") number(value, c.synth.params.resonance, 0, 1);
        else if (key == "brightness") number(value, c.synth.params.brightness, 0, 1);
        else if (key == "ring") number(value, c.synth.params.ring, 0.1, 8);
        else if (key == "depth") number(value, c.synth.params.depth, 0, 2);
        else if (key == "customdrawbars" && n >= 0) c.synth.params.customDrawbars = n != 0;
        else if (key == "drawbars") list(value, 9, [&](int i, double v) {
            if (v >= 0 && v <= 8) c.synth.params.drawbars[i] = int(v); });
        else if (key == "wave") list(value, 32, [&](int i, double v) {
            if (v >= -128 && v <= 127) c.synth.custom[i] = int8_t(v); });
        else if (key == "channelengines") list(value, kChannels, [&](int i, double v) {
            if (v >= -1 && v < kEngineCount) c.channelEngine[i] = int(v); });
        else if (key == "skin") c.skin = value;
        else if (key == "theme" && n >= 0 && n <= kThemeCount) c.theme = n;
        else if (key == "colors") list(value, 6, [&](int i, double v) {
            if (v >= 0 && v <= 0xFFFFFF) c.colors[i] = uint32_t(v); });
        else if (key == "windowwidth") number(value, c.windowWidth, 200, 20000);
        else if (key == "windowheight") number(value, c.windowHeight, 200, 20000);
        else if (key == "maximized" && n >= 0) c.maximized = n != 0;
        else if (key == "recent" && c.recent.size() < 10) c.recent.push_back(value);
        else if (key == "playlist") c.playlist.push_back(value);
        else if (key == "shuffle" && n >= 0) c.shuffle = n != 0;
        else if (key == "repeat" && n >= 0 && n <= 2) c.repeat = n;
        else if (key == "checkupdates" && n >= 0) c.checkUpdates = n != 0;
        else if (key == "skipversion") c.skipVersion = value;
        else if (key == "mididevice") c.midiDevice = value;
        else if (key == "ripseconds") number(value, c.ripSeconds, 10, 3600);
        else if (key == "alltracks" && n >= 0) c.allTracks = n != 0;
        else if (key == "tracklength" && c.trackLengths.size() < 5000) c.trackLengths.push_back(value);
        else if (key == "metronome" && n >= 0) c.metronome = n != 0;
        else if (key == "recordbpm") number(value, c.recordBpm, 20, 400);
        else if (key == "recordsnap" && n >= 0 && n <= 4) c.recordSnap = n;
        else if (key == "videofps" && (n == 30 || n == 60)) c.videoFps = n;
        else if (key == "videolyrics" && n >= 0) c.videoLyrics = n != 0;
        else if (key == "liveprogram" && n >= 0 && n <= 127) c.liveProgram = n;
    }
    return c;
}

bool saveConfig(const Config& c, const std::string& utf8Path) { return replaceFile(utf8Path, configText(c)); }

std::string configText(const Config& c) {
    std::ostringstream out;
    auto put = [&out](const char* key, double v) {
        char text[32];
        const auto r = std::to_chars(text, text + sizeof text, v);
        out << key << '=';
        out.write(text, r.ptr - text);
        out << '\n';
    };
    put("engine", int(c.synth.engine));
    put("instruments", int(c.synth.instruments));
    put("drums", int(c.synth.drums));
    put("detune", c.synth.detuneCents);
    put("envelopes", c.synth.envelopes);
    put("mono", c.synth.mono);
    put("hardwarelimits", c.synth.hardwareLimits);
    put("lowpass", c.synth.lowpassHz);
    put("volume", c.volume);
    put("loop", c.loop);
    put("framerate", c.frameRate);
    put("samplerate", c.sampleRate);
    put("buffer", c.bufferFrames);
    put("waveforms", c.waveforms);
    auto text = [&out](const char* key, const std::string& value) {  // a line break would corrupt the file
        if (value.find_first_of("\r\n") == std::string::npos) out << key << '=' << value << '\n';
    };
    auto row = [&out](const char* key, const auto& values) {
        out << key << '=';
        for (const auto v : values) out << std::to_string(static_cast<long long>(v)) << ',';
        out << '\n';
    };
    text("soundfont", c.soundFont);
    put("reverb", c.synth.reverb);
    put("chorus", c.synth.chorus);
    put("transpose", c.synth.transpose);
    put("normalize", c.synth.normalize);
    put("tempo", c.synth.tempo);
    std::array<int, kBands> eq;  // tenths of a dB, since rows are whole numbers
    for (int i = 0; i < kBands; ++i) eq[i] = int(c.synth.eq[i] * 10 + (c.synth.eq[i] < 0 ? -0.5f : 0.5f));
    row("eq", eq);
    put("mediakeys", c.mediaKeys);
    put("language", c.language);
    put("between", c.between < 0 ? -1 : int(c.between + 0.5));
    put("visual", c.visual);
    put("videosize", c.videoSize);
    text("videotitle", c.videoTitle);
    text("videobackground", c.videoBackground);
    text("skin", c.skin);
    text("pack", c.pack);
    for (const auto& s : c.songPresets) text("songpreset", s);
    put("cutoff", c.synth.params.cutoff);
    put("resonance", c.synth.params.resonance);
    put("brightness", c.synth.params.brightness);
    put("ring", c.synth.params.ring);
    put("depth", c.synth.params.depth);
    put("customdrawbars", c.synth.params.customDrawbars);
    row("drawbars", c.synth.params.drawbars);
    row("wave", c.synth.custom);
    row("channelengines", c.channelEngine);
    put("theme", c.theme);
    row("colors", c.colors);
    put("windowwidth", c.windowWidth);
    put("windowheight", c.windowHeight);
    put("maximized", c.maximized);
    for (const auto& r : c.recent) text("recent", r);
    for (const auto& p : c.playlist) text("playlist", p);
    put("shuffle", c.shuffle);
    put("repeat", c.repeat);
    text("mididevice", c.midiDevice);
    put("liveprogram", c.liveProgram);
    put("checkupdates", c.checkUpdates);
    text("skipversion", c.skipVersion);
    put("ripseconds", c.ripSeconds);
    put("alltracks", c.allTracks);
    for (const auto& t : c.trackLengths) text("tracklength", t);
    put("metronome", c.metronome);
    put("recordbpm", c.recordBpm);
    put("recordsnap", c.recordSnap);
    put("videofps", c.videoFps);
    put("videolyrics", c.videoLyrics);
    return out.str();
}

}  // namespace cw
