#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace chrome::audio {
class RuntimeAudioEngine;
}

namespace chrome::video {

// Matches Sprite._MOVIE_MODE_FITTOSPRITE (0) and Sprite._MOVIE_MODE_CENTER (1)
enum class MovieDisplayMode : int32_t {
    FitToSprite = 0,
    Center = 1,
};

struct MovieDisplayRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

struct RuntimeVideoFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t pts_us = 0;
    std::vector<uint8_t> rgba; // width * height * 4 (RGBA8, top-down)
};

// Computes aspect-preserving destination rect inside viewport (letterbox/pillarbox for FitToSprite, 1:1 for Center).
MovieDisplayRect ComputeMovieDisplayRect(uint32_t videoWidth,
                                         uint32_t videoHeight,
                                         float viewportWidth,
                                         float viewportHeight,
                                         MovieDisplayMode mode);

// Native x64 AVI/video decoder built on Windows Media Foundation (IMFSourceReader).
// Replaces 32-bit Video for Windows (CAVIDecoder / CStreamingSoundFromAVI).
class RuntimeVideoPlayer {
public:
    RuntimeVideoPlayer();
    ~RuntimeVideoPlayer();

    RuntimeVideoPlayer(const RuntimeVideoPlayer&) = delete;
    RuntimeVideoPlayer& operator=(const RuntimeVideoPlayer&) = delete;

    bool Open(const std::filesystem::path& path,
              audio::RuntimeAudioEngine* audio,
              std::string& outError);
    void Close();

    // Advances playback by dtSeconds.
    // Returns true if a new video frame was decoded into outFrame.
    bool Update(double dtSeconds, RuntimeVideoFrame& outFrame, bool& outFinished);

    bool IsOpen() const;
    bool IsPlaying() const;
    bool IsFinished() const;
    uint32_t Width() const;
    uint32_t Height() const;
    double Fps() const;
    bool HasAudio() const;
    uint32_t AudioSampleRate() const;
    uint16_t AudioChannels() const;
    uint64_t DecodedVideoFrames() const;
    uint64_t DecodedAudioSamples() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chrome::video
