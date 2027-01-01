#pragma once

#include "audio/audio_engine.h"
#include "engine/jvm_vulkan_scene.h"
#include "input/runtime_input.h"
#include "jvm/jni_bridge.h"
#include "jvm/jvm_host.h"
#include "platform/app_window.h"
#include "renderer/graphics_debug_overlay.h"
#include "renderer/vulkan_renderer.h"
#include "script/game_config.h"
#include "script/game_settings.h"
#include "script/video_settings.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace chrome::engine {

struct GameInitOptions {
    std::filesystem::path gameDir;
    std::vector<std::string> cmdArgs;
    bool isDedicated = false;
    bool forceWindowed = false;
    bool hiddenWindow = false;
    renderer::LightingMode lightingMode = renderer::LightingMode::Static;
    bool lightingModeExplicit = false;
};

// x86 counterpart: CGame (sizeof == 0xEF0, vtable PTR_LAB_102a7d68)
// 100% driven by code.pak (ChromeGame) on 64-bit JVM (RE-028 / Option A)
// SRC: ChromeEngine2.c:234664-237965 (CreateGame, CGame::Tick)
class CGame {
public:
    CGame() = default;
    virtual ~CGame();

    virtual bool Initialize();
    bool Initialize(const GameInitOptions& options, std::string& outError);
    virtual bool Tick();
    virtual void Destroy();

    void SetGameName(const std::string& name);
    void SetScreenParams(int32_t width, int32_t height, int32_t bpp, bool windowed);
    void GoDedicatedServer();
    // SRC: ChromeEngine2.c:239290-239560, JavaChromeEngine/Game.java:132-135 (Game::TakeScreenshot)
    void RequestScreenshot(const std::string& customFileName = {});

    bool IsGameInEditor() const { return editorMode_; }
    bool IsDedicatedServer() const { return dedicatedServer_; }
    const std::string& GameName() const { return gameName_; }
    const std::string& LastError() const { return lastError_; }
    uint32_t GameHandle() const { return gameHandle_; }
    uint64_t FramesRendered() const { return framesRendered_; }

    const script::RuntimeVideoSettings& VideoSettings() const { return videoSettings_; }
    const script::RuntimeAudioSettings& AudioSettings() const { return audioSettings_; }
    const script::RuntimeControlSettings& ControlSettings() const { return controlSettings_; }
    platform::AppWindow& Window() { return window_; }
    renderer::RuntimeVulkanRenderer& VulkanRenderer() { return vkRenderer_; }
    audio::RuntimeAudioEngine& AudioEngine() { return audioEngine_; }
    input::RuntimeInput& Input() { return input_; }
    JvmVulkanSceneManager& SceneManager() { return sceneManager_; }

private:
    void HandleSdlEvent(const SDL_Event& ev);
    void RenderCurrentFrame();
    void SavePendingScreenshot();
    void WriteScreenshotSidecar(const std::filesystem::path& imagePath, uint32_t width, uint32_t height) const;
    std::filesystem::path AllocateNextScreenshotPath(const std::string& customFileName);
    void AppendDiagnosticLog(const std::string& line) const;
    void OnWindowActivate(bool active);
    void OnWindowResize(int32_t width, int32_t height);

    std::filesystem::path gameDir_;
    script::RuntimeVideoSettings videoSettings_{};
    script::RuntimeAudioSettings audioSettings_{};
    script::RuntimeControlSettings controlSettings_{};
    platform::AppWindow window_{};
    renderer::RuntimeVulkanRenderer vkRenderer_{};
    renderer::GraphicsDebugOverlay graphicsOverlay_{};
    audio::RuntimeAudioEngine audioEngine_{};
    input::RuntimeInput input_{};
    JvmVulkanSceneManager sceneManager_{};

    uint32_t gameHandle_ = 0;
    uint64_t framesRendered_ = 0;
    uint32_t screenshotCounter_ = 0;
    bool screenshotPending_ = false;
    bool screenshotScaleThumbnail_ = false; // SRC: ChromeEngine2.c:241657 (LAB_101cee30), 238987-238995 (CGame+0x793 -> FUN_101d03e0:239511 512x256)
    std::string pendingScreenshotPath_;
    bool hiddenWindow_ = false;
    bool exitRequested_ = false;
    bool editorMode_ = false;
    bool dedicatedServer_ = false;
    bool initialized_ = false;

    std::chrono::steady_clock::time_point lastTickTime_{};
    bool hasLastTickTime_ = false;
    float lastFrameDtSec_ = 1.0f / 60.0f;
    float smoothedFps_ = 60.0f;
    float smoothedFrameMs_ = 16.67f;

    // Periodic 2-second performance telemetry accumulator (read-only diagnostics -> logs/chrome64.log).
    // SRC: ChromeEngine2.c:237853-237965 (CGame::Tick -> Simulate -> Render)
    struct PerfWindowAccumulator {
        std::chrono::steady_clock::time_point windowStart{};
        bool active = false;
        uint32_t frames = 0;
        double sumTotalMs = 0.0;
        double maxTotalMs = 0.0;
        double sumSdlMs = 0.0;
        double sumSimMs = 0.0;
        double sumWorld3dMs = 0.0;
        double sumOnFrameMs = 0.0;
        double sumPhysMs = 0.0;
        double sumThMs = 0.0;
        double sumOdeMs = 0.0;
        double sumFxMs = 0.0;
        double sumPostUpdMs = 0.0;
        double sumRenderCbMs = 0.0;
        double sumAudioMs = 0.0;
        double sumRenderTotalMs = 0.0;
        double sumSceneDynMs = 0.0;
        double sumSceneGrassMs = 0.0;
        double sumSceneUiMs = 0.0;
        double sumVkCallMs = 0.0;
        double sumVkAcqMs = 0.0;
        double sumVkRecMs = 0.0;
        double sumVkSubMs = 0.0;
        double sumVkWaitMs = 0.0;
        uint64_t sumDraws3D = 0;
        uint64_t sumTris3D = 0;
        uint64_t sumPipeSw = 0;
        uint64_t sumHudDraws = 0;
        uint64_t sumDynMeshes = 0;
        uint64_t sumSkinnedUpd = 0;
        uint64_t sumGrassQuads = 0;
        uint64_t sumFxQuads = 0;
        uint64_t sumVbUpd = 0;
        uint64_t sumVbBytes = 0;
        uint64_t sumWaitIdle = 0;
        uint64_t sumMeshUploads = 0;
        uint64_t sumControlObjects = 0;
        // Etap 11.2: Shadow pass & local cache counters (docs/re/E11-02-shadow-pipeline-optimization.md §3.4)
        uint64_t sumShadowDrawsOpaque = 0;
        uint64_t sumShadowDrawsAlphaTest = 0;
        uint64_t sumShadowTris = 0;
        uint64_t sumShadowCulledSmall = 0;
        uint64_t sumLocalShadowHits = 0;
        uint64_t sumLocalShadowMisses = 0;
        // E11-03: CPU physics throttling, static FX cache & GeoMipMap terrain LOD telemetry
        // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.3
        uint64_t sumFxStaticTris = 0;
        double sumTerrainLodAvg = 0.0;
        uint64_t sumPhysActive = 0;
        uint64_t sumPhysSteps = 0;
    } perfWindow_{};

    std::vector<std::string> cmdArgs_;
    std::string gameName_ = "Chrome";
    std::string lastError_;
};

bool InitializeGameScript(const script::RuntimeGameIniConfig& gameIni,
                          const std::filesystem::path& gameDir = std::filesystem::current_path(),
                          std::string* outError = nullptr);
void UninitializeGameScript();

jvm::RuntimeJvmHost* GetActiveJvmHost();
jvm::RuntimeJniBridge* GetActiveJniBridge();

} // namespace chrome::engine
