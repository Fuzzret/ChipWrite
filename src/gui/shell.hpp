// Desktop integration. Elsewhere than Windows only programPath and restart do anything.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window;

namespace shell {

// Lists ChipWrite under "Open with" for MIDI files, for the current user only.
bool registerFileTypes();
void unregisterFileTypes();
bool fileTypesRegistered();
void openDefaultApps();  // where Windows lets the user make it the default

// True if ChipWrite is already open: the files are handed to it instead.
bool handToRunningCopy(const std::string& dataDir, const std::vector<std::string>& files);
std::vector<std::string> takeHandedFiles(const std::string& dataDir);

std::string programPath();                     // of the running program; empty if not known
void recordVersion(const std::string& version);  // in the list of installed programs, if it is there
bool restart(const std::vector<std::string>& arguments);  // starts it again; call last, before ending

enum class MediaKey { PlayPause, Next, Previous, Stop };
void enableMediaKeys(bool on);  // work while another program has the focus
std::vector<MediaKey> takeMediaKeys();

// One line of text as a white-on-clear picture (alpha is the shape), using the
// system fonts so that any script works. False where this is not available.
bool renderText(const std::string& utf8, int maxWidth, int textHeight, std::vector<uint32_t>& pixels, int& width,
                int& height);

}  // namespace shell
