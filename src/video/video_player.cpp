#include "video/video_player.h"

#include "audio/audio_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#endif

namespace chrome::video {

MovieDisplayRect ComputeMovieDisplayRect(uint32_t videoWidth,
                                         uint32_t videoHeight,
                                         float viewportWidth,
                                         float viewportHeight,
                                         MovieDisplayMode mode) {
    MovieDisplayRect r{};
    if (videoWidth == 0 || videoHeight == 0 || viewportWidth <= 0.0f || viewportHeight <= 0.0f) {
        r.x1 = viewportWidth;
        r.y1 = viewportHeight;
        return r;
    }

    const float vw = static_cast<float>(videoWidth);
    const float vh = static_cast<float>(videoHeight);

    if (mode == MovieDisplayMode::Center) {
        const float cx = viewportWidth * 0.5f;
        const float cy = viewportHeight * 0.5f;
        r.x0 = cx - vw * 0.5f;
        r.y0 = cy - vh * 0.5f;
        r.x1 = cx + vw * 0.5f;
        r.y1 = cy + vh * 0.5f;
        return r;
    }

    // FitToSprite: aspect-preserving letterbox/pillarbox so nothing is cropped on 16:9 or 4:3
    const float scaleX = viewportWidth / vw;
    const float scaleY = viewportHeight / vh;
    const float scale = std::min(scaleX, scaleY);
    const float dstW = vw * scale;
    const float dstH = vh * scale;
    r.x0 = (viewportWidth - dstW) * 0.5f;
    r.y0 = (viewportHeight - dstH) * 0.5f;
    r.x1 = r.x0 + dstW;
    r.y1 = r.y0 + dstH;
    return r;
}

#ifdef _WIN32
namespace {

std::atomic<int> g_mfRefCount{0};

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T** Put() {
        Reset();
        return &ptr_;
    }
    T* Get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

    void Reset() {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

void AcquireMediaFoundation(bool& outComInit, bool& outMfInit) {
    outComInit = false;
    outMfInit = false;
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(comHr)) {
        outComInit = true;
    }
    if (g_mfRefCount.fetch_add(1) == 0) {
        if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            outMfInit = true;
        } else {
            g_mfRefCount.fetch_sub(1);
        }
    } else {
        outMfInit = true;
    }
}

void ReleaseMediaFoundation(bool& comInit, bool& mfInit) {
    if (mfInit) {
        mfInit = false;
        if (g_mfRefCount.fetch_sub(1) == 1) {
            MFShutdown();
        }
    }
    if (comInit) {
        comInit = false;
        CoUninitialize();
    }
}

} // namespace
#endif

struct RuntimeVideoPlayer::Impl {
#ifdef _WIN32
    ComPtr<IMFSourceReader> reader;
    bool comInit = false;
    bool mfInit = false;
    int32_t defaultStride = 0;
#endif
    audio::RuntimeAudioEngine* audioEngine = nullptr;
    int32_t audioStreamId = 0;

    bool isOpen = false;
    bool isFinished = false;
    bool videoEof = false;
    bool audioEof = true;
    bool hasAudio = false;

    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 30.0;
    uint32_t audioSampleRate = 0;
    uint16_t audioChannels = 0;

    double elapsedSec = 0.0;
    bool hasPendingFrame = false;
    RuntimeVideoFrame pendingFrame{};

    uint64_t decodedVideoFrames = 0;
    uint64_t decodedAudioSamples = 0;

    void ReleaseAudio() {
        if (audioEngine != nullptr && audioStreamId != 0) {
            audioEngine->DestroyExternalPcmStream(audioStreamId);
        }
        audioStreamId = 0;
        audioEngine = nullptr;
    }

#ifdef _WIN32
    bool DecodeNextVideoFrame(RuntimeVideoFrame& outFrame) {
        if (!reader || videoEof) {
            return false;
        }

        while (true) {
            DWORD streamIndex = 0;
            DWORD flags = 0;
            LONGLONG timestamp100ns = 0;
            ComPtr<IMFSample> sample;

            const HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                0,
                &streamIndex,
                &flags,
                &timestamp100ns,
                sample.Put());

            if (FAILED(hr)) {
                videoEof = true;
                return false;
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                videoEof = true;
                return false;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                ComPtr<IMFMediaType> curType;
                if (SUCCEEDED(reader->GetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), curType.Put()))) {
                    UINT32 w = 0;
                    UINT32 h = 0;
                    if (SUCCEEDED(MFGetAttributeSize(curType.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
                        width = w;
                        height = h;
                    }
                    UINT32 strideVal = 0;
                    if (SUCCEEDED(curType->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideVal))) {
                        defaultStride = static_cast<int32_t>(strideVal);
                    } else {
                        defaultStride = static_cast<int32_t>(width * 4u);
                    }
                }
            }
            if (!sample) {
                continue;
            }

            ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.Put())) || !buffer) {
                continue;
            }

            BYTE* rawData = nullptr;
            DWORD maxLen = 0;
            DWORD curLen = 0;
            if (FAILED(buffer->Lock(&rawData, &maxLen, &curLen)) || rawData == nullptr) {
                continue;
            }

            outFrame.width = width;
            outFrame.height = height;
            outFrame.pts_us = (timestamp100ns > 0) ? static_cast<uint64_t>(timestamp100ns / 10) : 0;
            outFrame.rgba.resize(static_cast<size_t>(width) * height * 4u);

            const int32_t srcStride = (defaultStride != 0) ? defaultStride : static_cast<int32_t>(width * 4u);
            const bool bottomUp = (srcStride < 0);
            const size_t absStride = static_cast<size_t>(bottomUp ? -srcStride : srcStride);
            const size_t rowBytes = static_cast<size_t>(width) * 4u;

            if (absStride >= rowBytes && curLen >= absStride * height) {
                for (uint32_t y = 0; y < height; ++y) {
                    const uint32_t srcY = bottomUp ? (height - 1u - y) : y;
                    const uint8_t* srcRow = rawData + static_cast<size_t>(srcY) * absStride;
                    uint8_t* dstRow = outFrame.rgba.data() + static_cast<size_t>(y) * rowBytes;
                    // MFVideoFormat_RGB32 is B8G8R8X8 in memory -> convert to R8G8B8A8 (A=255)
                    for (uint32_t x = 0; x < width; ++x) {
                        dstRow[x * 4u + 0u] = srcRow[x * 4u + 2u]; // R
                        dstRow[x * 4u + 1u] = srcRow[x * 4u + 1u]; // G
                        dstRow[x * 4u + 2u] = srcRow[x * 4u + 0u]; // B
                        dstRow[x * 4u + 3u] = 255u;                // A
                    }
                }
            }

            buffer->Unlock();
            ++decodedVideoFrames;
            return true;
        }
    }

    void PumpAudioToTargetTime(double targetSec) {
        if (!reader || !hasAudio || audioEof) {
            return;
        }

        const LONGLONG target100ns = static_cast<LONGLONG>((targetSec + 0.25) * 10000000.0);
        int safetyGuard = 0;
        while (!audioEof && safetyGuard < 32) {
            ++safetyGuard;
            DWORD streamIndex = 0;
            DWORD flags = 0;
            LONGLONG timestamp100ns = 0;
            ComPtr<IMFSample> sample;

            const HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                0,
                &streamIndex,
                &flags,
                &timestamp100ns,
                sample.Put());

            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                audioEof = true;
                break;
            }
            if (!sample) {
                continue;
            }

            ComPtr<IMFMediaBuffer> buffer;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(buffer.Put())) && buffer) {
                BYTE* rawData = nullptr;
                DWORD maxLen = 0;
                DWORD curLen = 0;
                if (SUCCEEDED(buffer->Lock(&rawData, &maxLen, &curLen)) && rawData != nullptr && curLen >= 2) {
                    const size_t sampleCount = static_cast<size_t>(curLen) / sizeof(int16_t);
                    decodedAudioSamples += sampleCount;
                    if (audioEngine != nullptr && audioStreamId != 0) {
                        audioEngine->PushExternalPcmS16(audioStreamId,
                                                        reinterpret_cast<const int16_t*>(rawData),
                                                        sampleCount);
                    }
                    buffer->Unlock();
                }
            }

            if (timestamp100ns >= target100ns) {
                break;
            }
        }
    }
#endif
};

RuntimeVideoPlayer::RuntimeVideoPlayer()
    : impl_(std::make_unique<Impl>()) {}

RuntimeVideoPlayer::~RuntimeVideoPlayer() {
    Close();
}

bool RuntimeVideoPlayer::Open(const std::filesystem::path& path,
                              audio::RuntimeAudioEngine* audio,
                              std::string& outError) {
    Close();
    outError.clear();

    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec)) {
        outError = "Video file not found: " + path.string();
        return false;
    }

#ifdef _WIN32
    AcquireMediaFoundation(impl_->comInit, impl_->mfInit);
    if (!impl_->mfInit) {
        outError = "Failed to initialize Windows Media Foundation (MFStartup)";
        Close();
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(MFCreateAttributes(attrs.Put(), 2))) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    const std::wstring wpath = path.wstring();
    HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), attrs.Get(), impl_->reader.Put());
    if (FAILED(hr) || !impl_->reader) {
        outError = "MFCreateSourceReaderFromURL failed for: " + path.string();
        Close();
        return false;
    }

    // Configure video stream -> MFVideoFormat_RGB32
    ComPtr<IMFMediaType> desiredVideoType;
    hr = MFCreateMediaType(desiredVideoType.Put());
    if (FAILED(hr)) {
        outError = "MFCreateMediaType failed for video";
        Close();
        return false;
    }
    desiredVideoType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    desiredVideoType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = impl_->reader->SetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
        nullptr,
        desiredVideoType.Get());
    if (FAILED(hr)) {
        outError = "Failed to configure video stream to RGB32 for: " + path.string();
        Close();
        return false;
    }

    ComPtr<IMFMediaType> actualVideoType;
    hr = impl_->reader->GetCurrentMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
        actualVideoType.Put());
    if (FAILED(hr) || !actualVideoType) {
        outError = "Failed to query actual video media type";
        Close();
        return false;
    }

    UINT32 w = 0;
    UINT32 h = 0;
    if (FAILED(MFGetAttributeSize(actualVideoType.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0) {
        outError = "Invalid video frame size";
        Close();
        return false;
    }
    impl_->width = w;
    impl_->height = h;

    UINT32 strideVal = 0;
    if (SUCCEEDED(actualVideoType->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideVal))) {
        impl_->defaultStride = static_cast<int32_t>(strideVal);
    } else {
        LONG computedStride = 0;
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, w, &computedStride))) {
            impl_->defaultStride = static_cast<int32_t>(computedStride);
        } else {
            impl_->defaultStride = static_cast<int32_t>(w * 4u);
        }
    }

    UINT32 fpsNum = 30;
    UINT32 fpsDen = 1;
    if (SUCCEEDED(MFGetAttributeRatio(actualVideoType.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen)) &&
        fpsNum > 0 && fpsDen > 0) {
        impl_->fps = static_cast<double>(fpsNum) / static_cast<double>(fpsDen);
    } else {
        impl_->fps = 30.0;
    }

    // Configure optional audio stream -> 16-bit PCM
    ComPtr<IMFMediaType> desiredAudioType;
    if (SUCCEEDED(MFCreateMediaType(desiredAudioType.Put()))) {
        desiredAudioType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        desiredAudioType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        desiredAudioType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);

        if (SUCCEEDED(impl_->reader->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                nullptr,
                desiredAudioType.Get()))) {
            ComPtr<IMFMediaType> actualAudioType;
            if (SUCCEEDED(impl_->reader->GetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                    actualAudioType.Put())) &&
                actualAudioType) {
                UINT32 sampleRate = 0;
                UINT32 channels = 0;
                if (SUCCEEDED(actualAudioType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate)) &&
                    SUCCEEDED(actualAudioType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels)) &&
                    sampleRate > 0 && channels > 0) {
                    impl_->hasAudio = true;
                    impl_->audioEof = false;
                    impl_->audioSampleRate = sampleRate;
                    impl_->audioChannels = static_cast<uint16_t>(channels);
                    if (audio != nullptr && audio->IsInitialized()) {
                        impl_->audioEngine = audio;
                        impl_->audioStreamId = audio->CreateExternalPcmStream(sampleRate, impl_->audioChannels, 1.0f);
                    }
                }
            }
        }
    }

    impl_->isOpen = true;
    impl_->isFinished = false;
    impl_->videoEof = false;
    impl_->elapsedSec = 0.0;
    impl_->hasPendingFrame = false;
    impl_->decodedVideoFrames = 0;
    impl_->decodedAudioSamples = 0;
    return true;
#else
    (void)audio;
    outError = "RuntimeVideoPlayer requires Windows Media Foundation on Windows x64";
    return false;
#endif
}

void RuntimeVideoPlayer::Close() {
    if (!impl_) {
        return;
    }
    impl_->ReleaseAudio();
#ifdef _WIN32
    impl_->reader.Reset();
    ReleaseMediaFoundation(impl_->comInit, impl_->mfInit);
    impl_->defaultStride = 0;
#endif
    impl_->isOpen = false;
    impl_->isFinished = false;
    impl_->videoEof = false;
    impl_->audioEof = true;
    impl_->hasAudio = false;
    impl_->width = 0;
    impl_->height = 0;
    impl_->fps = 30.0;
    impl_->audioSampleRate = 0;
    impl_->audioChannels = 0;
    impl_->elapsedSec = 0.0;
    impl_->hasPendingFrame = false;
    impl_->pendingFrame = RuntimeVideoFrame{};
    impl_->decodedVideoFrames = 0;
    impl_->decodedAudioSamples = 0;
}

bool RuntimeVideoPlayer::Update(double dtSeconds, RuntimeVideoFrame& outFrame, bool& outFinished) {
    outFinished = impl_->isFinished;
    if (!impl_->isOpen || impl_->isFinished) {
        return false;
    }

    if (dtSeconds > 0.0) {
        impl_->elapsedSec += dtSeconds;
    }

#ifdef _WIN32
    impl_->PumpAudioToTargetTime(impl_->elapsedSec);

    const uint64_t targetUs = static_cast<uint64_t>(impl_->elapsedSec * 1000000.0);
    bool producedNewFrame = false;

    // Decode frames until pendingFrame is in the future relative to targetUs
    while (true) {
        if (!impl_->hasPendingFrame) {
            if (!impl_->DecodeNextVideoFrame(impl_->pendingFrame)) {
                // No more video frames available -> finish playback
                impl_->isFinished = true;
                outFinished = true;
                break;
            }
            impl_->hasPendingFrame = true;
        }

        // Present pending frame if its PTS <= targetUs (or if it's the very first frame)
        if (impl_->pendingFrame.pts_us <= targetUs || impl_->decodedVideoFrames == 1) {
            outFrame = std::move(impl_->pendingFrame);
            impl_->hasPendingFrame = false;
            producedNewFrame = true;
            // If we're caught up with frame duration, don't spin too far ahead
            const double frameDurationUs = (impl_->fps > 1.0) ? (1000000.0 / impl_->fps) : 33333.0;
            if (static_cast<double>(outFrame.pts_us) + frameDurationUs > static_cast<double>(targetUs)) {
                break;
            }
        } else {
            break;
        }
    }

    return producedNewFrame;
#else
    impl_->isFinished = true;
    outFinished = true;
    return false;
#endif
}

bool RuntimeVideoPlayer::IsOpen() const { return impl_->isOpen; }
bool RuntimeVideoPlayer::IsPlaying() const { return impl_->isOpen && !impl_->isFinished; }
bool RuntimeVideoPlayer::IsFinished() const { return impl_->isFinished; }
uint32_t RuntimeVideoPlayer::Width() const { return impl_->width; }
uint32_t RuntimeVideoPlayer::Height() const { return impl_->height; }
double RuntimeVideoPlayer::Fps() const { return impl_->fps; }
bool RuntimeVideoPlayer::HasAudio() const { return impl_->hasAudio; }
uint32_t RuntimeVideoPlayer::AudioSampleRate() const { return impl_->audioSampleRate; }
uint16_t RuntimeVideoPlayer::AudioChannels() const { return impl_->audioChannels; }
uint64_t RuntimeVideoPlayer::DecodedVideoFrames() const { return impl_->decodedVideoFrames; }
uint64_t RuntimeVideoPlayer::DecodedAudioSamples() const { return impl_->decodedAudioSamples; }

} // namespace chrome::video
