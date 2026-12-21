#include "presets.hpp"

#include <algorithm>
#include <filesystem>

#include "config.hpp"
#include "files.hpp"

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string fileFor(const std::string& folder, const std::string& name) { return folder + "/" + name + ".ini"; }

}  // namespace

SoundPreset withTone(SoundPreset base, const SoundPreset& tone) {
    base.synth.engine = tone.synth.engine;
    base.synth.instruments = tone.synth.instruments;
    base.synth.drums = tone.synth.drums;
    base.synth.pack = tone.synth.pack;
    base.synth.params = tone.synth.params;
    base.synth.custom = tone.synth.custom;
    base.synth.hardwareLimits = tone.synth.hardwareLimits;
    base.pack = tone.pack;
    base.channelEngine = tone.channelEngine;
    return base;
}

std::string presetName(const std::string& typed) {
    std::string name;
    for (char c : typed)
        if (static_cast<unsigned char>(c) >= 32 && std::string("\\/:*?\"<>|.=").find(c) == std::string::npos)
            name += c;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    return name.substr(0, 60);
}

std::vector<std::string> listFiles(const std::string& folder, const std::string& extension) {
    std::vector<std::string> names;
    std::error_code error;
    for (std::filesystem::directory_iterator it(toPath(folder), error);
         !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
        if (it->path().extension() != extension) continue;
        std::string stem = utf8Name(it->path().stem());
        if (!stem.empty()) names.push_back(std::move(stem));
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<std::string> listPresets(const std::string& folder) { return listFiles(folder, ".ini"); }

bool savePreset(const std::string& folder, const std::string& name, const SoundPreset& preset) {
    if (name.empty() || name != presetName(name)) return false;
    std::error_code error;
    std::filesystem::create_directories(toPath(folder), error);
    Config c;
    c.synth = preset.synth;
    if (preset.synth.pack) c.pack = preset.synth.pack->name;
    c.channelEngine = preset.channelEngine;
    return saveConfig(c, fileFor(folder, name));
}

bool loadPreset(const std::string& folder, const std::string& name, SoundPreset& out) {
    std::error_code error;
    if (name.empty() || name != presetName(name) ||
        !std::filesystem::is_regular_file(toPath(fileFor(folder, name)), error))
        return false;
    const Config c = loadConfig(fileFor(folder, name));
    out.synth = c.synth;
    out.pack = c.pack;
    out.channelEngine = c.channelEngine;
    return true;
}

void deletePreset(const std::string& folder, const std::string& name) {
    if (name.empty() || name != presetName(name)) return;
    std::error_code error;
    std::filesystem::remove(toPath(fileFor(folder, name)), error);
}

}  // namespace cw
