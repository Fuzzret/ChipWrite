// Behaviour checks for the engine, measured on rendered samples.
#include <cmath>
#include <cstdio>
#include <memory>
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "config.hpp"
#include "player.hpp"
#include "playlist.hpp"
#include "text.hpp"

using namespace cw;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// Builds a format-0 file at 480 ticks per quarter, 120 BPM (960 ticks = 1 s).
struct Track {
    std::vector<uint8_t> bytes;
    Track& at(uint32_t delta, std::initializer_list<int> msg) {
        uint8_t v[4];
        int n = 0;
        do { v[n++] = delta & 0x7F; delta >>= 7; } while (delta);
        while (n--) bytes.push_back(uint8_t(v[n] | (n ? 0x80 : 0)));
        for (int b : msg) bytes.push_back(uint8_t(b));
        return *this;
    }
    std::shared_ptr<const Song> song() {
        at(0, {0xFF, 0x2F, 0});
        std::vector<uint8_t> f = {'M','T','h','d',0,0,0,6,0,0,0,1,0x01,0xE0,'M','T','r','k'};
        const uint32_t n = uint32_t(bytes.size());
        for (int s = 24; s >= 0; s -= 8) f.push_back(uint8_t(n >> s));
        f.insert(f.end(), bytes.begin(), bytes.end());
        return std::make_shared<const Song>(parseMidi(f));
    }
};

static double rms(Player& p, double seconds) {
    std::vector<float> buf(size_t(seconds * p.synth.sampleRate()) * 2);
    p.render(buf.data(), int(buf.size() / 2));
    double sum = 0;
    for (float s : buf) sum += double(s) * s;
    return std::sqrt(sum / buf.size());
}

static bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * b; }

static std::vector<uint8_t> scc(std::initializer_list<int> body) {
    std::vector<uint8_t> m = {0x7D, 0x77, 0x57, 0x33};
    unsigned sum = 0;
    for (int b : body) { m.push_back(uint8_t(b)); sum += unsigned(b); }
    m.push_back(uint8_t((128 - sum % 128) % 128));
    m.push_back(0xF7);
    return m;
}

// Upward zero crossings per second of the left channel.
static double pitch(Synth& s) {
    std::vector<float> b(48000 * 2);
    s.render(b.data(), 48000);
    int n = 0;
    for (int i = 1; i < 48000; ++i) n += b[2 * i - 2] < 0 && b[2 * i] >= 0;
    return n;
}

static double level(Synth& s) {
    std::vector<float> b(4800 * 2);
    s.render(b.data(), 4800);
    double sum = 0;
    for (float v : b) sum += double(v) * v;
    return std::sqrt(sum / b.size());
}

static void extraFeatures() {
    {   // SCC mode 1: silent until a waveform is defined; bad checksums ignored.
        Synth s;
        s.sysex(scc({0, 1}));
        CHECK(s.sccMode());
        s.message(0, 0x90, 69, 100);
        CHECK(level(s) < 1e-6);
        std::vector<uint8_t> wave = {0x7D, 0x77, 0x57, 0x33, 0x11, 5};
        unsigned sum = 0x11 + 5;
        for (int i = 0; i < 32; ++i) { wave.push_back(i < 16 ? 7 : 8); sum += wave.back(); }
        auto bad = wave;
        bad.push_back(uint8_t((129 - sum % 128) % 128));
        s.sysex(bad);
        CHECK(!s.userWaveDefined(5));
        wave.push_back(uint8_t((128 - sum % 128) % 128));
        wave.push_back(0xF7);
        s.sysex(wave);
        CHECK(s.userWaveDefined(5));
        s.message(0, 0xC0, 5, 0);
        s.message(0, 0x90, 69, 100);
        CHECK(level(s) > 0.01);
        CHECK(std::abs(pitch(s) - 440) <= 2);  // no detune in this mode
        Wave w{};
        CHECK(s.channelWave(0, w) && w[0] == 0x70 && w[31] == -128);
        s.sysex(scc({0, 0}));
        CHECK(!s.sccMode() && s.activeVoices() == 0);
    }
    {   // 8-bit waveform entry: high nibble first.
        Synth s;
        s.sysex(scc({0, 1}));
        std::vector<uint8_t> m = {0x7D, 0x77, 0x57, 0x33, 1, 2};
        unsigned sum = 3;
        for (int i = 0; i < 32; ++i) { m.push_back(1); m.push_back(2); sum += 3; }
        m.push_back(uint8_t((128 - sum % 128) % 128));
        m.push_back(0xF7);
        s.sysex(m);
        s.message(0, 0xC0, 2, 0);
        s.message(0, 0x90, 60, 100);
        Wave w{};
        CHECK(s.channelWave(0, w) && w[0] == 0x12);
    }
    {   // FM mode: audible, one port, 36 melodic voices, one snare at a time.
        Synth s;
        Settings set;
        set.engine = Engine::Fm;
        s.setSettings(set);
        s.message(1, 0x90, 60, 100);
        CHECK(s.activeVoices() == 0);
        s.message(0, 0x90, 60, 100);
        CHECK(level(s) > 0.005);
        for (int ch = 0; ch < 8; ++ch)
            for (int k = 40; k < 50; ++k) s.message(0, uint8_t(0x90 + ch), uint8_t(k), 90);
        CHECK(s.activeVoices() == kFmVoices);
        s.message(0, 0x99, 38, 100);
        s.message(0, 0x99, 40, 100);
        CHECK(s.activeVoices() == kFmVoices + 1);
        s.message(0, 0x99, 36, 100);
        CHECK(s.activeVoices() == kFmVoices + 2);
    }
    {   // RPN fine and coarse tuning.
        Synth s;
        Settings set;
        set.detuneCents = 0;
        s.setSettings(set);
        s.message(0, 0xC0, 80, 0);
        s.message(0, 0xB0, 101, 0); s.message(0, 0xB0, 100, 2); s.message(0, 0xB0, 6, 76);
        s.message(0, 0x90, 57, 100);  // A3 raised an octave
        CHECK(std::abs(pitch(s) - 440) <= 3);
        s.message(0, 0xB0, 100, 1); s.message(0, 0xB0, 6, 127); s.message(0, 0xB0, 38, 127);
        pitch(s);
        CHECK(std::abs(pitch(s) - 466) <= 3);
    }
    {   // XG bank 127 makes a drum part; the same bank means nothing in GS.
        Synth s;
        s.sysex({0x43, 0x10, 0x4C, 0, 0, 0x7E, 0, 0xF7});
        CHECK(s.system() == System::XG);
        s.message(0, 0xB1, 0, 127);
        CHECK(s.channel(1).drums);
        s.sysex({0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7F, 0, 0x41, 0xF7});
        s.message(0, 0xB1, 0, 127);
        CHECK(s.system() == System::GS && !s.channel(1).drums);
    }
    {   // Tempo list, time base and a MacBinary-style wrapper.
        Track t;
        t.at(0, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(480, {0x90, 60, 80});
        const auto song = t.song();
        CHECK(song->timeBase == 480 && song->tempos.size() == 1 && std::abs(song->tempos[0].bpm - 60) < 1e-9);
        std::vector<uint8_t> wrapped(128, 0);
        const std::vector<uint8_t> file = {'M','T','h','d',0,0,0,6,0,0,0,1,0,96,'M','T','r','k',0,0,0,4,0,0xFF,0x2F,0};
        wrapped.insert(wrapped.end(), file.begin(), file.end());
        CHECK(parseMidi(wrapped).timeBase == 96);
    }
    {   // Text encodings.
        CHECK(toUtf8("plain") == "plain");
        CHECK(toUtf8("\x82\xA0") == "\xE3\x81\x82");      // Shift-JIS hiragana a
        CHECK(toUtf8("\xE3\x81\x82") == "\xE3\x81\x82");  // already UTF-8
        CHECK(toUtf8("\xFF") == "?");
    }
    {   // Settings survive a save and load; bad values are ignored.
        const std::string path = (std::filesystem::temp_directory_path() / "chipwrite-test.ini").string();
        Config c;
        c.synth.engine = Engine::Fm;
        c.synth.detuneCents = 7.5f;
        c.synth.mono = true;
        c.volume = 0.25f;
        c.sampleRate = 44100;
        CHECK(saveConfig(c, path));
        const Config d = loadConfig(path);
        CHECK(d.synth.engine == Engine::Fm && d.synth.detuneCents == 7.5f && d.synth.mono);
        CHECK(d.volume == 0.25f && d.sampleRate == 44100);
        { std::FILE* f = std::fopen(path.c_str(), "w"); std::fputs("engine=9\nvolume=abc\njunk\n", f); std::fclose(f); }
        const Config e = loadConfig(path);
        CHECK(e.synth.engine == Engine::Wavetable && e.volume == 1.0f);
        std::filesystem::remove(path);
    }
}

// Every program and drum key in the chip sets sounds, stays in range and ends.
static void chipSets() {
    for (int set : {3, 4, 5, 6, 7, 8, 9, 11}) {
        Settings cfg;
        cfg.instruments = InstrumentSet(set);
        cfg.drums = set <= 9 ? DrumSet(set - 1) : DrumSet::Standard;
        int quiet = 0, hung = 0, loud = 0;
        for (int n = 0; n < 128 + 47; ++n) {
            Synth s(24000);
            s.setSettings(cfg);
            const bool drum = n >= 128;
            const int key = drum ? 35 + n - 128 : 60;
            if (!drum) s.message(0, 0xC0, uint8_t(n), 0);
            s.message(0, drum ? 0x99 : 0x90, uint8_t(key), 110);
            std::vector<float> b(24000 * 2);
            s.render(b.data(), 24000);
            float peak = 0;
            for (float v : b) peak = std::max(peak, std::abs(v));
            quiet += !(peak > 0.005f);
            loud += !(peak < 0.5f);
            s.message(0, drum ? 0x89 : 0x80, uint8_t(key), 0);
            for (int i = 0; i < 4; ++i) s.render(b.data(), 24000);
            hung += s.activeVoices() != 0;
        }
        CHECK(quiet == 0);
        CHECK(loud == 0);
        CHECK(hung == 0);
    }
}

// A one-sample SoundFont: a looped 100-step sine at 44100 Hz, so 441 Hz at its root.
static std::vector<uint8_t> tinyFont() {
    using Bytes = std::vector<uint8_t>;
    auto u16 = [](Bytes& b, int v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); };
    auto u32 = [&](Bytes& b, uint32_t v) { u16(b, int(v & 0xFFFF)); u16(b, int(v >> 16)); };
    auto name = [](Bytes& b, const char* n) {
        char text[20] = {};
        std::snprintf(text, 20, "%s", n);
        b.insert(b.end(), text, text + 20);
    };
    auto chunk = [&](Bytes& to, const char* id, const Bytes& body) {
        to.insert(to.end(), id, id + 4);
        u32(to, uint32_t(body.size()));
        to.insert(to.end(), body.begin(), body.end());
    };
    auto words = [&](Bytes& b, std::initializer_list<int> v) { for (int x : v) u16(b, x); };
    Bytes smpl, phdr, pbag, pgen, inst, ibag, igen, shdr;
    for (int i = 0; i < 1046; ++i) u16(smpl, i < 1000 ? int(20000 * std::sin(6.283185307 * i / 100)) : 0);
    name(phdr, "Sine"); words(phdr, {0, 0, 0}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    name(phdr, "EOP");  words(phdr, {0, 0, 1}); u32(phdr, 0); u32(phdr, 0); u32(phdr, 0);
    words(pbag, {0, 0, 1, 0});
    words(pgen, {41, 0, 0, 0});
    name(inst, "Sine"); u16(inst, 0); name(inst, "EOI"); u16(inst, 1);
    words(ibag, {0, 0, 2, 0});
    words(igen, {54, 1, 53, 0, 0, 0});
    name(shdr, "s"); u32(shdr, 0); u32(shdr, 1000); u32(shdr, 100); u32(shdr, 900); u32(shdr, 44100);
    shdr.push_back(69); shdr.push_back(0); words(shdr, {0, 1});
    name(shdr, "EOS"); for (int i = 0; i < 26; ++i) shdr.push_back(0);
    Bytes sdta = {'s','d','t','a'}, pdta = {'p','d','t','a'}, file = {'s','f','b','k'}, riff;
    chunk(sdta, "smpl", smpl);
    chunk(pdta, "phdr", phdr); chunk(pdta, "pbag", pbag); chunk(pdta, "pgen", pgen); chunk(pdta, "inst", inst);
    chunk(pdta, "ibag", ibag); chunk(pdta, "igen", igen); chunk(pdta, "shdr", shdr);
    chunk(file, "LIST", sdta); chunk(file, "LIST", pdta);
    chunk(riff, "RIFF", file);
    return riff;
}

static void soundFonts() {
    const auto data = tinyFont();
    const auto font = parseSoundFont(data);
    CHECK(font->presets.size() == 1 && font->presets[0].name == "Sine");
    Synth s(44100);
    Settings cfg;
    cfg.instruments = InstrumentSet::SoundFont;
    cfg.detuneCents = 0;
    cfg.reverb = 0;  // levels below are measured dry
    s.setSettings(cfg);
    s.message(0, 0x90, 69, 100);  // no font yet: the built-in set plays
    CHECK(level(s) > 0.005 && s.preset(0) == nullptr);
    s.setSoundFont(font);
    s.message(0, 0x90, 69, 100);
    std::vector<float> b(44100 * 2);
    s.render(b.data(), 44100);
    int crossings = 0;
    for (int i = 1; i < 44100; ++i) crossings += b[2 * i - 2] < 0 && b[2 * i] >= 0;
    CHECK(std::abs(crossings - 441) <= 2);
    CHECK(s.preset(0) && s.activeVoices() == 1);
    s.message(0, 0xB0, 7, 25);
    level(s);
    const double quiet = level(s);
    s.message(0, 0xB0, 7, 100);
    level(s);
    CHECK(near(quiet, level(s) * 0.25, 0.1));
    s.message(0, 0x80, 69, 0);
    level(s);
    CHECK(s.activeVoices() == 0);

    // Damaged files are refused; no cut-off point may crash the reader.
    int accepted = 0;
    for (size_t n = 0; n < data.size(); n += 7) {
        try { parseSoundFont(std::vector<uint8_t>(data.begin(), data.begin() + n)); ++accepted; }
        catch (const std::exception&) {}
    }
    CHECK(accepted < 10);
}

// The added engines: every program sounds at a sensible level, plays in tune and ends.
static void engines() {
    for (int e = int(Engine::Analog); e < kEngineCount; ++e) {
        Settings cfg;
        cfg.engine = Engine(e);
        cfg.detuneCents = 0;
        int quiet = 0, hung = 0, loud = 0;
        double total = 0;
        for (int program = 0; program < 128; ++program) {
            Synth s(24000);
            s.setSettings(cfg);
            s.message(0, 0xC0, uint8_t(program), 0);
            s.message(0, 0x90, 60, 100);
            std::vector<float> b(12000 * 2);
            s.render(b.data(), 12000);
            float peak = 0;
            double sum = 0;
            for (float v : b) { peak = std::max(peak, std::abs(v)); sum += double(v) * v; }
            total += std::sqrt(sum / b.size()) / 128;
            quiet += !(peak > 0.01f);
            loud += !(peak < 0.5f);
            Wave w{};
            CHECK(s.channelWave(0, w));
            s.message(0, 0x80, 60, 0);
            for (int i = 0; i < 8; ++i) s.render(b.data(), 12000);
            hung += s.activeVoices() != 0;
        }
        std::printf("engine %s: mean level %.4f\n", engineName(Engine(e)), total);
        CHECK(quiet == 0);
        CHECK(loud == 0);
        CHECK(hung == 0);
        Synth s;  // A4 on a lead program stays at 440 Hz
        s.setSettings(cfg);
        s.message(0, 0xC0, 80, 0);
        s.message(0, 0x90, 69, 100);
        std::vector<float> b(48000 * 2);
        s.render(b.data(), 48000);
        double best = 0;
        int lag = 0;
        for (int d = 60; d <= 180; ++d) {  // autocorrelation, since partials add zero crossings
            double sum = 0;
            for (int i = 24000; i < 36000; ++i) sum += double(b[2 * i]) * b[2 * (i + d)];
            if (sum > best) { best = sum; lag = d; }
        }
        CHECK(lag >= 108 && lag <= 110);
    }
}

// Each export format produces a file of the right kind; cancelling leaves none.
static void exports() {
    Track t;
    t.at(0, {0x90, 69, 100}).at(960, {0x80, 69, 0});
    const auto song = t.song();
    Synth source(96000);  // above what MP3 and AAC accept
    for (const auto& f : exportFormats()) {
        const auto path = std::filesystem::temp_directory_path() / (std::string("chipwrite-test.") + f.extension);
        const std::string name = path.string(), ext = f.extension;
        try {
            CHECK(exportAudio(song, source, name));
            char head[12] = {};
            if (std::FILE* in = std::fopen(name.c_str(), "rb")) {
                CHECK(std::fread(head, 1, sizeof head, in) == sizeof head);
                std::fclose(in);
            }
            const std::string h(head, sizeof head);
            if (ext == "wav") CHECK(h.substr(0, 4) == "RIFF");
            if (ext == "ogg") CHECK(h.substr(0, 4) == "OggS");
            if (ext == "flac") CHECK(h.substr(0, 4) == "fLaC");
            if (ext == "m4a") CHECK(h.substr(4, 4) == "ftyp");
            if (ext == "mp3") CHECK(h.substr(0, 3) == "ID3" || uint8_t(head[0]) == 0xFF);
            if (ext == "aac") CHECK(uint8_t(head[0]) == 0xFF);
            CHECK(std::filesystem::file_size(path) > 4000);
            CHECK(!exportAudio(song, source, name, [](double) { return false; }));
            CHECK(!std::filesystem::exists(path));
        } catch (const std::exception& e) {
            ++failures;
            std::printf("FAIL export %s: %s\n", f.extension, e.what());
        }
    }
    bool refused = false;
    try { exportAudio(song, source, "song.xyz"); } catch (const std::exception&) { refused = true; }
    CHECK(refused);
}

static void playlistAndVisuals() {
    Playlist list;
    for (const char* f : {"a.mid", "b.MID", "c.midi", "notes.txt"}) list.add(f);
    CHECK(list.size() == 3);
    CHECK(list.next(true) == 0);
    CHECK(list.next(true) == 1);
    CHECK(list.next(true) == 2);
    CHECK(list.next(true) == -1);
    CHECK(list.previous() == 1);
    list.repeat = Repeat::One;
    CHECK(list.next(true) == 1);
    CHECK(list.next(false) == 2);
    list.repeat = Repeat::All;
    CHECK(list.next(true) == 0);
    list.shuffle = true;
    list.repeat = Repeat::Off;
    list.clear();
    for (int i = 0; i < 8; ++i) list.add(std::to_string(i) + ".mid");
    std::vector<int> heard(8, 0);
    for (int i = list.next(true); i >= 0; i = list.next(true)) ++heard[size_t(i)];
    CHECK(heard == std::vector<int>(8, 1));  // shuffle plays each exactly once

    Track t;
    t.at(0, {0x90, 60, 80}).at(960, {0x80, 60, 0}).at(0, {0x91, 64, 90}).at(960, {0x81, 64, 0});
    const auto notes = songNotes(*t.song());
    CHECK(notes.size() == 2 && notes[0].key == 60 && std::abs(notes[0].end - 1.0f) < 1e-4f && notes[1].channel == 1);
    std::vector<uint32_t> pixels;
    drawVideoFrame(pixels, 320, 180, notes, 0.5, 2.0, builtinTheme(0));
    CHECK(pixels.size() == 320u * 180u);
}

static void soundOptions() {
    auto after = [](Synth& s) {  // level a little while after the key is up
        s.message(0, 0x90, 69, 100);
        level(s);
        s.message(0, 0x80, 69, 0);
        level(s);
        level(s);
        return level(s);
    };
    Synth wet, dry;
    wet.message(0, 0xB0, 91, 127);
    dry.message(0, 0xB0, 91, 0);
    CHECK(after(dry) < 1e-6);
    CHECK(after(wet) > 1e-4);

    Synth s;  // one channel on its own engine
    s.setChannelEngine(1, int(Engine::Pluck));
    CHECK(s.engineFor(0) == Engine::Wavetable && s.engineFor(1) == Engine::Pluck);
    s.message(0, 0x91, 60, 100);
    CHECK(level(s) > 0.001);
    for (const auto& v : s.voices())
        if (v.stage != Voice::Stage::Off) CHECK(v.kind == Engine::Pluck);

    Settings cfg;  // a drawn wave is what plays
    cfg.instruments = InstrumentSet::Custom;
    cfg.custom.fill(0);
    Synth silent;
    silent.setSettings(cfg);
    silent.message(0, 0x90, 69, 100);
    CHECK(level(silent) < 1e-6);

    const std::string path = (std::filesystem::temp_directory_path() / "chipwrite-test2.ini").string();
    Config c;
    c.synth.custom[3] = -7;
    c.theme = 5;
    c.recent = {"x.mid", "y.mid"};
    c.playlist = {"z.mid"};
    c.channelEngine[31] = 4;
    CHECK(saveConfig(c, path));
    const Config d = loadConfig(path);
    CHECK(d.synth.custom[3] == -7 && d.theme == 5 && d.recent == c.recent && d.playlist == c.playlist);
    CHECK(d.channelEngine[31] == 4 && d.channelEngine[0] == -1 && d.colors == c.colors);
    std::filesystem::remove(path);
}

static void video() {
    if (!videoSupported()) return;
    Track t;
    t.at(0, {0x90, 69, 100}).at(960, {0x80, 69, 0});
    const auto path = std::filesystem::temp_directory_path() / "chipwrite-test.mp4";
    try {
        CHECK(exportVideo(t.song(), Synth(48000), builtinTheme(0), path.string(), 320, 240));
        CHECK(std::filesystem::file_size(path) > 8000);
        std::filesystem::remove(path);
    } catch (const std::exception& e) {
        ++failures;
        std::printf("FAIL video: %s\n", e.what());
    }
}

int main() {
    playlistAndVisuals();
    soundOptions();
    video();
    exports();
    engines();
    soundFonts();
    chipSets();
    extraFeatures();
    // Held C with CC7 100 -> 20 -> 100 (organ program, so the level holds).
    Track cc7;
    cc7.at(0, {0xC0, 16}).at(0, {0xB0, 7, 100}).at(0, {0x90, 60, 72})
       .at(1920, {0xB0, 7, 20}).at(1920, {0xB0, 7, 100}).at(1920, {0x80, 60, 0})
       .at(960, {0x90, 67, 72}).at(960, {0x80, 67, 0});
    const auto volumeSong = cc7.song();
    CHECK(std::abs(volumeSong->duration - 8.0) < 1e-9);
    {
        Player p;
        p.load(volumeSong);
        p.play();
        rms(p, 0.5); const double loud = rms(p, 1.0); rms(p, 1.0);
        const double quiet = rms(p, 1.0); rms(p, 1.0);
        const double again = rms(p, 1.0);
        CHECK(loud > 0.01);
        CHECK(near(quiet, loud * 0.2, 0.05));
        CHECK(near(again, loud, 0.05));

        // Seek into the held note, the gap after it, then the next note.
        p.seek(3.0); CHECK(p.synth.activeVoices() == 1); CHECK(near(rms(p, 0.5), quiet, 0.1));
        p.seek(6.25); CHECK(p.synth.activeVoices() == 0); CHECK(rms(p, 0.5) < 1e-6);
        p.seek(7.2); CHECK(rms(p, 0.3) > 0.01);
        p.seek(0.0); CHECK(rms(p, 0.5) > 0.01);
    }
    {   // Changes on another channel leave the held note alone.
        Track t;
        t.at(0, {0xC0, 16}).at(0, {0x90, 60, 72}).at(960, {0xB1, 7, 0}).at(960, {0x80, 60, 0});
        Player p; p.load(t.song()); p.play();
        rms(p, 0.25); const double a = rms(p, 0.5); rms(p, 0.5); const double b = rms(p, 0.5);
        CHECK(near(b, a, 0.05));
    }
    {   // Sustain pedal survives a seek, and lifting it ends the note.
        Track t;
        t.at(0, {0xC0, 16}).at(0, {0xB0, 64, 127}).at(0, {0x90, 60, 80}).at(480, {0x80, 60, 0})
         .at(2400, {0xB0, 64, 0}).at(960, {0xB0, 7, 100});
        Player p; p.load(t.song());
        p.seek(2.0); CHECK(p.synth.activeVoices() == 1);
        p.seek(3.5); CHECK(p.synth.activeVoices() == 0);
    }
    {   // A tempo change moves later events. 60 BPM after one second.
        Track t;
        t.at(960, {0xFF, 0x51, 3, 0x0F, 0x42, 0x40}).at(480, {0x90, 60, 80}).at(480, {0x80, 60, 0});
        const auto s = t.song();
        CHECK(s->events.size() == 2 && std::abs(s->events[0].time - 2.0) < 1e-9);
    }
    {   // Running status and velocity-zero note-off.
        Track t;
        t.at(0, {0x90, 60, 80}).at(0, {64, 80}).at(960, {60, 0}).at(0, {64, 0});
        Player p; p.load(t.song()); p.play();
        rms(p, 0.5); CHECK(p.synth.activeVoices() == 2);
        rms(p, 2.0); CHECK(p.synth.activeVoices() == 0); CHECK(p.finished());
    }
    {   // Mute silences a channel.
        Player p; p.load(volumeSong); p.synth.setMute(0, true); p.play();
        CHECK(rms(p, 1.0) < 1e-6);
    }
    {   // Broken input is rejected, not crashed on.
        bool threw = false;
        try { parseMidi({'M','T','h','d',0,0,0,6,0,0}); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
    }
    std::printf(failures ? "%d check(s) failed\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
