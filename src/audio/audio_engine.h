#pragma once

#include "audio/music_table.h"
#include "audio/ogg_decoder.h"
#include "audio/sound_templates.h"
#include "audio/wav_decoder.h"
#include "script/game_settings.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chrome::audio {

enum class RuntimeWaveChannel : uint8_t {
    Sfx = 0,   // Scaled by fx_volume (CSoundMixer+0x0c)
    Music = 1, // Scaled by cd_volume (PlayMusic convenience bus)
    // SRC: ChromeEngine2.c:230349 (FUN_101c2140 CSoundMixer::SetWaveVolume +0x08),
    //      Original/ChromeEngine2.dll:0x101c340a, 0x101c44fa (CStreamingSoundDS3D uses waveVolume * vol)
    Wave = 2,  // Scaled by wave_volume (GameObject::PlayWave / PlayWaveFromPos)
};

// x64 counterpart of a streaming audio slot in CSoundMixer+0x23C (RE-019)
struct RuntimeAudioStreamSlot {
    int32_t wave_id = 0;                // > 0, unique handle (matching PlayWave)
    RuntimeWaveChannel channel = RuntimeWaveChannel::Music;
    std::string resolved_path;
    bool is_ogg = false;
    bool looping = false;
    int32_t remaining_loops = 0;        // -1 = infinite, 0 = do not repeat, >0 = remaining repeats
    bool paused = false;
    bool eof_reached = false;

    float base_volume = 1.0f;           // 0..1 (SetWaveVolume)
    float fade_volume = 1.0f;           // 0..1 (fade-in / fade-out multiplier)
    float fade_target = 1.0f;
    float fade_speed = 0.0f;            // units per second
    bool stop_after_fade = false;

    double duration_sec = 0.0;
    double current_time_sec = 0.0;
    uint64_t total_frames = 0;
    uint64_t current_frame = 0;

    uint32_t sample_rate = 44100;
    uint16_t channels = 2;

    // 64-bit runtime backend handles (strictly Runtime*, never read from disk)
    void* sdl_stream = nullptr;         // SDL_AudioStream*
    std::unique_ptr<RuntimeOggStream> ogg_stream;
    std::shared_ptr<const RuntimeDecodedPcm> wav_pcm;
    uint64_t wav_cursor_frame = 0;
};

// x64 listener orientation matching Chrome's RH Y-up camera basis (RE-020)
struct RuntimeAudioListener {
    float pos[3]     = {0.0f, 0.0f, 0.0f};
    float forward[3] = {0.0f, 0.0f, -1.0f};
    float up[3]      = {0.0f, 1.0f, 0.0f};
    float right[3]   = {1.0f, 0.0f, 0.0f};
};

// x64 counterpart of an active 3D voice in CSoundEffectDS3D (RE-020)
struct RuntimeSound3DVoice {
    int32_t sound_id = 0;         // > 0, handle for AttachSound / StopSound / SetSoundFreq
    bool is_3d = true;            // false for 2D / UI
    bool looping = false;
    // SRC: ChromeEngine2.c:230849 (FUN_101c28a0: bit 0x80000000 auto-reaps fire-and-forget PlaySound only;
    //      attached sounds from FUN_1005fe50/ff30 survive Stop() during MuteAllSounds)
    bool auto_reap = true;
    bool paused = false;
    bool playing = true;

    float pos[3] = {0.0f, 0.0f, 0.0f};
    float min_distance = 2000.0f;
    float max_distance = 10000.0f;
    float base_volume = 1.0f;     // 0..1 (SetSoundVolume)
    float freq_ratio = 1.0f;      // 0.25..4.0 (SetSoundFreq)

    // Last computed 3D spatial parameters (inspectable in CLI tests)
    float last_distance = 0.0f;
    float last_attenuation = 1.0f;
    float last_pan = 0.0f;        // -1 (left) .. +1 (right)
    float last_gain_left = 0.0f;
    float last_gain_right = 0.0f;

    // Playback cursor in decoded PCM buffer (linear interpolation for freq_ratio)
    std::shared_ptr<const RuntimeDecodedPcm> pcm;
    double cursor_frame = 0.0;
};

// Native 64-bit audio engine built on SDL3 Audio + WAV PCM + stb_vorbis OGG (RE-019)
class RuntimeAudioEngine {
public:
    RuntimeAudioEngine() = default;
    ~RuntimeAudioEngine();

    RuntimeAudioEngine(const RuntimeAudioEngine&) = delete;
    RuntimeAudioEngine& operator=(const RuntimeAudioEngine&) = delete;

    bool Initialize(const std::filesystem::path& gameDir,
                    const script::RuntimeAudioSettings& settings,
                    std::string& outError);
    void Shutdown();

    bool IsInitialized() const { return initialized_; }
    bool HasAudioDevice() const { return audioDeviceId_ != 0; }

    // Feeds streaming OGG/WAV buffers, updates fades, and reaps finished one-shots.
    void Tick(float dtSeconds);

    // Resolves a relative/raw audio path following CSoundMixer rules (FUN_101c2470 + FUN_101c26a0):
    // strips leading ./\, tries exact, .wav/.ogg swap, and Data/Sounds/Others/<name><ext>.
    std::filesystem::path ResolveAudioPath(std::string_view rawPath,
                                           bool allowDefaultFallback = false) const;

    // Buffered 2D SFX / UI sound playback (GameObject::PlaySound)
    bool PlaySound2D(std::string_view path, float volume = 1.0f);

    // --- 3D World Audio API (RE-020) ---
    bool LoadSoundTemplates(const std::filesystem::path& iniPath, std::string& outError);
    bool LoadSoundTemplates(std::string_view relPath, std::string& outError);
    void SetDefaultSoundRanges(float minDist, float maxDist);
    const RuntimeSoundTemplateTable& SoundTemplates() const { return soundTemplates_; }

    void SetListener(const float pos[3], const float forward[3], const float up[3]);
    const RuntimeAudioListener& Listener() const { return listener_; }

    // Plays a one-shot 3D sound at world position pos (returns voice id > 0 or 0 if culled/failed).
    int32_t PlaySound3D(std::string_view path,
                        const float pos[3],
                        float volume = 1.0f,
                        float minDist = -1.0f,
                        float maxDist = -1.0f);

    // Attaches a 3D sound (looping by default) returning a persistent sound_id for position/freq updates.
    // Managed attached voices (auto_reap=false) survive StopSound3D() until explicit DetachSound3D().
    int32_t AttachSound3D(std::string_view path,
                          const float pos[3],
                          bool looping = true,
                          float volume = 1.0f,
                          float minDist = -1.0f,
                          float maxDist = -1.0f,
                          bool autoReap = false);

    void DetachSound3D(int32_t soundId);
    void DetachAllSounds3D();
    // Stops all non-looping (one-shot) 3D voices without interrupting menu music streams
    // SRC: ChromeEngine2.c:230913-230985 (FUN_101c2a00 CSoundMixer::LoadMixerState)
    void StopAllOneShot3DVoices();
    void SetSoundPos3D(int32_t soundId, const float pos[3]);
    void SetSoundVolume3D(int32_t soundId, float volume);
    void SetSoundFreq3D(int32_t soundId, float freqRatio);
    void StopSound3D(int32_t soundId);
    void PlaySound3DById(int32_t soundId);
    bool IsSound3DPlaying(int32_t soundId) const;
    void PurgeSound(std::string_view path);

    void SetWorld3DPaused(bool paused);
    bool IsWorld3DPaused() const { return world3dPaused_; }

    // EAX reverb environment stub (deferred past RE-020)
    void SetSoundEnvironment(int32_t envId);

    // Software stereo float32 mixer for 3D voices (also callable directly in CLI tests)
    size_t Mix3DVoices(float* outInterleavedStereo, size_t numFrames);
    void UpdateAll3DVoiceSpatialParams();

    // Streaming wave / music playback (GameObject::PlayWave / PlayWaveFromPos)
    int32_t PlayWave(std::string_view path,
                     RuntimeWaveChannel channel = RuntimeWaveChannel::Music,
                     int32_t loops = 1,
                     float fadeInSec = 0.0f);
    int32_t PlayWaveFromPos(std::string_view path,
                            uint64_t pcmFramePos,
                            RuntimeWaveChannel channel = RuntimeWaveChannel::Music,
                            int32_t loops = 1,
                            float fadeInSec = 0.0f);

    void StopWave(int32_t waveId, float fadeOutSec = 0.0f);
    void PauseWave(int32_t waveId);
    void UnPauseWave(int32_t waveId);
    bool IsPlayingWave(int32_t waveId) const;
    bool IsWavePaused(int32_t waveId) const;
    void SetWaveVolume(int32_t waveId, float volume);
    float GetWaveVolume(int32_t waveId) const;
    float GetWaveDuration(int32_t waveId) const;
    float GetWaveDuration(std::string_view path) const;
    int64_t GetPlayingWavePos(int32_t waveId) const;
    // SRC: Original/ChromeEngine2.dll:0x100bdeb0 (SetPlayingWavePos), 0x101c42b0 (COggStreamingSoundDS3D::SetPos)
    void SetPlayingWavePos(int32_t waveId, uint64_t pcmFramePos);
    int64_t GetPlayingWaveLen(int32_t waveId) const;
    double GetPlayingWaveTimePos(int32_t waveId) const;

    // Convenience global music alias (GameObject::PlayMusic / StopMusic)
    int32_t PlayMusic(std::string_view path, int32_t loops = -1, float fadeInSec = 0.0f);
    void StopMusic(float fadeOutSec = 0.0f);
    int32_t ActiveMusicWaveId() const { return activeMusicWaveId_; }

    // External PCM streaming bus for video playback (RE-021: AVI audio track -> SDL3 Audio)
    int32_t CreateExternalPcmStream(uint32_t sampleRate, uint16_t channels, float volume = 1.0f);
    bool PushExternalPcmS16(int32_t streamId, const int16_t* interleavedSamples, size_t sampleCount);
    void DestroyExternalPcmStream(int32_t streamId);
    int32_t GetExternalPcmQueuedBytes(int32_t streamId) const;

    // Settings & global mute (Data/AudioSettings.scr + ChromeAudioMenu live sliders)
    void ApplySettings(const script::RuntimeAudioSettings& settings);
    const script::RuntimeAudioSettings& Settings() const { return settings_; }
    void SetMuted(bool muted);
    bool IsMuted() const { return muted_; }

    // Serializable CSoundMixer state (5x 4 B: +0x21c..+0x22c, doppler <= 0 -> 0.1f guard)
    // SRC: ChromeEngine2.c:230913-230985 (FUN_101c29a0, FUN_101c2a00, FUN_101c2a70, FUN_101c2b00)
    struct RuntimeMixerSaveState {
        float sfxVolume = 1.0f;
        float musicVolume = 1.0f;
        float dopplerFactor = 1.0f;
        float rolloffFactor = 1.0f;
        float distanceFactor = 1.0f;
    };
    RuntimeMixerSaveState GetMixerSaveState() const;
    void ApplyMixerSaveState(const RuntimeMixerSaveState& state);

    // Perceptual loudness curve matching DirectSound dB slider feel (RE-019 §2.2)
    static float ComputePerceptualGain(float linear01);

    // Inspection helpers for CLI testing
    size_t ActiveStreamCount() const { return streams_.size(); }
    size_t ActiveOneShotCount() const { return oneShots_.size(); }
    size_t Active3DVoiceCount() const { return voices3d_.size(); }
    const RuntimeSound3DVoice* FindVoice3D(int32_t soundId) const;
    size_t CachedSfxCount() const { return pcmCache_.size(); }
    float GetEffectiveStreamGain(int32_t waveId) const;
    uint32_t MixSampleRate() const { return mixSampleRate_; }

    // Music table loaded from Data/Music.scr
    RuntimeMusicTable& MusicTable() { return musicTable_; }
    const RuntimeMusicTable& MusicTable() const { return musicTable_; }

private:
    struct OneShotSlot {
        void* sdl_stream = nullptr; // SDL_AudioStream*
        float base_volume = 1.0f;
        float remaining_sec = 0.0f;
    };

    struct ExternalPcmSlot {
        int32_t id = 0;
        void* sdl_stream = nullptr; // SDL_AudioStream*
        float base_volume = 1.0f;
        uint32_t sample_rate = 44100;
        uint16_t channels = 2;
    };

    std::shared_ptr<const RuntimeDecodedPcm> LoadOrGetCachedPcm(const std::filesystem::path& resolvedPath);
    RuntimeAudioStreamSlot* FindStream(int32_t waveId);
    const RuntimeAudioStreamSlot* FindStream(int32_t waveId) const;
    RuntimeSound3DVoice* FindVoice3DMutable(int32_t soundId);
    void UpdateVoiceSpatialParams(RuntimeSound3DVoice& voice) const;
    void PumpWorld3DMixer(float dtSeconds);
    void DestroyStreamSlot(RuntimeAudioStreamSlot& slot);
    void PumpStreamSlot(RuntimeAudioStreamSlot& slot);
    float ComputeSlotGain(const RuntimeAudioStreamSlot& slot) const;
    float ComputeSfxGain(float perSoundVolume) const;
    void RefreshAllStreamGains();
    bool IsAudioEnabled() const;

    std::filesystem::path gameDir_;
    script::RuntimeAudioSettings settings_{};
    RuntimeMusicTable musicTable_{};
    RuntimeSoundTemplateTable soundTemplates_{};
    RuntimeAudioListener listener_{};

    uint32_t audioDeviceId_ = 0; // SDL_AudioDeviceID
    uint32_t mixSampleRate_ = 44100;
    void* world3dStream_ = nullptr; // SDL_AudioStream* (F32 stereo master bus for 3D voices)
    bool sdlAudioInitialized_ = false;
    bool initialized_ = false;
    bool muted_ = false;
    bool world3dPaused_ = false;

    int32_t nextWaveId_ = 1;
    int32_t nextSound3DId_ = 1;
    int32_t nextExternalPcmId_ = 1;
    int32_t activeMusicWaveId_ = 0;

    std::vector<RuntimeAudioStreamSlot> streams_;
    std::vector<OneShotSlot> oneShots_;
    std::vector<ExternalPcmSlot> externalPcmStreams_;
    std::vector<RuntimeSound3DVoice> voices3d_;
    std::unordered_map<std::string, std::shared_ptr<const RuntimeDecodedPcm>> pcmCache_;
    std::vector<int16_t> decodeScratch_;
    std::vector<float> mix3dScratch_;
    RuntimeMixerSaveState mixerState_{};
};

} // namespace chrome::audio
