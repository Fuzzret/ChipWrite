// chipwrite-render: MIDI to an audio file from the command line.
#include <cstdio>
#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#include "player.hpp"

static int run(int argc, const std::string* argv) {
    const std::string mode = argc >= 4 ? argv[3] : "";
    static const char* const kSets[] = {"--nes", "--amiga", "--snes", "--genesis", "--gameboy", "--gba", "--x16"};
    int set = -1;
    for (int i = 0; i < 7; ++i)
        if (mode == kSets[i]) set = i;
    static const char* const kEngines[] = {"--analog", "--phase", "--pluck", "--organ"};
    int engine = -1;
    for (int i = 0; i < 4; ++i)
        if (mode == kEngines[i]) engine = int(cw::Engine::Analog) + i;
    const bool fm = mode == "--fm", sf2 = mode == "--sf2", triangle = mode == "--triangle";
    if (!(argc == 3 || (argc == 4 && (fm || triangle || set >= 0 || engine >= 0)) || (argc == 5 && sf2))) {
        std::puts("usage: chipwrite-render <song.mid> <output> [--fm | --analog | --phase | --pluck |\n"
                  "       --organ | --nes | --amiga | --snes | --genesis | --gameboy | --gba | --x16 |\n"
                  "       --triangle | --sf2 <font.sf2>]");
        std::printf("output formats:");
        for (const auto& f : cw::exportFormats()) std::printf(" .%s", f.extension);
        std::puts("");
        return 2;
    }
    try {
        auto song = std::make_shared<const cw::Song>(cw::loadSongFile(argv[1]));
        cw::Synth synth(48000);
        cw::Settings settings;
        if (fm) settings.engine = cw::Engine::Fm;
        if (engine >= 0) settings.engine = cw::Engine(engine);
        if (set >= 0) {
            settings.instruments = cw::InstrumentSet(int(cw::InstrumentSet::Famicom) + set);
            settings.drums = cw::DrumSet(int(cw::DrumSet::Famicom) + set);
            if (settings.instruments == cw::InstrumentSet::Gba) {  // --gba is the SNES set
                settings.instruments = cw::InstrumentSet::Snes;
                settings.drums = cw::DrumSet::Snes;
            }
        }
        if (triangle) settings.instruments = cw::InstrumentSet::Triangle;
        if (sf2) {
            settings.instruments = cw::InstrumentSet::SoundFont;
            synth.setSoundFont(cw::loadSoundFont(argv[4]));
        }
        synth.setSettings(settings);
        cw::exportAudio(song, synth, argv[2]);
        std::printf("rendered %.1f s of music\n", song->duration);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

#ifdef _WIN32
int wmain(int argc, wchar_t** wargv) {
    std::string args[5];
    for (int i = 0; i < argc && i < 5; ++i) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        args[i].resize(n);
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, args[i].data(), n, nullptr, nullptr);
        args[i].resize(n - 1);
    }
    return run(argc, args);
}
#else
int main(int argc, char** argv) {
    std::string args[5];
    for (int i = 0; i < argc && i < 5; ++i) args[i] = argv[i];
    return run(argc, args);
}
#endif
