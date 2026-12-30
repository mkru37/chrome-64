#include "audio/wav_decoder.h"

#include <cstring>
#include <fstream>

namespace chrome::audio {

namespace {

bool ChunkIdEquals(const char id[4], const char* tag) {
    return id[0] == tag[0] && id[1] == tag[1] && id[2] == tag[2] && id[3] == tag[3];
}

struct ParsedWavMeta {
    DiskWavFmtPcm fmt{};
    bool hasFmt = false;
    std::streamoff dataOffset = 0;
    uint32_t dataSize = 0;
    bool hasData = false;
};

bool ParseWavHeaders(std::ifstream& file, ParsedWavMeta& outMeta, std::string& outError) {
    DiskWavRiffHeader riff{};
    if (!file.read(reinterpret_cast<char*>(&riff), sizeof(riff))) {
        outError = "WAV file too small for RIFF header.";
        return false;
    }
    if (!ChunkIdEquals(riff.riff_id, "RIFF") || !ChunkIdEquals(riff.wave_id, "WAVE")) {
        outError = "Invalid WAV RIFF/WAVE signature.";
        return false;
    }

    while (file.good()) {
        DiskWavChunkHeader chunk{};
        if (!file.read(reinterpret_cast<char*>(&chunk), sizeof(chunk))) {
            break;
        }

        const std::streamoff payloadStart = file.tellg();
        if (ChunkIdEquals(chunk.chunk_id, "fmt ")) {
            if (chunk.chunk_size < sizeof(DiskWavFmtPcm)) {
                outError = "WAV fmt chunk smaller than 16 bytes.";
                return false;
            }
            if (!file.read(reinterpret_cast<char*>(&outMeta.fmt), sizeof(DiskWavFmtPcm))) {
                outError = "Unexpected EOF while reading WAV fmt chunk.";
                return false;
            }
            outMeta.hasFmt = true;
        } else if (ChunkIdEquals(chunk.chunk_id, "data")) {
            outMeta.dataOffset = payloadStart;
            outMeta.dataSize = chunk.chunk_size;
            outMeta.hasData = true;
        }

        // RIFF chunks are word-aligned (odd chunk_size gets 1 pad byte)
        const std::streamoff nextOffset = payloadStart +
                                          static_cast<std::streamoff>(chunk.chunk_size) +
                                          static_cast<std::streamoff>(chunk.chunk_size & 1u);
        file.clear();
        file.seekg(nextOffset, std::ios::beg);
        if (!file.good()) {
            break;
        }
        if (outMeta.hasFmt && outMeta.hasData) {
            break;
        }
    }

    if (!outMeta.hasFmt) {
        outError = "WAV file missing 'fmt ' chunk.";
        return false;
    }
    if (!outMeta.hasData) {
        outError = "WAV file missing 'data' chunk.";
        return false;
    }
    if (outMeta.fmt.audio_format != 1) {
        outError = "Unsupported WAV format (only PCM audio_format==1 is supported).";
        return false;
    }
    if (outMeta.fmt.num_channels == 0 || outMeta.fmt.num_channels > 2) {
        outError = "Unsupported WAV channel count.";
        return false;
    }
    if (outMeta.fmt.sample_rate == 0) {
        outError = "Invalid WAV sample rate (0).";
        return false;
    }
    if (outMeta.fmt.bits_per_sample != 8 && outMeta.fmt.bits_per_sample != 16) {
        outError = "Unsupported WAV bits_per_sample (only 8 and 16 supported).";
        return false;
    }

    return true;
}

} // namespace

bool DecodeWavFile(const std::filesystem::path& path,
                   RuntimeDecodedPcm& outPcm,
                   std::string& outError) {
    outPcm = RuntimeDecodedPcm{};

    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open WAV file: " + path.string();
        return false;
    }

    ParsedWavMeta meta{};
    if (!ParseWavHeaders(file, meta, outError)) {
        outError += " (" + path.string() + ")";
        return false;
    }

    file.clear();
    file.seekg(meta.dataOffset, std::ios::beg);

    outPcm.sample_rate = meta.fmt.sample_rate;
    outPcm.channels = meta.fmt.num_channels;
    outPcm.bits_per_sample = 16;

    if (meta.fmt.bits_per_sample == 16) {
        const size_t sampleCount = meta.dataSize / sizeof(int16_t);
        outPcm.samples.resize(sampleCount);
        if (sampleCount > 0) {
            file.read(reinterpret_cast<char*>(outPcm.samples.data()),
                      static_cast<std::streamsize>(sampleCount * sizeof(int16_t)));
            const std::streamsize bytesRead = file.gcount();
            const size_t actualSamples = static_cast<size_t>(bytesRead) / sizeof(int16_t);
            outPcm.samples.resize(actualSamples);
        }
    } else {
        // 8-bit unsigned PCM -> 16-bit signed PCM
        std::vector<uint8_t> raw(meta.dataSize);
        if (meta.dataSize > 0) {
            file.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(meta.dataSize));
            const std::streamsize bytesRead = file.gcount();
            raw.resize(static_cast<size_t>(bytesRead));
        }
        outPcm.samples.resize(raw.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            outPcm.samples[i] = static_cast<int16_t>((static_cast<int32_t>(raw[i]) - 128) << 8);
        }
    }

    const size_t totalFrames = outPcm.samples.size() / static_cast<size_t>(outPcm.channels);
    outPcm.duration_sec = static_cast<float>(static_cast<double>(totalFrames) /
                                             static_cast<double>(outPcm.sample_rate));
    return true;
}

bool ProbeWavInfo(const std::filesystem::path& path,
                  double& outDurationSec,
                  uint32_t& outSampleRate,
                  uint16_t& outChannels,
                  uint64_t& outTotalFrames,
                  std::string& outError) {
    outDurationSec = 0.0;
    outSampleRate = 0;
    outChannels = 0;
    outTotalFrames = 0;

    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        outError = "Cannot open WAV file: " + path.string();
        return false;
    }

    ParsedWavMeta meta{};
    if (!ParseWavHeaders(file, meta, outError)) {
        outError += " (" + path.string() + ")";
        return false;
    }

    const uint32_t bytesPerFrame = static_cast<uint32_t>(meta.fmt.num_channels) *
                                   static_cast<uint32_t>(meta.fmt.bits_per_sample / 8u);
    outSampleRate = meta.fmt.sample_rate;
    outChannels = meta.fmt.num_channels;
    outTotalFrames = (bytesPerFrame > 0) ? (meta.dataSize / bytesPerFrame) : 0;
    outDurationSec = static_cast<double>(outTotalFrames) / static_cast<double>(outSampleRate);
    return true;
}

} // namespace chrome::audio
