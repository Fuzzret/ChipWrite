#include "encode.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#ifdef CW_XIPH
#include <FLAC/stream_encoder.h>
#include <vorbis/vorbisenc.h>
#endif

#if defined(_WIN32) && !defined(CW_NO_MF)
#define CW_MF
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef CW_MF
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace cw {
namespace {

std::filesystem::path toPath(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

int16_t pcm(float s) { return int16_t(std::lround(std::clamp(s, -1.0f, 1.0f) * 32767)); }

class WavWriter : public AudioWriter {
public:
    WavWriter(const std::string& path, int rate) : out_(toPath(path), std::ios::binary | std::ios::trunc), rate_(rate) {
        if (!out_) throw std::runtime_error("Cannot write " + path);
        header(0);
    }
    void write(const float* stereo, int frames) override {
        bytes_.resize(size_t(frames) * 4);
        for (int i = 0; i < frames * 2; ++i) {
            const int16_t s = pcm(stereo[i]);
            bytes_[2 * i] = char(s & 0xFF);
            bytes_[2 * i + 1] = char(s >> 8);
        }
        out_.write(bytes_.data(), std::streamsize(bytes_.size()));
        written_ += uint64_t(frames);
        if (written_ * 4 > 0xF0000000u) throw std::runtime_error("Song is too long for a WAVE file");
    }
    void finish() override {
        out_.seekp(0);
        header(uint32_t(written_ * 4));
        out_.close();
        if (!out_) throw std::runtime_error("Error while writing the file");
    }

private:
    void put(uint32_t v, int bytes) {
        while (bytes--) { out_.put(char(v & 0xFF)); v >>= 8; }
    }
    void header(uint32_t dataBytes) {
        out_.write("RIFF", 4); put(36 + dataBytes, 4); out_.write("WAVEfmt ", 8);
        put(16, 4); put(1, 2); put(2, 2); put(uint32_t(rate_), 4); put(uint32_t(rate_) * 4, 4);
        put(4, 2); put(16, 2); out_.write("data", 4); put(dataBytes, 4);
    }
    std::ofstream out_;
    int rate_;
    uint64_t written_ = 0;
    std::vector<char> bytes_;
};

#ifdef CW_XIPH
class OggWriter : public AudioWriter {
public:
    OggWriter(const std::string& path, int rate) : out_(toPath(path), std::ios::binary | std::ios::trunc) {
        if (!out_) throw std::runtime_error("Cannot write " + path);
        vorbis_info_init(&info_);
        if (vorbis_encode_init_vbr(&info_, 2, rate, 0.6f)) {  // about 192 kbit/s
            vorbis_info_clear(&info_);
            throw std::runtime_error("OGG cannot encode this sample rate");
        }
        vorbis_comment_init(&comment_);
        vorbis_analysis_init(&dsp_, &info_);
        vorbis_block_init(&dsp_, &block_);
        ogg_stream_init(&stream_, 0x43686970);
        ogg_packet id, comments, books;
        vorbis_analysis_headerout(&dsp_, &comment_, &id, &comments, &books);
        ogg_stream_packetin(&stream_, &id);
        ogg_stream_packetin(&stream_, &comments);
        ogg_stream_packetin(&stream_, &books);
        ogg_page page;
        while (ogg_stream_flush(&stream_, &page)) emit(page);  // audio starts on a new page
    }
    ~OggWriter() override {
        ogg_stream_clear(&stream_);
        vorbis_block_clear(&block_);
        vorbis_dsp_clear(&dsp_);
        vorbis_comment_clear(&comment_);
        vorbis_info_clear(&info_);
    }
    void write(const float* stereo, int frames) override {
        if (frames <= 0) return;  // zero would mark the end of the stream
        float** buffer = vorbis_analysis_buffer(&dsp_, frames);
        for (int i = 0; i < frames; ++i) {
            buffer[0][i] = stereo[2 * i];
            buffer[1][i] = stereo[2 * i + 1];
        }
        vorbis_analysis_wrote(&dsp_, frames);
        drain();
    }
    void finish() override {
        vorbis_analysis_wrote(&dsp_, 0);
        drain();
        out_.close();
        if (!out_) throw std::runtime_error("Error while writing the file");
    }

private:
    void emit(const ogg_page& page) {
        out_.write(reinterpret_cast<const char*>(page.header), page.header_len);
        out_.write(reinterpret_cast<const char*>(page.body), page.body_len);
    }
    void drain() {
        while (vorbis_analysis_blockout(&dsp_, &block_) == 1) {
            vorbis_analysis(&block_, nullptr);
            vorbis_bitrate_addblock(&block_);
            ogg_packet packet;
            while (vorbis_bitrate_flushpacket(&dsp_, &packet)) {
                ogg_stream_packetin(&stream_, &packet);
                ogg_page page;
                while (ogg_stream_pageout(&stream_, &page)) emit(page);
            }
        }
    }
    std::ofstream out_;
    vorbis_info info_{};
    vorbis_comment comment_{};
    vorbis_dsp_state dsp_{};
    vorbis_block block_{};
    ogg_stream_state stream_{};
};

class FlacWriter : public AudioWriter {
public:
    FlacWriter(const std::string& path, int rate) : encoder_(FLAC__stream_encoder_new()) {
#ifdef _WIN32
        std::FILE* file = nullptr;
#ifdef _MSC_VER
        if (_wfopen_s(&file, toPath(path).c_str(), L"w+b")) file = nullptr;
#else
        file = _wfopen(toPath(path).c_str(), L"w+b");  // XP's C library has no _wfopen_s
#endif
#else
        std::FILE* file = std::fopen(path.c_str(), "w+b");
#endif
        if (!encoder_ || !file) {
            if (file) std::fclose(file);
            close();
            throw std::runtime_error("Cannot write " + path);
        }
        FLAC__stream_encoder_set_channels(encoder_, 2);
        FLAC__stream_encoder_set_bits_per_sample(encoder_, 16);
        FLAC__stream_encoder_set_sample_rate(encoder_, uint32_t(rate));
        FLAC__stream_encoder_set_compression_level(encoder_, 5);
        FLAC__stream_encoder_set_streamable_subset(encoder_, false);  // allows rates above 96 kHz
        // The encoder owns the file from here and closes it.
        if (FLAC__stream_encoder_init_FILE(encoder_, file, nullptr, nullptr) != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
            close();
            throw std::runtime_error("FLAC cannot encode this sample rate");
        }
    }
    ~FlacWriter() override { close(); }
    void write(const float* stereo, int frames) override {
        samples_.resize(size_t(frames) * 2);
        for (int i = 0; i < frames * 2; ++i) samples_[i] = pcm(stereo[i]);
        if (!FLAC__stream_encoder_process_interleaved(encoder_, samples_.data(), uint32_t(frames)))
            throw std::runtime_error("Error while writing the file");
    }
    void finish() override {
        const bool ok = FLAC__stream_encoder_finish(encoder_);
        close();
        if (!ok) throw std::runtime_error("Error while writing the file");
    }

private:
    void close() {
        if (encoder_) FLAC__stream_encoder_delete(encoder_);
        encoder_ = nullptr;
    }
    FLAC__StreamEncoder* encoder_;
    std::vector<FLAC__int32> samples_;
};
#endif

#ifdef CW_MF
void check(HRESULT result, const char* what) {
    if (SUCCEEDED(result)) return;
    char text[96];
    std::snprintf(text, sizeof text, "Windows encoder: %s failed (0x%08lX)", what, static_cast<unsigned long>(result));
    throw std::runtime_error(text);
}

template <class T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
};

// COM and Media Foundation, for as long as a writer lives.
struct MfSession {
    bool com = false, mf = false;
    MfSession() {
        com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        mf = SUCCEEDED(MFStartup(MF_VERSION));
    }
    ~MfSession() {
        if (mf) MFShutdown();
        if (com) CoUninitialize();
    }
};

void audioType(IMFMediaType** type, const GUID& subtype, int rate) {
    check(MFCreateMediaType(type), "creating a media type");
    (*type)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    (*type)->SetGUID(MF_MT_SUBTYPE, subtype);
    (*type)->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    (*type)->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, UINT32(rate));
}

class MfWriter : public AudioWriter {
public:
    MfWriter(const std::string& path, int rate, bool mp3) : rate_(rate) {
        check(MFCreateSinkWriterFromURL(toPath(path).c_str(), nullptr, nullptr, &writer_), "creating the file");
        Com<IMFMediaType> out, in;
        audioType(&out, mp3 ? MFAudioFormat_MP3 : MFAudioFormat_AAC, rate);
        out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);  // 192 kbit/s
        if (!mp3) out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        check(writer_->AddStream(out.p, &stream_), "setting the output format");
        audioType(&in, MFAudioFormat_PCM, rate);
        in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, UINT32(rate) * 4);
        check(writer_->SetInputMediaType(stream_, in.p, nullptr), "setting the input format");
        check(writer_->BeginWriting(), "starting");
    }
    void write(const float* stereo, int frames) override {
        if (frames <= 0) return;
        const DWORD size = DWORD(frames) * 4;
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        check(MFCreateMemoryBuffer(size, &buffer), "allocating");
        BYTE* data = nullptr;
        check(buffer->Lock(&data, nullptr, nullptr), "allocating");
        auto* out = reinterpret_cast<int16_t*>(data);
        for (int i = 0; i < frames * 2; ++i) out[i] = pcm(stereo[i]);
        buffer->Unlock();
        buffer->SetCurrentLength(size);
        check(MFCreateSample(&sample), "allocating");
        sample->AddBuffer(buffer.p);
        const LONGLONG start = LONGLONG(written_) * 10000000 / rate_;  // 100 ns units
        written_ += uint64_t(frames);
        sample->SetSampleTime(start);
        sample->SetSampleDuration(LONGLONG(written_) * 10000000 / rate_ - start);
        check(writer_->WriteSample(stream_, sample.p), "encoding");
    }
    void finish() override { check(writer_->Finalize(), "finishing the file"); }

private:
    MfSession session_;  // declared first: destroyed after the writer
    Com<IMFSinkWriter> writer_;
    DWORD stream_ = 0;
    int rate_;
    uint64_t written_ = 0;
};

class MfVideoWriter : public VideoWriter {
public:
    MfVideoWriter(const std::string& path, int width, int height, int fps, int rate)
        : width_(width), height_(height), fps_(fps), rate_(rate) {
        check(MFCreateSinkWriterFromURL(toPath(path).c_str(), nullptr, nullptr, &writer_), "creating the file");
        Com<IMFMediaType> videoOut, videoIn, audioOut, audioIn;
        videoType(&videoOut, MFVideoFormat_H264);
        videoOut->SetUINT32(MF_MT_AVG_BITRATE, UINT32(width * height * (fps > 30 ? 6 : 4)));
        check(writer_->AddStream(videoOut.p, &video_), "setting the video format");
        videoType(&videoIn, MFVideoFormat_RGB32);
        videoIn->SetUINT32(MF_MT_DEFAULT_STRIDE, UINT32(width * 4));  // positive: top row first
        check(writer_->SetInputMediaType(video_, videoIn.p, nullptr), "setting the picture format");

        audioType(&audioOut, MFAudioFormat_AAC, rate);
        audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
        check(writer_->AddStream(audioOut.p, &sound_), "setting the audio format");
        audioType(&audioIn, MFAudioFormat_PCM, rate);
        audioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        audioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        audioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, UINT32(rate) * 4);
        check(writer_->SetInputMediaType(sound_, audioIn.p, nullptr), "setting the sound format");
        check(writer_->BeginWriting(), "starting");
    }
    void frame(const uint32_t* pixels) override {
        const LONGLONG start = LONGLONG(frames_) * 10000000 / fps_;
        ++frames_;
        send(video_, pixels, DWORD(width_) * DWORD(height_) * 4, start, LONGLONG(frames_) * 10000000 / fps_ - start);
    }
    void audio(const float* stereo, int frames) override {
        if (frames <= 0) return;
        pcm_.resize(size_t(frames) * 2);
        for (int i = 0; i < frames * 2; ++i) pcm_[i] = pcm(stereo[i]);
        const LONGLONG start = LONGLONG(samples_) * 10000000 / rate_;
        samples_ += uint64_t(frames);
        send(sound_, pcm_.data(), DWORD(frames) * 4, start, LONGLONG(samples_) * 10000000 / rate_ - start);
    }
    void finish() override { check(writer_->Finalize(), "finishing the file"); }

private:
    void videoType(IMFMediaType** type, const GUID& subtype) {
        check(MFCreateMediaType(type), "creating a media type");
        (*type)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        (*type)->SetGUID(MF_MT_SUBTYPE, subtype);
        (*type)->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(*type, MF_MT_FRAME_SIZE, UINT32(width_), UINT32(height_));
        MFSetAttributeRatio(*type, MF_MT_FRAME_RATE, UINT32(fps_), 1);
        MFSetAttributeRatio(*type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    }
    void send(DWORD stream, const void* bytes, DWORD size, LONGLONG start, LONGLONG length) {
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        check(MFCreateMemoryBuffer(size, &buffer), "allocating");
        BYTE* data = nullptr;
        check(buffer->Lock(&data, nullptr, nullptr), "allocating");
        std::memcpy(data, bytes, size);
        buffer->Unlock();
        buffer->SetCurrentLength(size);
        check(MFCreateSample(&sample), "allocating");
        sample->AddBuffer(buffer.p);
        sample->SetSampleTime(start);
        sample->SetSampleDuration(length);
        check(writer_->WriteSample(stream, sample.p), "encoding");
    }
    MfSession session_;
    Com<IMFSinkWriter> writer_;
    DWORD video_ = 0, sound_ = 0;
    int width_, height_, fps_, rate_;
    uint64_t frames_ = 0, samples_ = 0;
    std::vector<int16_t> pcm_;
};
#endif

}  // namespace

bool videoSupported() {
#ifdef CW_MF
    return true;
#else
    return false;
#endif
}

std::unique_ptr<VideoWriter> openVideo(const std::string& utf8Path, int width, int height, int fps, int audioRate) {
#ifdef CW_MF
    return std::make_unique<MfVideoWriter>(utf8Path, width, height, fps, audioRate);
#else
    (void)utf8Path; (void)width; (void)height; (void)fps; (void)audioRate;
    throw std::runtime_error("This build cannot export video");
#endif
}

const std::vector<AudioFormat>& exportFormats() {
    static const std::vector<AudioFormat> formats = {
        {"wav", "WAVE audio"},
#ifdef CW_MF
        {"mp3", "MP3 audio"},
        {"m4a", "AAC audio (MP4)"},
        {"aac", "AAC audio (raw)"},
#endif
#ifdef CW_XIPH
        {"ogg", "Ogg Vorbis audio"},
        {"flac", "FLAC lossless audio"},
#endif
    };
    return formats;
}

const AudioFormat* formatForPath(const std::string& utf8Path) {
    const auto dot = utf8Path.find_last_of("./\\");
    if (dot == std::string::npos || utf8Path[dot] != '.') return nullptr;
    std::string extension = utf8Path.substr(dot + 1);
    for (char& c : extension) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& f : exportFormats())
        if (extension == f.extension) return &f;
    return nullptr;
}

int exportRate(const AudioFormat& format, int preferred) {
    const std::string e = format.extension;
    if (e != "mp3" && e != "m4a" && e != "aac") return preferred;
    return preferred == 44100 ? 44100 : 48000;
}

std::unique_ptr<AudioWriter> openWriter(const AudioFormat& format, const std::string& utf8Path, int rate) {
    const std::string e = format.extension;
    if (e == "wav") return std::make_unique<WavWriter>(utf8Path, rate);
#ifdef CW_XIPH
    if (e == "ogg") return std::make_unique<OggWriter>(utf8Path, rate);
    if (e == "flac") return std::make_unique<FlacWriter>(utf8Path, rate);
#endif
#ifdef CW_MF
    if (e == "mp3" || e == "m4a" || e == "aac") return std::make_unique<MfWriter>(utf8Path, rate, e == "mp3");
#endif
    throw std::runtime_error("This build cannot write ." + e + " files");
}

}  // namespace cw
