// Audio file writers. WAV is always available; OGG and FLAC come from the Xiph
// libraries (CW_XIPH); MP3 and AAC use the encoders built into Windows.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace cw {

struct AudioFormat {
    const char* extension;  // lower case, without the dot
    const char* name;
};

// The formats this build can write, WAV first.
const std::vector<AudioFormat>& exportFormats();

// The format named by a path's extension, or null.
const AudioFormat* formatForPath(const std::string& utf8Path);

// MP3 and AAC accept only 44.1 and 48 kHz.
int exportRate(const AudioFormat& format, int preferred);

class AudioWriter {
public:
    virtual ~AudioWriter() = default;  // closes; the file is incomplete without finish()
    virtual void write(const float* stereo, int frames) = 0;
    virtual void finish() = 0;
};

// Creates or overwrites the file. Throws std::runtime_error on failure.
std::unique_ptr<AudioWriter> openWriter(const AudioFormat& format, const std::string& utf8Path, int rate);

// H.264 and AAC in an MP4 file (Windows only).
class VideoWriter {
public:
    virtual ~VideoWriter() = default;
    virtual void frame(const uint32_t* pixels) = 0;  // 0x00RRGGBB, top row first
    virtual void audio(const float* stereo, int frames) = 0;
    virtual void finish() = 0;
};

bool videoSupported();
std::unique_ptr<VideoWriter> openVideo(const std::string& utf8Path, int width, int height, int fps, int audioRate);

}  // namespace cw
