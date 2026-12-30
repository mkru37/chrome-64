#include "audio/ogg_decoder.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb/stb_vorbis.c"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace chrome::audio {

RuntimeOggStream::~RuntimeOggStream() {
    Close();
}

RuntimeOggStream::RuntimeOggStream(RuntimeOggStream&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      sampleRate_(std::exchange(other.sampleRate_, 0u)),
      channels_(std::exchange(other.channels_, 0u)),
      totalFrames_(std::exchange(other.totalFrames_, 0ull)),
      durationSec_(std::exchange(other.durationSec_, 0.0)) {}

RuntimeOggStream& RuntimeOggStream::operator=(RuntimeOggStream&& other) noexcept {
    if (this != &other) {
        Close();
        handle_ = std::exchange(other.handle_, nullptr);
        sampleRate_ = std::exchange(other.sampleRate_, 0u);
        channels_ = std::exchange(other.channels_, 0u);
        totalFrames_ = std::exchange(other.totalFrames_, 0ull);
        durationSec_ = std::exchange(other.durationSec_, 0.0);
    }
    return *this;
}

bool RuntimeOggStream::Open(const std::filesystem::path& path, std::string& outError) {
    Close();

    int error = VORBIS__no_error;
    const std::string pathStr = path.string();
    stb_vorbis* v = stb_vorbis_open_filename(pathStr.c_str(), &error, nullptr);
    if (v == nullptr) {
        outError = "stb_vorbis_open_filename failed (err=" + std::to_string(error) + "): " + pathStr;
        return false;
    }

    const stb_vorbis_info info = stb_vorbis_get_info(v);
    if (info.channels <= 0 || info.sample_rate == 0) {
        stb_vorbis_close(v);
        outError = "Invalid OGG stream info: " + pathStr;
        return false;
    }

    handle_ = v;
    sampleRate_ = info.sample_rate;
    channels_ = static_cast<uint16_t>(info.channels);
    totalFrames_ = static_cast<uint64_t>(stb_vorbis_stream_length_in_samples(v));
    durationSec_ = static_cast<double>(stb_vorbis_stream_length_in_seconds(v));
    if (durationSec_ <= 0.0 && totalFrames_ > 0 && sampleRate_ > 0) {
        durationSec_ = static_cast<double>(totalFrames_) / static_cast<double>(sampleRate_);
    }
    return true;
}

void RuntimeOggStream::Close() {
    if (handle_ != nullptr) {
        stb_vorbis_close(static_cast<stb_vorbis*>(handle_));
        handle_ = nullptr;
    }
    sampleRate_ = 0;
    channels_ = 0;
    totalFrames_ = 0;
    durationSec_ = 0.0;
}

int RuntimeOggStream::ReadInterleavedShort(int16_t* outBuffer, int maxShorts) {
    if (handle_ == nullptr || outBuffer == nullptr || maxShorts <= 0 || channels_ == 0) {
        return 0;
    }
    return stb_vorbis_get_samples_short_interleaved(
        static_cast<stb_vorbis*>(handle_),
        static_cast<int>(channels_),
        outBuffer,
        maxShorts);
}

bool RuntimeOggStream::SeekFrame(uint64_t frameIndex) {
    if (handle_ == nullptr) {
        return false;
    }
    const unsigned int clamped = static_cast<unsigned int>(
        std::min<uint64_t>(frameIndex, totalFrames_ > 0 ? totalFrames_ - 1 : 0));
    return stb_vorbis_seek(static_cast<stb_vorbis*>(handle_), clamped) != 0;
}

void RuntimeOggStream::Rewind() {
    if (handle_ != nullptr) {
        stb_vorbis_seek_start(static_cast<stb_vorbis*>(handle_));
    }
}

uint64_t RuntimeOggStream::TellFrame() const {
    if (handle_ == nullptr) {
        return 0;
    }
    const int offset = stb_vorbis_get_sample_offset(static_cast<stb_vorbis*>(handle_));
    return offset > 0 ? static_cast<uint64_t>(offset) : 0ull;
}

bool DecodeOggFile(const std::filesystem::path& path,
                   RuntimeDecodedPcm& outPcm,
                   std::string& outError) {
    outPcm = RuntimeDecodedPcm{};

    int channels = 0;
    int sampleRate = 0;
    short* output = nullptr;
    const std::string pathStr = path.string();
    const int frames = stb_vorbis_decode_filename(pathStr.c_str(), &channels, &sampleRate, &output);
    if (frames < 0 || output == nullptr || channels <= 0 || sampleRate <= 0) {
        if (output != nullptr) {
            std::free(output);
        }
        outError = "stb_vorbis_decode_filename failed: " + pathStr;
        return false;
    }

    outPcm.sample_rate = static_cast<uint32_t>(sampleRate);
    outPcm.channels = static_cast<uint16_t>(channels);
    outPcm.bits_per_sample = 16;
    const size_t totalSamples = static_cast<size_t>(frames) * static_cast<size_t>(channels);
    outPcm.samples.assign(output, output + totalSamples);
    std::free(output);

    outPcm.duration_sec = static_cast<float>(static_cast<double>(frames) /
                                             static_cast<double>(sampleRate));
    return true;
}

bool ProbeOggInfo(const std::filesystem::path& path,
                  double& outDurationSec,
                  uint32_t& outSampleRate,
                  uint16_t& outChannels,
                  uint64_t& outTotalFrames,
                  std::string& outError) {
    RuntimeOggStream stream;
    if (!stream.Open(path, outError)) {
        outDurationSec = 0.0;
        outSampleRate = 0;
        outChannels = 0;
        outTotalFrames = 0;
        return false;
    }
    outDurationSec = stream.DurationSec();
    outSampleRate = stream.SampleRate();
    outChannels = stream.Channels();
    outTotalFrames = stream.TotalFrames();
    return true;
}

} // namespace chrome::audio
