#include "audio/audio_engine.h"

#include "core/diagnostics.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace chrome::audio {

namespace {

std::atomic<int> g_sdlAudioRefCount{0};

std::string ToLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string CleanRelativeAudioPath(std::string_view rawPath) {
    // Trim whitespace
    size_t start = 0;
    size_t end = rawPath.size();
    while (start < end && std::isspace(static_cast<unsigned char>(rawPath[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(rawPath[end - 1]))) --end;

    std::string s(rawPath.substr(start, end - start));
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    // Strip leading ./ or / (matches FUN_101c2470)
    while (!s.empty() && (s[0] == '.' || s[0] == '/')) {
        if (s[0] == '.' && s.size() >= 2 && s[1] == '/') {
            s.erase(0, 2);
        } else if (s[0] == '/') {
            s.erase(0, 1);
        } else {
            break;
        }
    }
    return s;
}

bool HasExtension(const std::string& pathLower, std::string_view extLower) {
    return pathLower.size() >= extLower.size() &&
           pathLower.compare(pathLower.size() - extLower.size(), extLower.size(), extLower) == 0;
}

std::string ReplaceExtension(const std::string& path, std::string_view newExt) {
    const size_t dotPos = path.find_last_of('.');
    const size_t slashPos = path.find_last_of('/');
    if (dotPos != std::string::npos && (slashPos == std::string::npos || dotPos > slashPos)) {
        return path.substr(0, dotPos) + std::string(newExt);
    }
    return path + std::string(newExt);
}

std::string ExtractFilenameOnly(const std::string& path) {
    const size_t slashPos = path.find_last_of('/');
    if (slashPos != std::string::npos) {
        return path.substr(slashPos + 1);
    }
    return path;
}

constexpr size_t kDecodeChunkFrames = 4096;
constexpr int kTargetQueuedMs = 500;
constexpr int kWorld3DTargetQueuedMs = 60;
constexpr size_t kMax3DVoices = 48;
constexpr float kPiF = 3.14159265358979323846f;

void NormalizeVec3(float v[3], float fbX, float fbY, float fbZ) {
    const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (lenSq > 1e-10f) {
        const float inv = 1.0f / std::sqrt(lenSq);
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    } else {
        v[0] = fbX;
        v[1] = fbY;
        v[2] = fbZ;
    }
}

} // namespace

RuntimeAudioEngine::~RuntimeAudioEngine() {
    Shutdown();
}

float RuntimeAudioEngine::ComputePerceptualGain(float linear01) {
    // SRC: ChromeEngine2.c:229706-229720 (FUN_101c1580),
    //      Original/ChromeEngine2.dll:0x101bd340-0x101bd384 (dB100 = max(-10000, int(1000.0 * ln(vol))))
    if (linear01 <= 0.0f) {
        return 0.0f;
    }
    if (linear01 >= 1.0f) {
        return 1.0f;
    }
    const int dB100 = static_cast<int>(1000.0 * std::log(static_cast<double>(linear01)));
    if (dB100 <= -10000) {
        return 0.0f;
    }
    return static_cast<float>(std::pow(10.0, static_cast<double>(dB100) / 2000.0));
}

bool RuntimeAudioEngine::Initialize(const std::filesystem::path& gameDir,
                                    const script::RuntimeAudioSettings& settings,
                                    std::string& outError) {
    Shutdown();

    gameDir_ = gameDir;
    settings_ = settings;

    if (g_sdlAudioRefCount.fetch_add(1) == 0) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            g_sdlAudioRefCount.fetch_sub(1);
            std::fprintf(stderr, "[Audio] Warning: SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s (running headless/silent)\n",
                         SDL_GetError());
            sdlAudioInitialized_ = false;
        } else {
            sdlAudioInitialized_ = true;
        }
    } else {
        sdlAudioInitialized_ = true;
    }

    mixSampleRate_ = (settings_.mix_frequency > 0) ? static_cast<uint32_t>(settings_.mix_frequency) : 44100u;

    if (sdlAudioInitialized_) {
        SDL_AudioSpec desired{};
        desired.format = SDL_AUDIO_S16;
        desired.channels = 2;
        desired.freq = static_cast<int>(mixSampleRate_);

        audioDeviceId_ = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired);
        if (audioDeviceId_ == 0) {
            std::fprintf(stderr, "[Audio] Warning: SDL_OpenAudioDevice failed: %s (running silent)\n",
                         SDL_GetError());
        } else {
            SDL_ResumeAudioDevice(audioDeviceId_);

            // Dedicated stereo float32 master bus for real-time 3D spatial mixing (RE-020)
            SDL_AudioSpec mixSpec{};
            mixSpec.format = SDL_AUDIO_F32;
            mixSpec.channels = 2;
            mixSpec.freq = static_cast<int>(mixSampleRate_);
            SDL_AudioStream* mixStream = SDL_CreateAudioStream(&mixSpec, nullptr);
            if (mixStream != nullptr) {
                if (SDL_BindAudioStream(audioDeviceId_, mixStream)) {
                    world3dStream_ = mixStream;
                } else {
                    SDL_DestroyAudioStream(mixStream);
                }
            }
        }
    }

    // Load Data/Music.scr if present
    std::error_code ec;
    const std::filesystem::path musicScr = gameDir_ / "Data" / "Music.scr";
    if (std::filesystem::exists(musicScr, ec)) {
        std::string musicErr;
        if (!musicTable_.LoadFromFile(musicScr, musicErr)) {
            std::fprintf(stderr, "[Audio] Warning: could not load Data/Music.scr: %s\n", musicErr.c_str());
        }
    }

    // Load Data/Sounds/sounds.ini if present (RE-020)
    const std::filesystem::path soundsIni = gameDir_ / "Data" / "Sounds" / "sounds.ini";
    if (std::filesystem::exists(soundsIni, ec)) {
        std::string tplErr;
        if (!soundTemplates_.LoadFromFile(soundsIni, tplErr)) {
            std::fprintf(stderr, "[Audio] Warning: could not load Data/Sounds/sounds.ini: %s\n", tplErr.c_str());
        }
    }

    decodeScratch_.resize(kDecodeChunkFrames * 2);
    mix3dScratch_.reserve(4096 * 2);
    initialized_ = true;
    outError.clear();
    return true;
}

void RuntimeAudioEngine::Shutdown() {
    for (auto& slot : streams_) {
        DestroyStreamSlot(slot);
    }
    streams_.clear();

    for (auto& shot : oneShots_) {
        if (shot.sdl_stream != nullptr) {
            SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(shot.sdl_stream));
            shot.sdl_stream = nullptr;
        }
    }
    oneShots_.clear();
    for (auto& ext : externalPcmStreams_) {
        if (ext.sdl_stream != nullptr) {
            SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(ext.sdl_stream));
            ext.sdl_stream = nullptr;
        }
    }
    externalPcmStreams_.clear();
    voices3d_.clear();
    if (world3dStream_ != nullptr) {
        SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(world3dStream_));
        world3dStream_ = nullptr;
    }
    pcmCache_.clear();
    musicTable_.Clear();
    soundTemplates_.Clear();
    world3dPaused_ = false;
    activeMusicWaveId_ = 0;

    if (audioDeviceId_ != 0) {
        SDL_CloseAudioDevice(audioDeviceId_);
        audioDeviceId_ = 0;
    }

    if (sdlAudioInitialized_) {
        sdlAudioInitialized_ = false;
        if (g_sdlAudioRefCount.fetch_sub(1) == 1) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    initialized_ = false;
}

bool RuntimeAudioEngine::IsAudioEnabled() const {
    if (muted_) return false;
    if (EqualsIgnoreCase(settings_.api, "NoSound")) return false;
    return true;
}

float RuntimeAudioEngine::ComputeSlotGain(const RuntimeAudioStreamSlot& slot) const {
    if (!IsAudioEnabled() || slot.paused) {
        return 0.0f;
    }
    // SRC: ChromeEngine2.c:230349 (FUN_101c2140 CSoundMixer::SetWaveVolume +0x08),
    //      Original/ChromeEngine2.dll:0x101c340a, 0x101c44fa (CStreamingSoundDS3D multiplies waveVolume * streamVol)
    int32_t sliderVol = 10;
    if (slot.channel == RuntimeWaveChannel::Music) {
        sliderVol = std::clamp(settings_.cd_volume, 0, 10);
    } else if (slot.channel == RuntimeWaveChannel::Wave) {
        sliderVol = std::clamp(settings_.wave_volume, 0, 10);
    } else {
        sliderVol = std::clamp(settings_.fx_volume, 0, 10);
    }
    const float channelLinear = static_cast<float>(sliderVol) * 0.1f;
    const float combined = channelLinear * std::clamp(slot.base_volume, 0.0f, 1.0f) *
                           std::clamp(slot.fade_volume, 0.0f, 1.0f);
    return ComputePerceptualGain(combined);
}

float RuntimeAudioEngine::ComputeSfxGain(float perSoundVolume) const {
    if (!IsAudioEnabled()) {
        return 0.0f;
    }
    const float fxLinear = static_cast<float>(std::clamp(settings_.fx_volume, 0, 10)) * 0.1f;
    return ComputePerceptualGain(fxLinear * std::clamp(perSoundVolume, 0.0f, 1.0f));
}

void RuntimeAudioEngine::RefreshAllStreamGains() {
    for (auto& slot : streams_) {
        if (slot.sdl_stream != nullptr) {
            SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(slot.sdl_stream), ComputeSlotGain(slot));
        }
    }
    for (auto& shot : oneShots_) {
        if (shot.sdl_stream != nullptr) {
            SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(shot.sdl_stream), ComputeSfxGain(shot.base_volume));
        }
    }
    for (auto& ext : externalPcmStreams_) {
        if (ext.sdl_stream != nullptr) {
            SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(ext.sdl_stream), ComputeSfxGain(ext.base_volume));
        }
    }
    UpdateAll3DVoiceSpatialParams();
}

std::filesystem::path RuntimeAudioEngine::ResolveAudioPath(std::string_view rawPath,
                                                           bool allowDefaultFallback) const {
    const std::string cleaned = CleanRelativeAudioPath(rawPath);
    if (cleaned.empty()) {
        return {};
    }

    const auto tryRel = [&](const std::string& rel) -> std::filesystem::path {
        std::error_code ec;
        std::filesystem::path p = gameDir_.empty() ? std::filesystem::path(rel) : (gameDir_ / rel);
        if (std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
            return p;
        }
        return {};
    };

    // 1. Exact path as provided
    if (auto p = tryRel(cleaned); !p.empty()) {
        return p;
    }

    const std::string lower = ToLowerAscii(cleaned);
    const bool isWav = HasExtension(lower, ".wav");
    const bool isOgg = HasExtension(lower, ".ogg");

    // 2. Append or swap extension (.wav <-> .ogg, matching FUN_101c15d0 & FUN_101c26a0)
    if (!isWav && !isOgg) {
        if (auto p = tryRel(cleaned + ".wav"); !p.empty()) return p;
        if (auto p = tryRel(cleaned + ".ogg"); !p.empty()) return p;
    } else if (isOgg) {
        if (auto p = tryRel(ReplaceExtension(cleaned, ".wav")); !p.empty()) return p;
    } else if (isWav) {
        if (auto p = tryRel(ReplaceExtension(cleaned, ".ogg")); !p.empty()) return p;
    }

    // 3. Fallback to Data/Sounds/Others/<filename> (FUN_101c26a0)
    const std::string fileName = ExtractFilenameOnly(cleaned);
    if (!fileName.empty()) {
        const std::string othersBase = "Data/Sounds/Others/" + fileName;
        if (auto p = tryRel(othersBase); !p.empty()) return p;
        if (auto p = tryRel(ReplaceExtension(othersBase, ".wav")); !p.empty()) return p;
        if (auto p = tryRel(ReplaceExtension(othersBase, ".ogg")); !p.empty()) return p;
    }

    // 4. Optional Data/interface/default.wav fallback for SFX (FUN_101c15d0)
    if (allowDefaultFallback) {
        if (auto p = tryRel("Data/interface/default.wav"); !p.empty()) return p;
    }

    return {};
}

std::shared_ptr<const RuntimeDecodedPcm> RuntimeAudioEngine::LoadOrGetCachedPcm(
    const std::filesystem::path& resolvedPath) {
    const std::string cacheKey = ToLowerAscii(resolvedPath.lexically_normal().generic_string());
    if (auto it = pcmCache_.find(cacheKey); it != pcmCache_.end()) {
        return it->second;
    }

    auto pcm = std::make_shared<RuntimeDecodedPcm>();
    std::string err;
    const std::string extLower = ToLowerAscii(resolvedPath.extension().string());
    bool ok = false;
    if (extLower == ".ogg") {
        ok = DecodeOggFile(resolvedPath, *pcm, err);
    } else {
        ok = DecodeWavFile(resolvedPath, *pcm, err);
    }

    if (!ok || pcm->samples.empty()) {
        std::fprintf(stderr, "[Audio] Failed to decode SFX '%s': %s\n",
                     resolvedPath.string().c_str(), err.c_str());
        return nullptr;
    }

    pcmCache_[cacheKey] = pcm;
    return pcm;
}

bool RuntimeAudioEngine::PlaySound2D(std::string_view path, float volume) {
    if (!initialized_ || path.empty()) {
        return false;
    }

    const std::filesystem::path resolved = ResolveAudioPath(path, true);
    if (resolved.empty()) {
        return false;
    }

    auto pcm = LoadOrGetCachedPcm(resolved);
    if (!pcm || pcm->samples.empty()) {
        return false;
    }

    if (!IsAudioEnabled() || audioDeviceId_ == 0) {
        return true; // Valid sound decoded & cached, but muted or headless
    }

    SDL_AudioSpec srcSpec{};
    srcSpec.format = SDL_AUDIO_S16;
    srcSpec.channels = static_cast<int>(pcm->channels);
    srcSpec.freq = static_cast<int>(pcm->sample_rate);

    SDL_AudioStream* stream = SDL_CreateAudioStream(&srcSpec, nullptr);
    if (stream == nullptr) {
        return false;
    }

    if (!SDL_BindAudioStream(audioDeviceId_, stream)) {
        SDL_DestroyAudioStream(stream);
        return false;
    }

    SDL_SetAudioStreamGain(stream, ComputeSfxGain(volume));
    const int byteCount = static_cast<int>(pcm->samples.size() * sizeof(int16_t));
    SDL_PutAudioStreamData(stream, pcm->samples.data(), byteCount);
    SDL_FlushAudioStream(stream);

    OneShotSlot shot{};
    shot.sdl_stream = stream;
    shot.base_volume = std::clamp(volume, 0.0f, 1.0f);
    shot.remaining_sec = pcm->duration_sec + 0.1f;
    oneShots_.push_back(shot);
    return true;
}

int32_t RuntimeAudioEngine::PlayWave(std::string_view path,
                                     RuntimeWaveChannel channel,
                                     int32_t loops,
                                     float fadeInSec) {
    return PlayWaveFromPos(path, 0, channel, loops, fadeInSec);
}

int32_t RuntimeAudioEngine::PlayWaveFromPos(std::string_view path,
                                            uint64_t pcmFramePos,
                                            RuntimeWaveChannel channel,
                                            int32_t loops,
                                            float fadeInSec) {
    if (!initialized_ || path.empty()) {
        return 0;
    }

    // Allow passing a Data/Music.scr key directly (e.g. "M00-B11")
    const std::string mappedPath = musicTable_.ResolveMusicKey(path);
    const std::filesystem::path resolved = ResolveAudioPath(mappedPath, false);
    if (resolved.empty()) {
        return 0;
    }

    RuntimeAudioStreamSlot slot{};
    slot.wave_id = nextWaveId_++;
    slot.channel = channel;
    slot.resolved_path = resolved.string();
    slot.looping = (loops < 0) || (loops > 1);
    slot.remaining_loops = (loops < 0) ? -1 : std::max<int32_t>(0, loops - 1);
    slot.base_volume = 1.0f;

    if (fadeInSec > 0.001f) {
        slot.fade_volume = 0.0f;
        slot.fade_target = 1.0f;
        slot.fade_speed = 1.0f / fadeInSec;
    } else {
        slot.fade_volume = 1.0f;
        slot.fade_target = 1.0f;
        slot.fade_speed = 0.0f;
    }

    const std::string extLower = ToLowerAscii(resolved.extension().string());
    if (extLower == ".ogg") {
        slot.is_ogg = true;
        slot.ogg_stream = std::make_unique<RuntimeOggStream>();
        std::string err;
        if (!slot.ogg_stream->Open(resolved, err)) {
            std::fprintf(stderr, "[Audio] PlayWave OGG open failed: %s\n", err.c_str());
            return 0;
        }
        slot.sample_rate = slot.ogg_stream->SampleRate();
        slot.channels = slot.ogg_stream->Channels();
        slot.total_frames = slot.ogg_stream->TotalFrames();
        slot.duration_sec = slot.ogg_stream->DurationSec();
        if (pcmFramePos > 0) {
            slot.ogg_stream->SeekFrame(pcmFramePos);
            slot.current_frame = slot.ogg_stream->TellFrame();
            slot.current_time_sec = static_cast<double>(slot.current_frame) /
                                    static_cast<double>(std::max<uint32_t>(1u, slot.sample_rate));
        }
    } else {
        slot.is_ogg = false;
        slot.wav_pcm = LoadOrGetCachedPcm(resolved);
        if (!slot.wav_pcm || slot.wav_pcm->samples.empty()) {
            return 0;
        }
        slot.sample_rate = slot.wav_pcm->sample_rate;
        slot.channels = slot.wav_pcm->channels;
        slot.total_frames = slot.wav_pcm->samples.size() / std::max<uint16_t>(1u, slot.channels);
        slot.duration_sec = slot.wav_pcm->duration_sec;
        slot.wav_cursor_frame = std::min(pcmFramePos, slot.total_frames);
        slot.current_frame = slot.wav_cursor_frame;
        slot.current_time_sec = static_cast<double>(slot.current_frame) /
                                static_cast<double>(std::max<uint32_t>(1u, slot.sample_rate));
    }

    if (audioDeviceId_ != 0) {
        SDL_AudioSpec srcSpec{};
        srcSpec.format = SDL_AUDIO_S16;
        srcSpec.channels = static_cast<int>(slot.channels);
        srcSpec.freq = static_cast<int>(slot.sample_rate);

        SDL_AudioStream* stream = SDL_CreateAudioStream(&srcSpec, nullptr);
        if (stream != nullptr) {
            if (SDL_BindAudioStream(audioDeviceId_, stream)) {
                slot.sdl_stream = stream;
                SDL_SetAudioStreamGain(stream, ComputeSlotGain(slot));
            } else {
                SDL_DestroyAudioStream(stream);
            }
        }
    }

    const int32_t id = slot.wave_id;
    streams_.push_back(std::move(slot));
    PumpStreamSlot(streams_.back());
    return id;
}

void RuntimeAudioEngine::DestroyStreamSlot(RuntimeAudioStreamSlot& slot) {
    if (slot.sdl_stream != nullptr) {
        SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(slot.sdl_stream));
        slot.sdl_stream = nullptr;
    }
    if (slot.ogg_stream) {
        slot.ogg_stream->Close();
        slot.ogg_stream.reset();
    }
    slot.wav_pcm.reset();
}

void RuntimeAudioEngine::PumpStreamSlot(RuntimeAudioStreamSlot& slot) {
    if (slot.paused || slot.eof_reached || slot.sdl_stream == nullptr) {
        return;
    }

    SDL_AudioStream* stream = static_cast<SDL_AudioStream*>(slot.sdl_stream);
    const int bytesPerFrame = static_cast<int>(slot.channels) * static_cast<int>(sizeof(int16_t));
    const int targetQueuedBytes = static_cast<int>(
        (static_cast<uint64_t>(slot.sample_rate) * static_cast<uint64_t>(kTargetQueuedMs) / 1000ull) *
        static_cast<uint64_t>(bytesPerFrame));

    while (SDL_GetAudioStreamQueued(stream) < targetQueuedBytes) {
        if (slot.is_ogg && slot.ogg_stream) {
            const size_t neededShorts = kDecodeChunkFrames * static_cast<size_t>(slot.channels);
            if (decodeScratch_.size() < neededShorts) {
                decodeScratch_.resize(neededShorts);
            }
            const int framesRead = slot.ogg_stream->ReadInterleavedShort(
                decodeScratch_.data(), static_cast<int>(neededShorts));
            if (framesRead > 0) {
                SDL_PutAudioStreamData(stream, decodeScratch_.data(), framesRead * bytesPerFrame);
            } else {
                if (slot.remaining_loops < 0) {
                    slot.ogg_stream->Rewind();
                } else if (slot.remaining_loops > 0) {
                    --slot.remaining_loops;
                    slot.ogg_stream->Rewind();
                } else {
                    slot.eof_reached = true;
                    SDL_FlushAudioStream(stream);
                    break;
                }
            }
        } else if (slot.wav_pcm) {
            if (slot.wav_cursor_frame < slot.total_frames) {
                const uint64_t remainingFrames = slot.total_frames - slot.wav_cursor_frame;
                const uint64_t chunkFrames = std::min<uint64_t>(remainingFrames, kDecodeChunkFrames);
                const size_t sampleOffset = static_cast<size_t>(slot.wav_cursor_frame) * slot.channels;
                SDL_PutAudioStreamData(stream,
                                       slot.wav_pcm->samples.data() + sampleOffset,
                                       static_cast<int>(chunkFrames * static_cast<uint64_t>(bytesPerFrame)));
                slot.wav_cursor_frame += chunkFrames;
            } else {
                if (slot.remaining_loops < 0) {
                    slot.wav_cursor_frame = 0;
                } else if (slot.remaining_loops > 0) {
                    --slot.remaining_loops;
                    slot.wav_cursor_frame = 0;
                } else {
                    slot.eof_reached = true;
                    SDL_FlushAudioStream(stream);
                    break;
                }
            }
        } else {
            slot.eof_reached = true;
            break;
        }
    }
}

void RuntimeAudioEngine::Tick(float dtSeconds) {
    if (!initialized_) {
        return;
    }

    const float dt = std::clamp(dtSeconds, 0.0f, 0.25f);

    // 1. Update streaming waves (fades, playback clock, buffer feeding, reaping)
    for (size_t i = 0; i < streams_.size();) {
        auto& slot = streams_[i];

        // Update fade envelope
        if (slot.fade_speed > 0.0f) {
            if (slot.fade_volume < slot.fade_target) {
                slot.fade_volume = std::min(slot.fade_target, slot.fade_volume + slot.fade_speed * dt);
            } else if (slot.fade_volume > slot.fade_target) {
                slot.fade_volume = std::max(slot.fade_target, slot.fade_volume - slot.fade_speed * dt);
            }
            if (std::fabs(slot.fade_volume - slot.fade_target) <= 0.0005f) {
                slot.fade_volume = slot.fade_target;
                slot.fade_speed = 0.0f;
            }
        }

        if (slot.stop_after_fade && slot.fade_volume <= 0.0005f) {
            if (slot.wave_id == activeMusicWaveId_) {
                activeMusicWaveId_ = 0;
            }
            DestroyStreamSlot(slot);
            streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }

        // Advance logical playback time when not paused
        if (!slot.paused) {
            slot.current_time_sec += static_cast<double>(dt);
            if (slot.duration_sec > 0.0 && slot.current_time_sec >= slot.duration_sec) {
                if (slot.remaining_loops < 0 || slot.remaining_loops > 0) {
                    slot.current_time_sec = std::fmod(slot.current_time_sec, slot.duration_sec);
                } else {
                    slot.current_time_sec = slot.duration_sec;
                    if (slot.sdl_stream == nullptr) {
                        slot.eof_reached = true;
                    }
                }
            }
            slot.current_frame = static_cast<uint64_t>(
                slot.current_time_sec * static_cast<double>(slot.sample_rate));
        }

        if (slot.sdl_stream != nullptr) {
            SDL_AudioStream* stream = static_cast<SDL_AudioStream*>(slot.sdl_stream);
            SDL_SetAudioStreamGain(stream, ComputeSlotGain(slot));
            PumpStreamSlot(slot);

            // Wait until both input queue and converted output buffer drain after SDL_FlushAudioStream
            // SRC: ChromeEngine2.c:230854-230864 (FUN_101c28a0: CStreamingSound reap only when playback finished)
            if (slot.eof_reached &&
                SDL_GetAudioStreamQueued(stream) == 0 &&
                SDL_GetAudioStreamAvailable(stream) == 0) {
                if (slot.wave_id == activeMusicWaveId_) {
                    activeMusicWaveId_ = 0;
                }
                DestroyStreamSlot(slot);
                streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
        } else if (slot.eof_reached) {
            if (slot.wave_id == activeMusicWaveId_) {
                activeMusicWaveId_ = 0;
            }
            DestroyStreamSlot(slot);
            streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }

        ++i;
    }

    // 2. Reap finished one-shot SFX streams
    for (size_t i = 0; i < oneShots_.size();) {
        auto& shot = oneShots_[i];
        shot.remaining_sec -= dt;
        bool finished = false;
        if (shot.sdl_stream != nullptr) {
            SDL_AudioStream* stream = static_cast<SDL_AudioStream*>(shot.sdl_stream);
            if (SDL_GetAudioStreamQueued(stream) == 0 && shot.remaining_sec <= 0.0f) {
                finished = true;
            }
        } else {
            finished = (shot.remaining_sec <= 0.0f);
        }

        if (finished) {
            if (shot.sdl_stream != nullptr) {
                SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(shot.sdl_stream));
                shot.sdl_stream = nullptr;
            }
            oneShots_.erase(oneShots_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }

    // 3. Mix active 3D world voices into stereo float32 master bus (RE-020)
    PumpWorld3DMixer(dt);
}

RuntimeAudioStreamSlot* RuntimeAudioEngine::FindStream(int32_t waveId) {
    if (waveId <= 0) return nullptr;
    for (auto& slot : streams_) {
        if (slot.wave_id == waveId) {
            return &slot;
        }
    }
    return nullptr;
}

const RuntimeAudioStreamSlot* RuntimeAudioEngine::FindStream(int32_t waveId) const {
    if (waveId <= 0) return nullptr;
    for (const auto& slot : streams_) {
        if (slot.wave_id == waveId) {
            return &slot;
        }
    }
    return nullptr;
}

void RuntimeAudioEngine::StopWave(int32_t waveId, float fadeOutSec) {
    if (waveId <= 0) return;

    if (fadeOutSec > 0.001f) {
        if (auto* slot = FindStream(waveId)) {
            slot->fade_target = 0.0f;
            slot->fade_speed = std::max(0.01f, slot->fade_volume) / fadeOutSec;
            slot->stop_after_fade = true;
            if (waveId == activeMusicWaveId_) {
                activeMusicWaveId_ = 0;
            }
        }
        return;
    }

    for (size_t i = 0; i < streams_.size(); ++i) {
        if (streams_[i].wave_id == waveId) {
            if (waveId == activeMusicWaveId_) {
                activeMusicWaveId_ = 0;
            }
            DestroyStreamSlot(streams_[i]);
            streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void RuntimeAudioEngine::PauseWave(int32_t waveId) {
    if (auto* slot = FindStream(waveId)) {
        if (slot->paused) return;
        slot->paused = true;
        if (slot->sdl_stream != nullptr) {
            SDL_UnbindAudioStream(static_cast<SDL_AudioStream*>(slot->sdl_stream));
        }
    }
}

void RuntimeAudioEngine::UnPauseWave(int32_t waveId) {
    if (auto* slot = FindStream(waveId)) {
        if (!slot->paused) return;
        slot->paused = false;
        if (slot->sdl_stream != nullptr && audioDeviceId_ != 0) {
            SDL_BindAudioStream(audioDeviceId_, static_cast<SDL_AudioStream*>(slot->sdl_stream));
            SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(slot->sdl_stream), ComputeSlotGain(*slot));
            PumpStreamSlot(*slot);
        }
    }
}

bool RuntimeAudioEngine::IsPlayingWave(int32_t waveId) const {
    return FindStream(waveId) != nullptr;
}

bool RuntimeAudioEngine::IsWavePaused(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return slot->paused;
    }
    return false;
}

void RuntimeAudioEngine::SetWaveVolume(int32_t waveId, float volume) {
    if (auto* slot = FindStream(waveId)) {
        slot->base_volume = std::clamp(volume, 0.0f, 1.0f);
        if (slot->sdl_stream != nullptr) {
            SDL_SetAudioStreamGain(static_cast<SDL_AudioStream*>(slot->sdl_stream), ComputeSlotGain(*slot));
        }
    }
}

float RuntimeAudioEngine::GetWaveVolume(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return slot->base_volume;
    }
    return 0.0f;
}

float RuntimeAudioEngine::GetWaveDuration(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return static_cast<float>(slot->duration_sec);
    }
    return 0.0f;
}

float RuntimeAudioEngine::GetWaveDuration(std::string_view path) const {
    const std::string mappedPath = musicTable_.ResolveMusicKey(path);
    const std::filesystem::path resolved = ResolveAudioPath(mappedPath, false);
    if (resolved.empty()) {
        return 0.0f;
    }

    double dur = 0.0;
    uint32_t rate = 0;
    uint16_t ch = 0;
    uint64_t frames = 0;
    std::string err;
    const std::string extLower = ToLowerAscii(resolved.extension().string());
    if (extLower == ".ogg") {
        if (ProbeOggInfo(resolved, dur, rate, ch, frames, err)) {
            return static_cast<float>(dur);
        }
    } else {
        if (ProbeWavInfo(resolved, dur, rate, ch, frames, err)) {
            return static_cast<float>(dur);
        }
    }
    return 0.0f;
}

int64_t RuntimeAudioEngine::GetPlayingWavePos(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return static_cast<int64_t>(slot->current_frame);
    }
    return 0;
}

void RuntimeAudioEngine::SetPlayingWavePos(int32_t waveId, uint64_t pcmFramePos) {
    // SRC: Original/ChromeEngine2.dll:0x100bdeb0 (SetPlayingWavePos), 0x101c42b0 (COggStreamingSoundDS3D::SetPos)
    auto* slot = FindStream(waveId);
    if (slot == nullptr) {
        return;
    }
    const uint64_t clampedPos = (slot->total_frames > 0)
                                    ? std::min<uint64_t>(pcmFramePos, slot->total_frames)
                                    : pcmFramePos;
    slot->eof_reached = false;
    if (slot->is_ogg && slot->ogg_stream) {
        slot->ogg_stream->SeekFrame(clampedPos);
        slot->current_frame = slot->ogg_stream->TellFrame();
    } else if (slot->wav_pcm) {
        slot->wav_cursor_frame = clampedPos;
        slot->current_frame = clampedPos;
    } else {
        slot->current_frame = clampedPos;
    }
    slot->current_time_sec = static_cast<double>(slot->current_frame) /
                             static_cast<double>(std::max<uint32_t>(1u, slot->sample_rate));
    if (slot->sdl_stream != nullptr) {
        SDL_ClearAudioStream(static_cast<SDL_AudioStream*>(slot->sdl_stream));
        if (!slot->paused) {
            PumpStreamSlot(*slot);
        }
    }
}

int64_t RuntimeAudioEngine::GetPlayingWaveLen(int32_t waveId) const {
    // SRC: JavaChromeEngine/GameObject.java:2789 (GetPlayingWaveLen(int iWaveID): PCM frame count matching GetPlayingWavePos)
    if (const auto* slot = FindStream(waveId)) {
        return static_cast<int64_t>(slot->total_frames);
    }
    return 0;
}

double RuntimeAudioEngine::GetPlayingWaveTimePos(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return slot->current_time_sec;
    }
    return 0.0;
}

int32_t RuntimeAudioEngine::PlayMusic(std::string_view path, int32_t loops, float fadeInSec) {
    if (activeMusicWaveId_ != 0) {
        StopWave(activeMusicWaveId_, 0.0f);
    }
    activeMusicWaveId_ = PlayWave(path, RuntimeWaveChannel::Music, loops, fadeInSec);
    return activeMusicWaveId_;
}

void RuntimeAudioEngine::StopMusic(float fadeOutSec) {
    if (activeMusicWaveId_ != 0) {
        const int32_t id = activeMusicWaveId_;
        activeMusicWaveId_ = 0;
        StopWave(id, fadeOutSec);
    }
}

void RuntimeAudioEngine::ApplySettings(const script::RuntimeAudioSettings& settings) {
    settings_ = settings;
    settings_.fx_volume = std::clamp(settings_.fx_volume, 0, 10);
    settings_.wave_volume = std::clamp(settings_.wave_volume, 0, 10);
    settings_.cd_volume = std::clamp(settings_.cd_volume, 0, 10);
    RefreshAllStreamGains();
}

void RuntimeAudioEngine::SetMuted(bool muted) {
    muted_ = muted;
    RefreshAllStreamGains();
}

float RuntimeAudioEngine::GetEffectiveStreamGain(int32_t waveId) const {
    if (const auto* slot = FindStream(waveId)) {
        return ComputeSlotGain(*slot);
    }
    return 0.0f;
}

// ============================================================================
// 3D World Audio Mixer & Templates (RE-020)
// ============================================================================

bool RuntimeAudioEngine::LoadSoundTemplates(const std::filesystem::path& iniPath, std::string& outError) {
    return soundTemplates_.LoadFromFile(iniPath, outError);
}

bool RuntimeAudioEngine::LoadSoundTemplates(std::string_view relPath, std::string& outError) {
    const std::string cleaned = CleanRelativeAudioPath(relPath);
    if (cleaned.empty()) {
        outError = "Empty sound templates path";
        return false;
    }
    const std::filesystem::path fullPath = gameDir_.empty() ? std::filesystem::path(cleaned) : (gameDir_ / cleaned);
    return soundTemplates_.LoadFromFile(fullPath, outError);
}

void RuntimeAudioEngine::SetDefaultSoundRanges(float minDist, float maxDist) {
    soundTemplates_.SetDefaultRanges(minDist, maxDist);
}

void RuntimeAudioEngine::SetListener(const float pos[3], const float forward[3], const float up[3]) {
    if (pos != nullptr) {
        listener_.pos[0] = pos[0];
        listener_.pos[1] = pos[1];
        listener_.pos[2] = pos[2];
    }
    if (forward != nullptr) {
        listener_.forward[0] = forward[0];
        listener_.forward[1] = forward[1];
        listener_.forward[2] = forward[2];
        NormalizeVec3(listener_.forward, 0.0f, 0.0f, -1.0f);
    }
    if (up != nullptr) {
        listener_.up[0] = up[0];
        listener_.up[1] = up[1];
        listener_.up[2] = up[2];
        NormalizeVec3(listener_.up, 0.0f, 1.0f, 0.0f);
    }
    // right = normalize(cross(forward, up)) in Chrome RH Y-up coordinates
    listener_.right[0] = listener_.forward[1] * listener_.up[2] - listener_.forward[2] * listener_.up[1];
    listener_.right[1] = listener_.forward[2] * listener_.up[0] - listener_.forward[0] * listener_.up[2];
    listener_.right[2] = listener_.forward[0] * listener_.up[1] - listener_.forward[1] * listener_.up[0];
    NormalizeVec3(listener_.right, 1.0f, 0.0f, 0.0f);

    UpdateAll3DVoiceSpatialParams();
}

void RuntimeAudioEngine::UpdateVoiceSpatialParams(RuntimeSound3DVoice& voice) const {
    const float dx = voice.pos[0] - listener_.pos[0];
    const float dy = voice.pos[1] - listener_.pos[1];
    const float dz = voice.pos[2] - listener_.pos[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    voice.last_distance = dist;

    float att = 1.0f;
    if (voice.is_3d) {
        const float fMin = std::max(0.0f, voice.min_distance);
        const float fMax = std::max(fMin + 1.0f, voice.max_distance);
        if (dist <= fMin) {
            att = 1.0f;
        } else if (dist >= fMax) {
            att = 0.0f;
        } else {
            att = 1.0f - (dist - fMin) / (fMax - fMin);
        }
    }
    voice.last_attenuation = att;

    float pan = 0.0f;
    float panL = 1.0f;
    float panR = 1.0f;
    const bool isStereo = (voice.pcm != nullptr && voice.pcm->channels >= 2);

    if (voice.is_3d && !isStereo) {
        if (dist > 1e-3f) {
            const float invDist = 1.0f / dist;
            pan = std::clamp((dx * listener_.right[0] + dy * listener_.right[1] + dz * listener_.right[2]) * invDist,
                             -1.0f, 1.0f);
            // Smoothly reduce stereo pan near the listener to prevent hard L/R jumping (RE-020 §2.1)
            const float innerPanRadius = voice.min_distance * 0.25f;
            if (innerPanRadius > 1e-3f && dist < innerPanRadius) {
                pan *= (dist / innerPanRadius);
            }
        }
        const float angle = (pan + 1.0f) * (kPiF * 0.25f);
        panL = std::cos(angle);
        panR = std::sin(angle);
    }
    voice.last_pan = pan;

    if (!IsAudioEnabled() || world3dPaused_ || voice.paused || !voice.playing) {
        voice.last_gain_left = 0.0f;
        voice.last_gain_right = 0.0f;
        return;
    }

    const float fxLinear = static_cast<float>(std::clamp(settings_.fx_volume, 0, 10)) * 0.1f;
    const float linearVol = std::clamp(voice.base_volume * att * fxLinear, 0.0f, 1.0f);
    const float gain = ComputePerceptualGain(linearVol);
    voice.last_gain_left = gain * panL;
    voice.last_gain_right = gain * panR;
}

void RuntimeAudioEngine::UpdateAll3DVoiceSpatialParams() {
    for (auto& voice : voices3d_) {
        UpdateVoiceSpatialParams(voice);
    }
}

int32_t RuntimeAudioEngine::PlaySound3D(std::string_view path,
                                        const float pos[3],
                                        float volume,
                                        float minDist,
                                        float maxDist) {
    // SRC: ChromeEngine2.c:230881-230910 (FUN_101c2930/2960: fire-and-forget sets 0x80000000 auto-reap)
    return AttachSound3D(path, pos, false, volume, minDist, maxDist, true);
}

int32_t RuntimeAudioEngine::AttachSound3D(std::string_view path,
                                          const float pos[3],
                                          bool looping,
                                          float volume,
                                          float minDist,
                                          float maxDist,
                                          bool autoReap) {
    if (!initialized_ || path.empty() || pos == nullptr) {
        return 0;
    }

    float resolvedMin = 2000.0f;
    float resolvedMax = 10000.0f;
    soundTemplates_.ResolveRanges(path, minDist, maxDist, resolvedMin, resolvedMax);

    // Cull out-of-range one-shot sounds before decoding or occupying a voice slot (RE-020 §2.1)
    if (!looping) {
        const float dx = pos[0] - listener_.pos[0];
        const float dy = pos[1] - listener_.pos[1];
        const float dz = pos[2] - listener_.pos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq >= resolvedMax * resolvedMax) {
            return 0;
        }
    }

    const std::filesystem::path resolved = ResolveAudioPath(path, false);
    if (resolved.empty()) {
        return 0;
    }

    auto pcm = LoadOrGetCachedPcm(resolved);
    if (!pcm || pcm->samples.empty()) {
        return 0;
    }

    RuntimeSound3DVoice voice{};
    voice.sound_id = nextSound3DId_++;
    voice.is_3d = true;
    voice.looping = looping;
    voice.auto_reap = autoReap;
    voice.paused = false;
    voice.playing = true;
    voice.pos[0] = pos[0];
    voice.pos[1] = pos[1];
    voice.pos[2] = pos[2];
    voice.min_distance = resolvedMin;
    voice.max_distance = resolvedMax;
    voice.base_volume = std::clamp(volume, 0.0f, 1.0f);
    voice.freq_ratio = 1.0f;
    voice.pcm = std::move(pcm);
    voice.cursor_frame = 0.0;
    UpdateVoiceSpatialParams(voice);

    if (voices3d_.size() >= kMax3DVoices) {
        // Evict the quietest non-looping voice if possible
        size_t victimIdx = voices3d_.size();
        float lowestScore = 1e9f;
        for (size_t i = 0; i < voices3d_.size(); ++i) {
            if (!voices3d_[i].looping) {
                const float score = voices3d_[i].last_attenuation * voices3d_[i].base_volume;
                if (score < lowestScore) {
                    lowestScore = score;
                    victimIdx = i;
                }
            }
        }
        if (victimIdx < voices3d_.size()) {
            voices3d_[victimIdx] = std::move(voice);
            return voices3d_[victimIdx].sound_id;
        }
        if (!looping) {
            return 0;
        }
    }

    const int32_t id = voice.sound_id;
    voices3d_.push_back(std::move(voice));
    return id;
}

RuntimeSound3DVoice* RuntimeAudioEngine::FindVoice3DMutable(int32_t soundId) {
    if (soundId <= 0) return nullptr;
    for (auto& v : voices3d_) {
        if (v.sound_id == soundId) {
            return &v;
        }
    }
    return nullptr;
}

const RuntimeSound3DVoice* RuntimeAudioEngine::FindVoice3D(int32_t soundId) const {
    if (soundId <= 0) return nullptr;
    for (const auto& v : voices3d_) {
        if (v.sound_id == soundId) {
            return &v;
        }
    }
    return nullptr;
}

void RuntimeAudioEngine::DetachSound3D(int32_t soundId) {
    if (soundId <= 0) return;
    for (size_t i = 0; i < voices3d_.size(); ++i) {
        if (voices3d_[i].sound_id == soundId) {
            voices3d_.erase(voices3d_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void RuntimeAudioEngine::DetachAllSounds3D() {
    voices3d_.clear();
    if (world3dStream_ != nullptr) {
        SDL_ClearAudioStream(static_cast<SDL_AudioStream*>(world3dStream_));
    }
}

void RuntimeAudioEngine::StopAllOneShot3DVoices() {
    // SRC: ChromeEngine2.c:230913-230985 (FUN_101c2a00: clears orphaned transient 3D voices on load)
    voices3d_.erase(std::remove_if(voices3d_.begin(), voices3d_.end(),
                                   [](const RuntimeSound3DVoice& v) { return !v.looping; }),
                    voices3d_.end());
}

RuntimeAudioEngine::RuntimeMixerSaveState RuntimeAudioEngine::GetMixerSaveState() const {
    // SRC: ChromeEngine2.c:230948-230965 (FUN_101c2a70: 5x 4 B mixer params +0x21c..+0x22c)
    return mixerState_;
}

void RuntimeAudioEngine::ApplyMixerSaveState(const RuntimeMixerSaveState& state) {
    // SRC: ChromeEngine2.c:230967-230985 (FUN_101c2b00: guard *+0x224 <= 0.0f -> 0.1f)
    mixerState_ = state;
    if (mixerState_.dopplerFactor <= 0.0f) {
        mixerState_.dopplerFactor = 0.1f;
    }
    RefreshAllStreamGains();
}

void RuntimeAudioEngine::SetSoundPos3D(int32_t soundId, const float pos[3]) {
    if (pos == nullptr) return;
    if (auto* v = FindVoice3DMutable(soundId)) {
        v->pos[0] = pos[0];
        v->pos[1] = pos[1];
        v->pos[2] = pos[2];
        UpdateVoiceSpatialParams(*v);
    }
}

void RuntimeAudioEngine::SetSoundVolume3D(int32_t soundId, float volume) {
    if (auto* v = FindVoice3DMutable(soundId)) {
        v->base_volume = std::clamp(volume, 0.0f, 1.0f);
        UpdateVoiceSpatialParams(*v);
    }
}

void RuntimeAudioEngine::SetSoundFreq3D(int32_t soundId, float freqRatio) {
    // SRC: Original/ChromeEngine2.dll:0x101c0f10-0x101c0f6a (CSoundEffect::SetFreq: <=0 -> 1.0f, >5.0f -> 5.0f)
    if (auto* v = FindVoice3DMutable(soundId)) {
        if (freqRatio <= 0.0f) {
            v->freq_ratio = 1.0f;
        } else if (freqRatio > 5.0f) {
            v->freq_ratio = 5.0f;
        } else {
            v->freq_ratio = freqRatio;
        }
    }
}

void RuntimeAudioEngine::StopSound3D(int32_t soundId) {
    if (auto* v = FindVoice3DMutable(soundId)) {
        v->playing = false;
        v->cursor_frame = 0.0;
        UpdateVoiceSpatialParams(*v);
    }
}

void RuntimeAudioEngine::PlaySound3DById(int32_t soundId) {
    if (auto* v = FindVoice3DMutable(soundId)) {
        v->playing = true;
        v->paused = false;
        UpdateVoiceSpatialParams(*v);
    }
}

bool RuntimeAudioEngine::IsSound3DPlaying(int32_t soundId) const {
    if (const auto* v = FindVoice3D(soundId)) {
        return v->playing && !v->paused;
    }
    return false;
}

void RuntimeAudioEngine::PurgeSound(std::string_view path) {
    const std::filesystem::path resolved = ResolveAudioPath(path, false);
    if (resolved.empty()) return;
    const std::string cacheKey = ToLowerAscii(resolved.lexically_normal().generic_string());
    pcmCache_.erase(cacheKey);
}

void RuntimeAudioEngine::SetWorld3DPaused(bool paused) {
    if (world3dPaused_ == paused) {
        return;
    }
    world3dPaused_ = paused;
    if (world3dStream_ != nullptr) {
        SDL_AudioStream* stream = static_cast<SDL_AudioStream*>(world3dStream_);
        if (paused) {
            SDL_UnbindAudioStream(stream);
            SDL_ClearAudioStream(stream);
        } else if (audioDeviceId_ != 0) {
            SDL_BindAudioStream(audioDeviceId_, stream);
        }
    }
    UpdateAll3DVoiceSpatialParams();
}

void RuntimeAudioEngine::SetSoundEnvironment(int32_t /*envId*/) {
    CHROME_STUB("GameObject::SetSoundEnvironment");
}

size_t RuntimeAudioEngine::Mix3DVoices(float* outInterleavedStereo, size_t numFrames) {
    if (outInterleavedStereo != nullptr && numFrames > 0) {
        std::memset(outInterleavedStereo, 0, numFrames * 2 * sizeof(float));
    }
    if (world3dPaused_ || numFrames == 0) {
        return 0;
    }

    constexpr float kInvS16 = 1.0f / 32768.0f;
    size_t activeMixedCount = 0;

    for (auto& voice : voices3d_) {
        UpdateVoiceSpatialParams(voice);
        if (!voice.playing || voice.paused || !voice.pcm || voice.pcm->samples.empty()) {
            continue;
        }

        const uint16_t srcCh = std::max<uint16_t>(1u, voice.pcm->channels);
        const size_t srcFrames = voice.pcm->samples.size() / srcCh;
        if (srcFrames == 0) {
            voice.playing = false;
            continue;
        }

        // SRC: Original/ChromeEngine2.dll:0x101c0f10-0x101c0f6a (CSoundEffect::SetFreq: (0, 5.0f], <=0 -> 1.0f)
        const float clampedFreq = (voice.freq_ratio <= 0.0f) ? 1.0f : std::min(voice.freq_ratio, 5.0f);
        const double step = (static_cast<double>(voice.pcm->sample_rate) /
                             static_cast<double>(std::max<uint32_t>(1u, mixSampleRate_))) *
                            static_cast<double>(clampedFreq);
        const float gainL = voice.last_gain_left;
        const float gainR = voice.last_gain_right;

        // Fast-path: silent/out-of-range voice still advances its cursor cleanly
        if ((gainL <= 1e-6f && gainR <= 1e-6f) || outInterleavedStereo == nullptr) {
            voice.cursor_frame += step * static_cast<double>(numFrames);
            if (voice.cursor_frame >= static_cast<double>(srcFrames)) {
                if (voice.looping) {
                    voice.cursor_frame = std::fmod(voice.cursor_frame, static_cast<double>(srcFrames));
                } else {
                    voice.cursor_frame = static_cast<double>(srcFrames);
                    voice.playing = false;
                }
            }
            continue;
        }

        ++activeMixedCount;
        const int16_t* samples = voice.pcm->samples.data();

        for (size_t f = 0; f < numFrames; ++f) {
            if (voice.cursor_frame >= static_cast<double>(srcFrames)) {
                if (voice.looping) {
                    voice.cursor_frame = std::fmod(voice.cursor_frame, static_cast<double>(srcFrames));
                } else {
                    voice.playing = false;
                    break;
                }
            }

            const size_t idx0 = static_cast<size_t>(voice.cursor_frame);
            const float frac = static_cast<float>(voice.cursor_frame - static_cast<double>(idx0));
            size_t idx1 = idx0 + 1;
            if (idx1 >= srcFrames) {
                idx1 = voice.looping ? 0 : (srcFrames - 1);
            }

            if (srcCh == 1) {
                const float s0 = static_cast<float>(samples[idx0]) * kInvS16;
                const float s1 = static_cast<float>(samples[idx1]) * kInvS16;
                const float s = s0 + (s1 - s0) * frac;
                outInterleavedStereo[f * 2 + 0] += s * gainL;
                outInterleavedStereo[f * 2 + 1] += s * gainR;
            } else {
                const float l0 = static_cast<float>(samples[idx0 * srcCh + 0]) * kInvS16;
                const float l1 = static_cast<float>(samples[idx1 * srcCh + 0]) * kInvS16;
                const float r0 = static_cast<float>(samples[idx0 * srcCh + 1]) * kInvS16;
                const float r1 = static_cast<float>(samples[idx1 * srcCh + 1]) * kInvS16;
                outInterleavedStereo[f * 2 + 0] += (l0 + (l1 - l0) * frac) * gainL;
                outInterleavedStereo[f * 2 + 1] += (r0 + (r1 - r0) * frac) * gainR;
            }

            voice.cursor_frame += step;
        }

        if (voice.cursor_frame >= static_cast<double>(srcFrames)) {
            if (voice.looping) {
                voice.cursor_frame = std::fmod(voice.cursor_frame, static_cast<double>(srcFrames));
            } else {
                voice.playing = false;
            }
        }
    }

    if (outInterleavedStereo != nullptr && activeMixedCount > 0) {
        const size_t totalSamples = numFrames * 2;
        for (size_t i = 0; i < totalSamples; ++i) {
            outInterleavedStereo[i] = std::clamp(outInterleavedStereo[i], -1.0f, 1.0f);
        }
    }

    // Reap finished fire-and-forget (auto_reap) non-looping voices only;
    // attached object sounds (auto_reap=false) stay alive across StopSound3D/MuteAllSounds until detached
    // SRC: ChromeEngine2.c:230849 (FUN_101c28a0: reaps only (flags & 0x80000000) != 0 && (flags & 2) == 0)
    for (size_t i = 0; i < voices3d_.size();) {
        if (voices3d_[i].auto_reap && !voices3d_[i].looping && !voices3d_[i].playing) {
            voices3d_.erase(voices3d_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }

    return activeMixedCount;
}

void RuntimeAudioEngine::PumpWorld3DMixer(float dtSeconds) {
    if (world3dPaused_) {
        return;
    }

    if (world3dStream_ != nullptr) {
        SDL_AudioStream* stream = static_cast<SDL_AudioStream*>(world3dStream_);
        const int bytesPerFrame = 2 * static_cast<int>(sizeof(float));
        const int targetQueuedFrames = static_cast<int>(
            (static_cast<uint64_t>(mixSampleRate_) * static_cast<uint64_t>(kWorld3DTargetQueuedMs)) / 1000ull);
        const int targetQueuedBytes = targetQueuedFrames * bytesPerFrame;
        const int currentlyQueuedBytes = SDL_GetAudioStreamQueued(stream);

        if (currentlyQueuedBytes < targetQueuedBytes) {
            const size_t framesNeeded = static_cast<size_t>((targetQueuedBytes - currentlyQueuedBytes) / bytesPerFrame);
            const size_t maxFrames = static_cast<size_t>(mixSampleRate_ / 8); // cap at 125ms per tick
            const size_t framesToMix = std::min(framesNeeded, maxFrames);
            if (framesToMix > 0) {
                mix3dScratch_.resize(framesToMix * 2);
                Mix3DVoices(mix3dScratch_.data(), framesToMix);
                SDL_PutAudioStreamData(stream,
                                       mix3dScratch_.data(),
                                       static_cast<int>(framesToMix * static_cast<size_t>(bytesPerFrame)));
            }
        }
    } else if (!voices3d_.empty() && dtSeconds > 0.0f) {
        // Headless/no-device deterministic progression for CLI tests
        const size_t framesToMix = static_cast<size_t>(
            std::round(static_cast<double>(dtSeconds) * static_cast<double>(mixSampleRate_)));
        if (framesToMix > 0) {
            mix3dScratch_.resize(framesToMix * 2);
            Mix3DVoices(mix3dScratch_.data(), framesToMix);
        }
    }
}

int32_t RuntimeAudioEngine::CreateExternalPcmStream(uint32_t sampleRate, uint16_t channels, float volume) {
    if (!initialized_ || sampleRate == 0 || channels == 0) {
        return 0;
    }

    ExternalPcmSlot slot{};
    slot.id = nextExternalPcmId_++;
    slot.base_volume = std::clamp(volume, 0.0f, 1.0f);
    slot.sample_rate = sampleRate;
    slot.channels = channels;

    if (audioDeviceId_ != 0) {
        SDL_AudioSpec srcSpec{};
        srcSpec.format = SDL_AUDIO_S16;
        srcSpec.channels = static_cast<int>(channels);
        srcSpec.freq = static_cast<int>(sampleRate);

        SDL_AudioSpec devSpec{};
        if (!SDL_GetAudioDeviceFormat(audioDeviceId_, &devSpec, nullptr)) {
            devSpec.format = SDL_AUDIO_F32;
            devSpec.channels = 2;
            devSpec.freq = static_cast<int>(mixSampleRate_);
        }

        SDL_AudioStream* stream = SDL_CreateAudioStream(&srcSpec, &devSpec);
        if (stream != nullptr) {
            SDL_SetAudioStreamGain(stream, ComputeSfxGain(slot.base_volume));
            if (SDL_BindAudioStream(audioDeviceId_, stream)) {
                slot.sdl_stream = stream;
            } else {
                SDL_DestroyAudioStream(stream);
            }
        }
    }

    externalPcmStreams_.push_back(slot);
    return slot.id;
}

bool RuntimeAudioEngine::PushExternalPcmS16(int32_t streamId,
                                            const int16_t* interleavedSamples,
                                            size_t sampleCount) {
    if (streamId <= 0 || interleavedSamples == nullptr || sampleCount == 0) {
        return false;
    }
    for (auto& slot : externalPcmStreams_) {
        if (slot.id == streamId) {
            if (slot.sdl_stream == nullptr) {
                return true; // Headless / no audio device: accept silently
            }
            const int byteCount = static_cast<int>(sampleCount * sizeof(int16_t));
            return SDL_PutAudioStreamData(static_cast<SDL_AudioStream*>(slot.sdl_stream),
                                          interleavedSamples,
                                          byteCount);
        }
    }
    return false;
}

void RuntimeAudioEngine::DestroyExternalPcmStream(int32_t streamId) {
    if (streamId <= 0) {
        return;
    }
    for (auto it = externalPcmStreams_.begin(); it != externalPcmStreams_.end(); ++it) {
        if (it->id == streamId) {
            if (it->sdl_stream != nullptr) {
                SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(it->sdl_stream));
                it->sdl_stream = nullptr;
            }
            externalPcmStreams_.erase(it);
            return;
        }
    }
}

int32_t RuntimeAudioEngine::GetExternalPcmQueuedBytes(int32_t streamId) const {
    for (const auto& slot : externalPcmStreams_) {
        if (slot.id == streamId) {
            if (slot.sdl_stream == nullptr) {
                return 0;
            }
            return SDL_GetAudioStreamQueued(static_cast<SDL_AudioStream*>(slot.sdl_stream));
        }
    }
    return 0;
}

} // namespace chrome::audio
