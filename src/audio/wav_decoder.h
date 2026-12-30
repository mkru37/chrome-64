#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::audio {

#pragma pack(push, 1)
struct DiskWavRiffHeader {
    char riff_id[4];          // "RIFF"
    uint32_t file_size_minus8;
    char wave_id[4];          // "WAVE"
};
static_assert(sizeof(DiskWavRiffHeader) == 0x0C);

struct DiskWavChunkHeader {
    char chunk_id[4];         // "fmt ", "data", "fact", "LIST", ...
    uint32_t chunk_size;
};
static_assert(sizeof(DiskWavChunkHeader) == 0x08);

struct DiskWavFmtPcm {
    uint16_t audio_format;    // 1 = PCM
    uint16_t num_channels;    // 1 = mono, 2 = stereo
    uint32_t sample_rate;     // e.g. 22050, 44100
    uint32_t byte_rate;       // sample_rate * num_channels * bits_per_sample / 8
    uint16_t block_align;     // num_channels * bits_per_sample / 8
    uint16_t bits_per_sample; // 8 or 16
};
static_assert(sizeof(DiskWavFmtPcm) == 0x10);
#pragma pack(pop)

struct RuntimeDecodedPcm {
    uint32_t sample_rate = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 16;
    std::vector<int16_t> samples; // Interleaved S16LE PCM samples
    float duration_sec = 0.0f;
};

// Decodes a RIFF WAVE PCM file (8-bit or 16-bit) into S16LE samples.
bool DecodeWavFile(const std::filesystem::path& path,
                   RuntimeDecodedPcm& outPcm,
                   std::string& outError);

// Reads WAV headers without decoding all samples to obtain duration & format.
bool ProbeWavInfo(const std::filesystem::path& path,
                  double& outDurationSec,
                  uint32_t& outSampleRate,
                  uint16_t& outChannels,
                  uint64_t& outTotalFrames,
                  std::string& outError);

} // namespace chrome::audio
