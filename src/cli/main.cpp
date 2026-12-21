// chipwrite-render: songs to audio files from the command line.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "chipexport.hpp"
#include "pack.hpp"
#include "player.hpp"
#include "presets.hpp"
#include "xmwrite.hpp"

namespace {

int usage() {
    std::puts(
        "usage: chipwrite-render <song> <output> [options]\n"
        "\n"
        "The song is MIDI, a tracker module (MOD, XM, S3M, IT) or a console rip (NSF, GBS,\n"
        "SPC, VGM). The output's extension picks the format.\n"
        "\n"
        "Sound engine      --fm --analog --phase --pluck --organ\n"
        "Instrument set    --nes --amiga --snes --genesis --gameboy --x16 --triangle\n"
        "                  --c64 --pcengine --sms\n"
        "                  --sf2 <font.sf2>   --pack <pack.cwpack>\n"
        "--preset <file>   a sound saved in ChipWrite (presets\\*.ini); later options change it\n"
        "--tempo <factor>  0.25 to 4\n"
        "--transpose <n>   semitones, -12 to 12\n"
        "--mute <list>     channels to leave out, such as 3,10\n"
        "--only <list>     the only channels to play\n"
        "--limits          only as many notes at once as the console had\n"
        "--normalize       level out the loudness\n"
        "--rate <hz>       8000 to 192000; the usual is 48000\n"
        "--track <n>       which song of a console rip\n"
        "--length <sec>    for rips that do not say how long they are\n"
        "--stems           one file per channel: the output is a folder\n"
        "--format <ext>    for --stems; the usual is wav");
    std::printf("\noutput formats:");
    for (const auto& f : cw::exportFormats()) std::printf(" .%s", f.extension);
    std::puts(" .xm .vgm .nsf (MIDI songs only)");
    return 2;
}

struct BadOption : std::runtime_error {
    using std::runtime_error::runtime_error;
};

double number(const std::string& option, const std::string& text, double low, double high) {
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (text.empty() || *end || !(v >= low && v <= high)) throw BadOption("bad value for " + option + ": " + text);
    return v;
}

std::vector<int> channelList(const std::string& option, const std::string& text) {
    std::vector<int> out;
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find(',', at), text.size());
        out.push_back(int(number(option, text.substr(at, end - at), 1, cw::kChannels)) - 1);
        at = end + 1;
    }
    return out;
}

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string toText(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

void render(const std::vector<std::string>& args) {
    static const char* const kSets[] = {"--nes", "--amiga", "--snes", "--genesis", "--gameboy", "--gba", "--x16",
                                        "--c64", "--pcengine", "--sms"};
    static const char* const kEngines[] = {"--scc", "--fm", "--analog", "--phase", "--pluck", "--organ"};
    std::vector<std::string> files;
    cw::SoundPreset sound;
    sound.channelEngine.fill(-1);
    cw::Settings& s = sound.synth;
    std::string font, stemFormat = "wav";
    std::vector<int> mute, only;
    int rate = 48000, track = -1;
    double length = 0;
    bool stems = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.rfind("--", 0) != 0) {
            files.push_back(a);
            continue;
        }
        auto value = [&]() -> const std::string& {
            if (i + 1 >= args.size()) throw BadOption(a + " needs a value");
            return args[++i];
        };
        bool known = false;
        for (int n = 0; n < 10; ++n)
            if (a == kSets[n]) {
                s.instruments = n == 5 ? cw::InstrumentSet::Snes  // --gba is the SNES set
                                : n < 7 ? cw::InstrumentSet(int(cw::InstrumentSet::Famicom) + n)
                                        : cw::InstrumentSet(int(cw::InstrumentSet::Commodore64) + n - 7);
                s.drums = cw::matchingDrums(s.instruments);
                known = true;
            }
        for (int n = 0; n < 6; ++n)
            if (a == kEngines[n]) s.engine = cw::Engine(n), known = true;
        if (known) continue;
        if (a == "--triangle") {
            s.instruments = cw::InstrumentSet::Triangle;
        } else if (a == "--sf2") {
            font = value();
            s.instruments = cw::InstrumentSet::SoundFont;
        } else if (a == "--pack") {
            const std::string& path = value();
            s.pack = cw::loadPack(path);
            if (!s.pack) throw std::runtime_error("Not an instrument pack: " + path);
        } else if (a == "--preset") {
            const std::string& given = value();
            const auto path = toPath(given);
            const std::string folder = path.has_parent_path() ? toText(path.parent_path()) : ".";
            if (!cw::loadPreset(folder, toText(path.stem()), sound)) throw std::runtime_error("Cannot read the preset " + given);
            if (!sound.pack.empty())  // kept beside the presets folder
                s.pack = cw::loadPack(toText(toPath(folder) / ".." / "packs" / toPath(sound.pack + ".cwpack")));
        } else if (a == "--tempo") {
            s.tempo = float(number(a, value(), 0.25, 4));
        } else if (a == "--transpose") {
            s.transpose = int(number(a, value(), -12, 12));
        } else if (a == "--mute") {
            mute = channelList(a, value());
        } else if (a == "--only") {
            only = channelList(a, value());
        } else if (a == "--limits") {
            s.hardwareLimits = true;
        } else if (a == "--normalize") {
            s.normalize = true;
        } else if (a == "--rate") {
            rate = int(number(a, value(), 8000, 192000));
        } else if (a == "--track") {
            track = int(number(a, value(), 1, 256)) - 1;
        } else if (a == "--length") {
            length = number(a, value(), 1, 3600);
        } else if (a == "--stems") {
            stems = true;
        } else if (a == "--format") {
            stemFormat = value();
        } else {
            throw BadOption("unknown option " + a);
        }
    }
    if (files.size() != 2) throw BadOption("");

    cw::Song loaded = cw::loadSongFile(files[0]);
    if (loaded.module) {
        if (track >= loaded.module->tracks)
            throw std::runtime_error("The file has only " + std::to_string(loaded.module->tracks) + " tracks");
        loaded = cw::trackOf(loaded.module, track >= 0 ? track : loaded.track, length);
    }
    const auto song = std::make_shared<const cw::Song>(std::move(loaded));
    cw::Synth synth(rate);
    if (!font.empty()) synth.setSoundFont(cw::loadSoundFont(font));
    synth.setSettings(s);
    for (int c = 0; c < cw::kChannels; ++c) {
        synth.setChannelEngine(c, sound.channelEngine[size_t(c)]);
        if (!only.empty()) synth.setMute(c, std::find(only.begin(), only.end(), c) == only.end());
    }
    for (int c : mute) synth.setMute(c, true);

    if (stems) {
        if (!cw::formatForPath("x." + stemFormat)) throw BadOption("unknown format " + stemFormat);
        std::error_code error;
        std::filesystem::create_directories(toPath(files[1]), error);
        const int count = cw::exportStems(song, synth, files[1], toText(toPath(files[0]).stem()), stemFormat);
        std::printf("wrote %d files\n", count);
    } else if (const std::string type = toText(toPath(files[1]).extension());
               type == ".vgm" || type == ".VGM" || type == ".nsf" || type == ".NSF") {
        cw::exportChip(song, synth, files[1]);
        std::puts("wrote the chip file");
    } else if (const std::string ending = toText(toPath(files[1]).extension()); ending == ".xm" || ending == ".XM") {
        cw::saveXm(*song, synth, files[1]);
        std::puts("wrote the module");
    } else {
        cw::exportAudio(song, synth, files[1]);
        std::printf("rendered %.1f s of music\n", song->duration / s.tempo);
    }
}

int run(const std::vector<std::string>& args) {
    try {
        render(args);
        return 0;
    } catch (const BadOption& e) {
        if (*e.what()) std::fprintf(stderr, "error: %s\n\n", e.what());
        return usage();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** wargv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string text(size_t(n > 0 ? n : 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, text.data(), n, nullptr, nullptr);
        text.pop_back();
        args.push_back(std::move(text));
    }
    return run(args);
}
#else
int main(int argc, char** argv) { return run({argv + 1, argv + argc}); }
#endif
