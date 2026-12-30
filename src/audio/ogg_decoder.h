#pragma once

#include "audio/wav_decoder.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace chrome::audio {

// Streaming Ogg Vorbis decoder backed by stb_vorbis (64-bit native replacement for ogg/vorbis/vorbisfile.dll)
class RuntimeOggStream {
public:
    RuntimeOggStream() = default;
    ~RuntimeOggStream();

    RuntimeOggStream(const RuntimeOggStream&) = delete;
    RuntimeOggStream& operator=(const RuntimeOggStream&) = delete;

    RuntimeOggStream(RuntimeOggStream&& other) noexcept;
    RuntimeOggStream& operator=(RuntimeOggStream&& other) noexcept;

    bool Open(const std::filesystem::path& path, std::string& outError);
    void Close();

    // Reads up to maxSamples (interleaved int16_t count, i.e., frames * channels).
    // Returns the number of frames per channel actually decoded (0 on EOF).
    int ReadInterleavedShort(int16_t* outBuffer, int maxShorts);

    bool SeekFrame(uint64_t frameIndex);
    void Rewind();
    uint64_t TellFrame() const;

    bool IsOpen() const { return handle_ != nullptr; }
    uint32_t SampleRate() const { return sampleRate_; }
    uint16_t Channels() const { return channels_; }
    uint64_t TotalFrames() const { return totalFrames_; }
    double DurationSec() const { return durationSec_; }

private:
    void* handle_ = nullptr; // stb_vorbis*
    uint32_t sampleRate_ = 0;
    uint16_t channels_ = 0;
    uint64_t totalFrames_ = 0;
    double durationSec_ = 0.0;
};

// Decodes an entire OGG file into interleaved S16LE PCM (for cached one-shot SFX).
bool DecodeOggFile(const std::filesystem::path& path,
                   RuntimeDecodedPcm& outPcm,
                   std::string& outError);

// Opens an OGG file briefly to query its sample rate, channel count, frame count, and duration.
bool ProbeOggInfo(const std::filesystem::path& path,
                  double& outDurationSec,
                  uint32_t& outSampleRate,
                  uint16_t& outChannels,
                  uint64_t& outTotalFrames,
                  std::string& outError);

} // namespace chrome::audio
