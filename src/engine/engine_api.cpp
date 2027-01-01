#include "engine/engine_api.h"

#include "assets/texture_decoder.h"
#include "core/diagnostics.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace chrome::engine {

namespace {

std::unique_ptr<jvm::RuntimeJvmHost> g_jvmHost;
std::unique_ptr<jvm::RuntimeJniBridge> g_jniBridge;
std::string g_gameClassName = "ChromeGame";

int32_t MapSdlMouseButtonToChrome(uint8_t sdlButton) {
    // SRC: JavaChromeEngine/Enums/EMouse.java (0=LMB, 1=RMB, 2=MMB)
    switch (sdlButton) {
        case SDL_BUTTON_LEFT:   return 0;
        case SDL_BUTTON_RIGHT:  return 1;
        case SDL_BUTTON_MIDDLE: return 2;
        case SDL_BUTTON_X1:     return 3;
        case SDL_BUTTON_X2:     return 4;
        default:                return -1;
    }
}

} // namespace

bool InitializeGameScript(const script::RuntimeGameIniConfig& gameIni,
                          const std::filesystem::path& gameDir,
                          std::string* outError) {
    // SRC: ChromeEngine2.c:234664, RE-002 / RE-024 / RE-028 Section 5.1
    UninitializeGameScript();

    g_gameClassName = gameIni.javaGameClassName.empty() ? "ChromeGame" : gameIni.javaGameClassName;

    auto host = std::make_unique<jvm::RuntimeJvmHost>();
    jvm::JvmHostConfig jvmCfg;
    jvmCfg.gameDir = gameDir;
    jvmCfg.javaClassesDir = gameIni.javaClasses.empty() ? "Java" : gameIni.javaClasses;
    jvmCfg.javaClassesPacked = gameIni.javaClassesPacked.empty() ? "code" : gameIni.javaClassesPacked;
    jvmCfg.packedMode = true;

    std::string err;
    jvm::JvmNativeCallbacks hostCbs{};
    if (!host->Initialize(jvmCfg, hostCbs, err)) {
        if (outError) *outError = err;
        return false;
    }

    auto bridge = std::make_unique<jvm::RuntimeJniBridge>();
    jvm::JniBridgeConfig bridgeCfg;
    bridgeCfg.gameDir = gameDir;
    bridgeCfg.invokeLevelLifecycleCallbacks = true;
    bridgeCfg.instantiateLevelObjects = true;

    jvm::JniBridgeCallbacks cbs{};
    if (!bridge->Initialize(host->GetEnv(), bridgeCfg, cbs, err)) {
        host->Shutdown();
        if (outError) *outError = err;
        return false;
    }

    g_jvmHost = std::move(host);
    g_jniBridge = std::move(bridge);
    return true;
}

void UninitializeGameScript() {
    if (g_jniBridge) {
        g_jniBridge->Shutdown();
        g_jniBridge.reset();
    }
    if (g_jvmHost) {
        g_jvmHost->Shutdown();
        g_jvmHost.reset();
    }
}

jvm::RuntimeJvmHost* GetActiveJvmHost() {
    return g_jvmHost.get();
}

jvm::RuntimeJniBridge* GetActiveJniBridge() {
    return g_jniBridge.get();
}

CGame::~CGame() {
    Destroy();
}

bool CGame::Initialize() {
    GameInitOptions opts;
    opts.gameDir = std::filesystem::current_path();
    std::string err;
    return Initialize(opts, err);
}

bool CGame::Initialize(const GameInitOptions& options, std::string& outError) {
    // SRC: ChromeEngine2.c:237458-237565 (CGame::Initialize), RE-028 Section 5.1
    Destroy();

    gameDir_ = options.gameDir.empty() ? std::filesystem::current_path() : options.gameDir;
    cmdArgs_ = options.cmdArgs;
    dedicatedServer_ = options.isDedicated;
    hiddenWindow_ = options.hiddenWindow;
    exitRequested_ = false;
    lastError_.clear();

    // Reset session diagnostic log on interactive game startup (never write inside READ-ONLY Original during headless tests)
    if (!hiddenWindow_ && !gameDir_.empty()) {
        chrome::diag::InitLogFile(gameDir_ / "logs" / "chrome64.log", true);
    }

    // Load initial user settings from Data/*.scr
    std::string cfgErr;
    script::LoadVideoSettings(gameDir_ / "Data" / "VideoSettings.scr", videoSettings_, cfgErr);
    script::LoadAudioSettings(gameDir_ / "Data" / "AudioSettings.scr", audioSettings_, cfgErr);
    script::LoadControlSettings(gameDir_ / "Data" / "UserControls.scr", controlSettings_, cfgErr);

    if (options.forceWindowed) {
        videoSettings_.fullscreen = false;
    }

    // Initialize Audio Engine (best-effort; headless machines without audio device can continue)
    std::string audioErr;
    audioEngine_.Initialize(gameDir_, audioSettings_, audioErr);

    // Wire JVM bridge & create ChromeGame object
    if (!g_jniBridge || !g_jniBridge->IsInitialized()) {
        outError = "CGame::Initialize requires InitializeGameScript() first.";
        lastError_ = outError;
        return false;
    }

    g_jniBridge->SetAudioEngine(&audioEngine_);

    // Load Data/LocalizedStrings.scr at engine startup (SRC: ChromeEngine2.c:13382-13409, FUN_10008380, called at :237441)
    g_jniBridge->LoadLocalizedStrings(gameDir_ / "Data" / "LocalizedStrings.scr", cfgErr);

    // Wire callbacks before OnPreInitialize so Java can set screen params / game name
    auto& cbs = g_jniBridge->Callbacks();
    cbs.onSetScreenParams = [this](int32_t w, int32_t h, int32_t bpp, bool windowed) {
        SetScreenParams(w, h, bpp, windowed);
    };
    cbs.onSetGameName = [this](const std::string& name) {
        SetGameName(name);
    };
    cbs.onGoDedicatedServer = [this]() {
        GoDedicatedServer();
    };
    cbs.onIsGameInEditor = [this]() {
        return editorMode_;
    };
    cbs.onForceRender = [this]() {
        // SRC: RE-028 Section 3 Invariant #3 (keep Windows responsive during LoadModule)
        SDL_PumpEvents();
        RenderCurrentFrame();
    };
    cbs.onExitGame = [this]() {
        exitRequested_ = true;
    };
    cbs.onModuleDestroyed = [this](uint32_t modHandle) {
        // SRC: RE-028 Section 3 Invariant #2 (free GPU resources on module unload)
        if (!dedicatedServer_ && !hiddenWindow_) {
        SDL_ShowCursor();
    }
    if (vkRenderer_.IsInitialized()) {
            sceneManager_.DestroyModuleScene(modHandle, vkRenderer_);
        }
    };
    cbs.onGetKeyState = [this](int32_t dikCode) {
        return input_.GetKeyState(dikCode);
    };
    cbs.onTakeScreenshot = [this](const std::string& customFileName) {
        // SRC: ChromeEngine2.c:241597-241657, JavaChromeEngine/Game.java:132-135
        RequestScreenshot(customFileName);
    };

    // Create ChromeGame in JVM and call OnPreInitialize(String[])
    // SRC: JavaChromeGame/ChromeGame.java:88-230, ChromeEngine2.c:237458
    gameHandle_ = g_jniBridge->CreateJavaObject(g_gameClassName, false, 0, outError);
    if (gameHandle_ == 0) {
        lastError_ = outError;
        return false;
    }
    g_jniBridge->MutableGameState().gameHandle = gameHandle_;
    g_jniBridge->MutableGameState().screenWidth = videoSettings_.width;
    g_jniBridge->MutableGameState().screenHeight = videoSettings_.height;
    g_jniBridge->MutableGameState().screenBpp = videoSettings_.bpp;
    g_jniBridge->MutableGameState().windowed = !videoSettings_.fullscreen;

    // Sync loaded VideoSettings.scr values to JNI bridge getters (ChromeVideoMenu.SetButton)
    // SRC: ChromeEngine2.c:244150-244230 (CVideoSettings::Load),
    //      JavaChromeEngine/Enums/EFilteringModes.java:8-13
    g_jniBridge->videoGamma_ = videoSettings_.gamma;
    script::ApplyGammaRamp(videoSettings_);
    g_jniBridge->videoShadows_ = static_cast<int32_t>(videoSettings_.shadows);
    g_jniBridge->videoTextureQuality_ = static_cast<int32_t>(videoSettings_.textureQuality);
    g_jniBridge->videoTextureBpp_ = videoSettings_.texBpp;
    switch (videoSettings_.filtering) {
        case script::FilteringMode::NoFiltering:          g_jniBridge->videoTextureFiltering_ = 0x01; break;
        case script::FilteringMode::BilinearNoMipmaps:    g_jniBridge->videoTextureFiltering_ = 0x02; break;
        case script::FilteringMode::Bilinear:             g_jniBridge->videoTextureFiltering_ = 0x80; break;
        case script::FilteringMode::Trilinear:            g_jniBridge->videoTextureFiltering_ = 0x81; break;
        case script::FilteringMode::Anisotropic:          g_jniBridge->videoTextureFiltering_ = 0x82; break;
        case script::FilteringMode::AnisotropicTrilinear: g_jniBridge->videoTextureFiltering_ = 0x83; break;
        default:                                          g_jniBridge->videoTextureFiltering_ = 0x81; break;
    }
    g_jniBridge->videoMaterialQuality_ = videoSettings_.materialQuality;
    g_jniBridge->videoFxQuality_ = videoSettings_.fxQuality;
    g_jniBridge->videoLightmapEnable_ = videoSettings_.lightmaps;

    g_jniBridge->InvokeGamePreInitialize(gameHandle_, cmdArgs_);

    if (!dedicatedServer_) {
        platform::AppWindowOptions winCfg;
        winCfg.title = gameName_;
        winCfg.width = std::max(640, g_jniBridge->GameState().screenWidth);
        winCfg.height = std::max(480, g_jniBridge->GameState().screenHeight);
        winCfg.fullscreen = !g_jniBridge->GameState().windowed && !options.forceWindowed;
        winCfg.forceWindowed = options.forceWindowed;
        winCfg.hidden = hiddenWindow_;
        winCfg.enableVulkan = true;

        if (!window_.Create(winCfg, outError)) {
            lastError_ = outError;
            return false;
        }

        if (!vkRenderer_.InitializeWithSdlWindow(window_.GetHandle(),
                                                 static_cast<uint32_t>(std::max(1, window_.PixelWidth())),
                                                 static_cast<uint32_t>(std::max(1, window_.PixelHeight())),
                                                 outError)) {
            lastError_ = outError;
            return false;
        }
        renderer::LightingMode initMode = options.lightingMode;
        renderer::GraphicsEnhancementParams initParams{};
        if (!hiddenWindow_ && !gameDir_.empty()) {
            const std::filesystem::path gfxIni = gameDir_ / "chrome64_graphics.ini";
            if (renderer::GraphicsDebugOverlay::LoadPresetIni(gfxIni, initMode, initParams)) {
                if (options.lightingModeExplicit) {
                    initMode = options.lightingMode;
                }
                AppendDiagnosticLog("[GraphicsStudio] Loaded preset from " + gfxIni.string());
            }
        }
        vkRenderer_.SetLightingMode(initMode);
        vkRenderer_.SetGraphicsParams(initParams);
        AppendDiagnosticLog(std::string("[Lighting] Initial mode: ") +
                            (initMode == renderer::LightingMode::Dynamic ? "Dynamic" : "Static"));
        // Keep Windows message queue responsive during heavy 3D scene GPU uploads
        // SRC: ChromeEngine2.c:237853-237900 (CGame::Tick / PeekMessageA), RE-028 Section 3 Invariant #3
        sceneManager_.SetPumpEventsCallback([this]() {
            if (!dedicatedServer_) {
                SDL_PumpEvents();
            }
        });
        // Hide OS cursor while game window is active (Chrome draws its own cursor sprite)
        // SRC: ChromeEngine2.c:239854 (ShowCursor(0)), 244658
        if (!hiddenWindow_) {
            SDL_HideCursor();
        }
    }

    // Call ChromeGame.OnInitialize() — Java launches MovieModule / ChromeMenuModule
    // SRC: ChromeEngine2.c:237559, JavaChromeGame/ChromeGame.java:140-230
    g_jniBridge->InvokeGameInitialize(gameHandle_);

    lastTickTime_ = std::chrono::steady_clock::now();
    hasLastTickTime_ = true;
    initialized_ = true;
    return true;
}

bool CGame::Tick() {
    // SRC: ChromeEngine2.c:237853-237965 (CGame::Tick -> Simulate -> Render)
    if (!initialized_ || !g_jniBridge) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    float dtSec = 1.0f / 60.0f;
    if (hasLastTickTime_) {
        dtSec = std::chrono::duration<float>(now - lastTickTime_).count();
        dtSec = std::clamp(dtSec, 0.0001f, 0.1f);
    }
    lastTickTime_ = now;
    hasLastTickTime_ = true;
    lastFrameDtSec_ = dtSec;
    const float instMs = dtSec * 1000.0f;
    const float instFps = (dtSec > 0.0001f) ? (1.0f / dtSec) : 60.0f;
    smoothedFrameMs_ = smoothedFrameMs_ * 0.90f + instMs * 0.10f;
    smoothedFps_ = smoothedFps_ * 0.90f + instFps * 0.10f;

    vkRenderer_.BeginFramePerfCounters();

    if (!dedicatedServer_) {
        // SRC: ChromeEngine2.c:9626-9672 (DirectInput8 relative mouse axis mode during gameplay look)
        if (!hiddenWindow_ && window_.GetHandle() != nullptr) {
            const bool wantRelative =
                !graphicsOverlay_.IsOpen() && window_.IsActive() && g_jniBridge->HasMouseAxisListeners();
            if (SDL_GetWindowRelativeMouseMode(window_.GetHandle()) != wantRelative) {
                SDL_SetWindowRelativeMouseMode(window_.GetHandle(), wantRelative);
            }
            if (graphicsOverlay_.IsOpen() && !SDL_CursorVisible()) {
                SDL_ShowCursor();
            }
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            HandleSdlEvent(ev);
        }
    }
    const auto tAfterSdl = std::chrono::steady_clock::now();

    if (exitRequested_ || g_jniBridge->IsExitRequested()) {
        return false;
    }

    g_jniBridge->TickGame(dtSec);
    const auto tAfterSim = std::chrono::steady_clock::now();

    if (exitRequested_ || g_jniBridge->IsExitRequested()) {
        return false;
    }

    RenderCurrentFrame();
    const auto tAfterRender = std::chrono::steady_clock::now();

    if (!hiddenWindow_ && !dedicatedServer_) {
        if (!perfWindow_.active) {
            perfWindow_.windowStart = now;
            perfWindow_.active = true;
        }
        const double totalMs = std::chrono::duration<double, std::milli>(tAfterRender - now).count();
        const double sdlMs = std::chrono::duration<double, std::milli>(tAfterSdl - now).count();
        const double simMs = std::chrono::duration<double, std::milli>(tAfterSim - tAfterSdl).count();
        const double renderMs = std::chrono::duration<double, std::milli>(tAfterRender - tAfterSim).count();
        const auto& sp = g_jniBridge->GameState().lastSimPerf;
        const auto& scp = sceneManager_.LastFramePerfStats();
        const auto& vkp = vkRenderer_.LastFramePerfStats();

        ++perfWindow_.frames;
        perfWindow_.sumTotalMs += totalMs;
        if (totalMs > perfWindow_.maxTotalMs) perfWindow_.maxTotalMs = totalMs;
        perfWindow_.sumSdlMs += sdlMs;
        perfWindow_.sumSimMs += simMs;
        perfWindow_.sumWorld3dMs += sp.world3dMs;
        perfWindow_.sumOnFrameMs += sp.onFrameMs;
        perfWindow_.sumPhysMs += sp.physicsMs;
        perfWindow_.sumThMs += sp.timeHandlerMs;
        perfWindow_.sumOdeMs += sp.odeMs;
        perfWindow_.sumFxMs += sp.fxMs;
        perfWindow_.sumPostUpdMs += sp.postUpdateMs;
        perfWindow_.sumRenderCbMs += sp.renderCbMs;
        perfWindow_.sumAudioMs += sp.audioMs;
        perfWindow_.sumRenderTotalMs += renderMs;
        perfWindow_.sumSceneDynMs += scp.dynMeshMs;
        perfWindow_.sumSceneGrassMs += scp.grassMs;
        perfWindow_.sumSceneUiMs += scp.uiTexMs;
        perfWindow_.sumVkCallMs += scp.vkCallMs;
        perfWindow_.sumVkAcqMs += vkp.acquireMs;
        perfWindow_.sumVkRecMs += vkp.recordMs;
        perfWindow_.sumVkSubMs += vkp.submitMs;
        perfWindow_.sumVkWaitMs += vkp.waitFenceMs;
        perfWindow_.sumDraws3D += vkp.drawCalls3D;
        perfWindow_.sumTris3D += vkp.triangles3D;
        perfWindow_.sumPipeSw += vkp.pipelineSwitches3D;
        perfWindow_.sumHudDraws += vkp.hudDrawCalls;
        perfWindow_.sumDynMeshes += scp.dynMeshEntries;
        perfWindow_.sumSkinnedUpd += scp.skinnedUpdates;
        perfWindow_.sumGrassQuads += scp.grassQuads;
        perfWindow_.sumFxQuads += scp.fxQuads3D;
        perfWindow_.sumVbUpd += vkp.vbUpdates;
        perfWindow_.sumVbBytes += vkp.vbUpdateBytes;
        perfWindow_.sumWaitIdle += vkp.waitIdleCalls;
        perfWindow_.sumMeshUploads += vkp.meshUploads;
        perfWindow_.sumControlObjects += sp.controlObjectCount;
        // Etap 11.2: Shadow pipeline & local shadow cache telemetry
        // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §3.4
        perfWindow_.sumShadowDrawsOpaque += vkp.shadowDrawsOpaque;
        perfWindow_.sumShadowDrawsAlphaTest += vkp.shadowDrawsAlphaTest;
        perfWindow_.sumShadowTris += vkp.shadowTris;
        perfWindow_.sumShadowCulledSmall += vkp.shadowCulledSmall;
        perfWindow_.sumLocalShadowHits += vkp.localShadowCacheHits;
        perfWindow_.sumLocalShadowMisses += vkp.localShadowCacheMisses;
        // E11-03: CPU physics throttling, static FX cache & GeoMipMap terrain LOD telemetry
        // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.3
        perfWindow_.sumFxStaticTris += scp.fxStaticTris;
        perfWindow_.sumTerrainLodAvg += static_cast<double>(scp.terrainLodAvg);
        perfWindow_.sumPhysActive += sp.physActiveCount;
        perfWindow_.sumPhysSteps += sp.physStepCount;

        const double winSec = std::chrono::duration<double>(tAfterRender - perfWindow_.windowStart).count();
        if (winSec >= 2.0 && perfWindow_.frames > 0u) {
            const double invN = 1.0 / static_cast<double>(perfWindow_.frames);
            const double fps = static_cast<double>(perfWindow_.frames) / winSec;
            const double sceneCpuMs = std::max(0.0, (perfWindow_.sumRenderTotalMs - perfWindow_.sumVkCallMs) * invN);
            char line1[512] = {};
            std::snprintf(
                line1, sizeof(line1),
                "fps=%.1f frame=%.1fms (max=%.1f) | sdl=%.1f sim=%.1f (w3d=%.1f onf=%.1f phys=%.1f th=%.1f ode=%.1f fx=%.1f post=%.1f rcb=%.1f aud=%.1f) | scCpu=%.1f (dyn=%.1f grass=%.1f ui=%.1f) | vk=%.1f (acq=%.1f rec=%.1f sub=%.1f wait=%.1f)",
                fps,
                perfWindow_.sumTotalMs * invN,
                perfWindow_.maxTotalMs,
                perfWindow_.sumSdlMs * invN,
                perfWindow_.sumSimMs * invN,
                perfWindow_.sumWorld3dMs * invN,
                perfWindow_.sumOnFrameMs * invN,
                perfWindow_.sumPhysMs * invN,
                perfWindow_.sumThMs * invN,
                perfWindow_.sumOdeMs * invN,
                perfWindow_.sumFxMs * invN,
                perfWindow_.sumPostUpdMs * invN,
                perfWindow_.sumRenderCbMs * invN,
                perfWindow_.sumAudioMs * invN,
                sceneCpuMs,
                perfWindow_.sumSceneDynMs * invN,
                perfWindow_.sumSceneGrassMs * invN,
                perfWindow_.sumSceneUiMs * invN,
                perfWindow_.sumVkCallMs * invN,
                perfWindow_.sumVkAcqMs * invN,
                perfWindow_.sumVkRecMs * invN,
                perfWindow_.sumVkSubMs * invN,
                perfWindow_.sumVkWaitMs * invN);
            chrome::diag::LogLine("Perf", line1);

            char line2[512] = {};
            int len2 = std::snprintf(
                line2, sizeof(line2),
                "draws3d=%.0f tris3d=%.1fk pipeSw=%.0f hudDraws=%.0f | dyn=%.0f skinUpd=%.1f grassQ=%.0f fxQ=%.0f fxStTri=%.0f | vbUpd=%.1f (%.0fKB/f) meshUp=%llu waitIdle=%llu | co=%.0f physAct=%.0f physStep=%.1f terrLod=%.2f",
                static_cast<double>(perfWindow_.sumDraws3D) * invN,
                static_cast<double>(perfWindow_.sumTris3D) * invN * 0.001,
                static_cast<double>(perfWindow_.sumPipeSw) * invN,
                static_cast<double>(perfWindow_.sumHudDraws) * invN,
                static_cast<double>(perfWindow_.sumDynMeshes) * invN,
                static_cast<double>(perfWindow_.sumSkinnedUpd) * invN,
                static_cast<double>(perfWindow_.sumGrassQuads) * invN,
                static_cast<double>(perfWindow_.sumFxQuads) * invN,
                static_cast<double>(perfWindow_.sumFxStaticTris) * invN,
                static_cast<double>(perfWindow_.sumVbUpd) * invN,
                static_cast<double>(perfWindow_.sumVbBytes) * invN / 1024.0,
                static_cast<unsigned long long>(perfWindow_.sumMeshUploads),
                static_cast<unsigned long long>(perfWindow_.sumWaitIdle),
                static_cast<double>(perfWindow_.sumControlObjects) * invN,
                static_cast<double>(perfWindow_.sumPhysActive) * invN,
                static_cast<double>(perfWindow_.sumPhysSteps) * invN,
                perfWindow_.sumTerrainLodAvg * invN);
            const uint64_t totalShadowActivity =
                perfWindow_.sumShadowDrawsOpaque + perfWindow_.sumShadowDrawsAlphaTest +
                perfWindow_.sumLocalShadowHits + perfWindow_.sumLocalShadowMisses;
            if (totalShadowActivity > 0u && len2 > 0 && static_cast<size_t>(len2) < sizeof(line2)) {
                // SRC: docs/re/E11-02-shadow-pipeline-optimization.md §3.4
                const uint64_t totalLocalSlots = perfWindow_.sumLocalShadowHits + perfWindow_.sumLocalShadowMisses;
                std::snprintf(
                    line2 + len2, sizeof(line2) - static_cast<size_t>(len2),
                    " | shd(op=%.0f at=%.0f tri=%.1fk cull=%.0f locHit=%.1f/%.1f)",
                    static_cast<double>(perfWindow_.sumShadowDrawsOpaque) * invN,
                    static_cast<double>(perfWindow_.sumShadowDrawsAlphaTest) * invN,
                    static_cast<double>(perfWindow_.sumShadowTris) * invN * 0.001,
                    static_cast<double>(perfWindow_.sumShadowCulledSmall) * invN,
                    static_cast<double>(perfWindow_.sumLocalShadowHits) * invN,
                    static_cast<double>(totalLocalSlots) * invN);
            }
            chrome::diag::LogLine("Perf", line2);

            perfWindow_ = PerfWindowAccumulator{};
            perfWindow_.windowStart = tAfterRender;
            perfWindow_.active = true;
        }
    }
    return true;
}

void CGame::RequestScreenshot(const std::string& customFileName) {
    // SRC: ChromeEngine2.c:241617,241657 (LAB_101cee20 TakeScreenshot()V / LAB_101cee30 TakeScreenshot(String)V),
    //      ChromeEngine2.c:238982-238995 (CGame+0x792/+0x793 -> FUN_101d01c0 full-res / FUN_101d03e0:239511 512x256 thumbnail)
    if (dedicatedServer_ || !vkRenderer_.IsInitialized()) {
        return;
    }
    screenshotPending_ = true;
    screenshotScaleThumbnail_ = !customFileName.empty();
    pendingScreenshotPath_ = customFileName;
    vkRenderer_.RequestNextFrameCapture();
    AppendDiagnosticLog("Screenshot requested (swapchainSupportsTransferSrc=" +
                        std::string(vkRenderer_.SwapchainSupportsTransferSrc() ? "1" : "0") +
                        ", fullscreen=" + std::string(window_.IsFullscreen() ? "1" : "0") + ")");
}

std::filesystem::path CGame::AllocateNextScreenshotPath(const std::string& customFileName) {
    // SRC: ChromeEngine2.c:209873-209960 (GetNextScreenshotName: scans existing files, wraps at 1000)
    // Port note: interactive F12 screenshots are saved as PNG in captures/shot_000.png..shot_999.png.
    if (!customFileName.empty()) {
        std::filesystem::path customPath(customFileName);
        if (!customPath.is_absolute()) {
            customPath = gameDir_ / customPath;
        }
        // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.6 (ensure Save/ parent directory exists)
        if (customPath.has_parent_path()) {
            std::error_code dirEc;
            std::filesystem::create_directories(customPath.parent_path(), dirEc);
        }
        return customPath;
    }

    const std::filesystem::path capDir = gameDir_ / "captures";
    std::error_code ec;
    std::filesystem::create_directories(capDir, ec);

    // Original wrap limit is 1000 (000..999) — SRC: ChromeEngine2.c:209919-209934
    for (uint32_t idx = screenshotCounter_; idx < 1000u; ++idx) {
        char fname[64] = {};
        std::snprintf(fname, sizeof(fname), "shot_%03u.png", idx);
        const std::filesystem::path candidate = capDir / fname;
        if (!std::filesystem::exists(candidate, ec)) {
            screenshotCounter_ = (idx + 1u) < 1000u ? (idx + 1u) : 0u;
            return candidate;
        }
    }
    screenshotCounter_ = 0u;
    return capDir / "shot_000.png";
}

void CGame::AppendDiagnosticLog(const std::string& line) const {
    if (hiddenWindow_ || gameDir_.empty()) {
        return;
    }
    chrome::diag::LogLine("Chrome64", line);
}

void CGame::SavePendingScreenshot() {
    // SRC: ChromeEngine2.c:238982-239000, 239290-239560 (FUN_101d01c0 post-render capture & save)
    if (!screenshotPending_ && !vkRenderer_.HasCapturedFrame()) {
        return;
    }

    uint32_t cw = 0;
    uint32_t ch = 0;
    std::vector<uint8_t> rgba;
    bool gotPixels = vkRenderer_.ConsumeCapturedFrame(cw, ch, rgba);

    // Fallback: if swapchain does not expose VK_IMAGE_USAGE_TRANSFER_SRC_BIT, read back offscreen MRT color target
    if (!gotPixels && screenshotPending_) {
        std::vector<float> colorRgba;
        std::vector<float> normalsRgba;
        std::vector<float> depthBuf;
        std::string rbErr;
        if (vkRenderer_.ReadbackOffscreenTargets(colorRgba, normalsRgba, depthBuf, rbErr) &&
            vkRenderer_.Width() > 0 && vkRenderer_.Height() > 0 &&
            colorRgba.size() >= static_cast<size_t>(vkRenderer_.Width()) * vkRenderer_.Height() * 4u) {
            cw = vkRenderer_.Width();
            ch = vkRenderer_.Height();
            const size_t pxCount = static_cast<size_t>(cw) * ch;
            rgba.resize(pxCount * 4u);
            for (size_t i = 0; i < pxCount; ++i) {
                rgba[i * 4 + 0] = static_cast<uint8_t>(std::clamp(colorRgba[i * 4 + 0], 0.0f, 1.0f) * 255.0f + 0.5f);
                rgba[i * 4 + 1] = static_cast<uint8_t>(std::clamp(colorRgba[i * 4 + 1], 0.0f, 1.0f) * 255.0f + 0.5f);
                rgba[i * 4 + 2] = static_cast<uint8_t>(std::clamp(colorRgba[i * 4 + 2], 0.0f, 1.0f) * 255.0f + 0.5f);
                rgba[i * 4 + 3] = 255u;
            }
            gotPixels = true;
        } else {
            AppendDiagnosticLog("Screenshot capture failed (swapchain & offscreen readback unavailable: " + rbErr + ")");
        }
    }

    const std::string customName = std::move(pendingScreenshotPath_);
    const bool scaleThumbnail = screenshotScaleThumbnail_;
    pendingScreenshotPath_.clear();
    screenshotPending_ = false;
    screenshotScaleThumbnail_ = false;

    if (!gotPixels) {
        return;
    }

    const std::filesystem::path outPath = AllocateNextScreenshotPath(customName);
    std::string ext = outPath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".tga") {
        // SRC: ChromeEngine2.c:239453-239520 (FUN_101d03e0: TakeScreenshot(String) scales to 512x256 via ScaleImage:209699-209770)
        uint32_t outW = cw;
        uint32_t outH = ch;
        const uint8_t* srcRgba = rgba.data();
        std::vector<uint8_t> scaledRgba;
        if (scaleThumbnail && cw > 0 && ch > 0 && (cw != 512u || ch != 256u)) {
            outW = 512u; // 0x200 (SRC: ChromeEngine2.c:239511 FUN_101d03e0 ScaleImage)
            outH = 256u; // 0x100 (SRC: ChromeEngine2.c:239511 FUN_101d03e0 ScaleImage)
            scaledRgba.resize(static_cast<size_t>(outW) * outH * 4u);
            for (uint32_t y = 0; y < outH; ++y) {
                const uint32_t sy = std::min(ch - 1u, static_cast<uint32_t>((static_cast<uint64_t>(y) * ch) / outH));
                for (uint32_t x = 0; x < outW; ++x) {
                    const uint32_t sx = std::min(cw - 1u, static_cast<uint32_t>((static_cast<uint64_t>(x) * cw) / outW));
                    const size_t sIdx = (static_cast<size_t>(sy) * cw + sx) * 4u;
                    const size_t dIdx = (static_cast<size_t>(y) * outW + x) * 4u;
                    scaledRgba[dIdx + 0] = rgba[sIdx + 0];
                    scaledRgba[dIdx + 1] = rgba[sIdx + 1];
                    scaledRgba[dIdx + 2] = rgba[sIdx + 2];
                    scaledRgba[dIdx + 3] = rgba[sIdx + 3];
                }
            }
            srcRgba = scaledRgba.data();
        }
        // SRC: ChromeEngine2.c:209648-209695 (SaveImage: 18-byte uncompressed 32-bit top-down TGA, header[2]=2, header[16]=0x20, header[17]=0x20)
        std::error_code ec;
        if (outPath.has_parent_path()) {
            std::filesystem::create_directories(outPath.parent_path(), ec);
        }
        uint8_t tgaHeader[18] = {};
        tgaHeader[2] = 2u;
        tgaHeader[12] = static_cast<uint8_t>(outW & 0xFFu);
        tgaHeader[13] = static_cast<uint8_t>((outW >> 8) & 0xFFu);
        tgaHeader[14] = static_cast<uint8_t>(outH & 0xFFu);
        tgaHeader[15] = static_cast<uint8_t>((outH >> 8) & 0xFFu);
        tgaHeader[16] = 0x20u;
        tgaHeader[17] = 0x20u;
        const size_t outPixels = static_cast<size_t>(outW) * outH;
        std::vector<uint8_t> bgra(outPixels * 4u);
        for (size_t i = 0; i < outPixels; ++i) {
            bgra[i * 4 + 0] = srcRgba[i * 4 + 2];
            bgra[i * 4 + 1] = srcRgba[i * 4 + 1];
            bgra[i * 4 + 2] = srcRgba[i * 4 + 0];
            bgra[i * 4 + 3] = srcRgba[i * 4 + 3];
        }
        if (FILE* f = std::fopen(outPath.string().c_str(), "wb")) {
            std::fwrite(tgaHeader, 1, sizeof(tgaHeader), f);
            std::fwrite(bgra.data(), 1, bgra.size(), f);
            std::fclose(f);
            WriteScreenshotSidecar(outPath, outW, outH);
            AppendDiagnosticLog("Saved TGA screenshot: " + outPath.string() +
                                " (" + std::to_string(outW) + "x" + std::to_string(outH) + ")");
        } else {
            AppendDiagnosticLog("Failed to open TGA screenshot for writing: " + outPath.string());
        }
        return;
    }

    std::string pngErr;
    if (assets::SaveRgba8Png(outPath, cw, ch, rgba.data(), pngErr)) {
        WriteScreenshotSidecar(outPath, cw, ch);
        AppendDiagnosticLog("Saved screenshot: " + outPath.string() +
                            " (" + std::to_string(cw) + "x" + std::to_string(ch) + ")");
    } else {
        AppendDiagnosticLog("SaveRgba8Png failed for " + outPath.string() + ": " + pngErr);
    }
}

void CGame::WriteScreenshotSidecar(const std::filesystem::path& imagePath,
                                   uint32_t width,
                                   uint32_t height) const {
    // Port diagnostic sidecar alongside F12/TakeScreenshot capture (zero impact on game state).
    // SRC: ChromeEngine2.c:238982-239000 (CGame::Render), ChromeEngine2.c:272767-272818 (FUN_10203290 RH Y-up camera)
    std::filesystem::path sidecarPath = imagePath;
    sidecarPath.replace_extension(".txt");

    FILE* f = std::fopen(sidecarPath.string().c_str(), "wb");
    if (!f) {
        AppendDiagnosticLog("Failed to open screenshot sidecar for writing: " + sidecarPath.string());
        return;
    }

    // Local wall-clock timestamp
    char timeBuf[64] = "unknown";
    const std::time_t now = std::time(nullptr);
    std::tm localTm{};
#if defined(_WIN32)
    if (localtime_s(&localTm, &now) == 0) {
        std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", &localTm);
    }
#else
    if (localtime_r(&now, &localTm) != nullptr) {
        std::strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", &localTm);
    }
#endif

    const RuntimeFrameDebugSnapshot& snap = sceneManager_.LastFrameDebugSnapshot();
    const bool hasBridge = (g_jniBridge && g_jniBridge->IsInitialized());
    const float elapsedSec = hasBridge ? g_jniBridge->GetElapsedTime() : 0.0f;
    const bool spritesOnly = hasBridge ? g_jniBridge->IsRenderSpritesOnly() : false;

    std::fprintf(f, "[Capture]\n");
    std::fprintf(f, "image=%s\n", imagePath.filename().string().c_str());
    std::fprintf(f, "timestamp=%s\n", timeBuf);
    std::fprintf(f, "frame=%llu\n", static_cast<unsigned long long>(framesRendered_));
    std::fprintf(f, "elapsed_sec=%.3f\n", elapsedSec);
    std::fprintf(f, "resolution=%ux%u\n", width, height);
    std::fprintf(f, "virtual_ui=%.0fx%.0f\n", snap.virtualWidth, snap.virtualHeight);
    std::fprintf(f, "fullscreen=%d\n", window_.IsFullscreen() ? 1 : 0);
    std::fprintf(f, "render_sprites_only=%d\n", spritesOnly ? 1 : 0);
    const auto& gfxP = vkRenderer_.GetGraphicsParams();
    std::fprintf(f, "lighting_mode=%s\n",
                 vkRenderer_.GetLightingMode() == renderer::LightingMode::Dynamic ? "Dynamic" : "Static");
    std::fprintf(f, "debug_view=%u\n", static_cast<unsigned>(gfxP.debugView));
    std::fprintf(f, "split_screen=%d (pos=%.2f)\n", gfxP.splitScreen ? 1 : 0, gfxP.splitPosition);

    std::fprintf(f, "\n[RenderStats]\n");
    std::fprintf(f, "has_3d=%d\n", snap.has3D ? 1 : 0);
    std::fprintf(f, "draw_items_total=%zu\n", snap.totalDrawItems);
    std::fprintf(f, "draw_items_opaque=%zu\n", snap.opaqueDrawItems);
    std::fprintf(f, "draw_items_alpha_test=%zu\n", snap.alphaTestDrawItems);
    std::fprintf(f, "draw_items_translucent=%zu\n", snap.translucentDrawItems);
    std::fprintf(f, "draw_items_sky=%zu\n", snap.skyDrawItems);
    std::fprintf(f, "draw_items_always_on_top=%zu\n", snap.alwaysOnTopDrawItems);
    std::fprintf(f, "hud_quads=%zu\n", snap.hudQuadCount);
    std::fprintf(f, "active_gpu_scenes=%zu\n", sceneManager_.ActiveGpuSceneCount());

    const jvm::RuntimeModule* active3DMod =
        (hasBridge && snap.active3DModuleHandle != 0)
            ? g_jniBridge->FindModule(snap.active3DModuleHandle)
            : nullptr;

    std::fprintf(f, "\n[Camera]\n");
    std::fprintf(f, "source=%s\n", snap.cameraSource ? snap.cameraSource : "None");
    std::fprintf(f, "handle=%u\n", snap.activeCameraHandle);
    if (hasBridge && snap.activeCameraHandle != 0) {
        if (const auto* camObj = g_jniBridge->FindCamera(snap.activeCameraHandle)) {
            std::fprintf(f, "name=%s\n", camObj->name.c_str());
            std::fprintf(f, "class=%s\n", camObj->className.c_str());
        }
    }
    // Look direction is -forward in Chrome RH Y-up camera convention (SRC: ChromeEngine2.c:272767-272818, FUN_10203290)
    const float lookX = -snap.camForward[0];
    const float lookY = -snap.camForward[1];
    const float lookZ = -snap.camForward[2];
    constexpr float kRadToDeg = 57.29577951308232f;
    const float yawDeg = std::atan2(lookX, lookZ) * kRadToDeg;
    const float pitchDeg = std::asin(std::clamp(lookY, -1.0f, 1.0f)) * kRadToDeg;
    std::fprintf(f, "pos=%.2f, %.2f, %.2f\n", snap.camPos[0], snap.camPos[1], snap.camPos[2]);
    std::fprintf(f, "look_dir=%.4f, %.4f, %.4f\n", lookX, lookY, lookZ);
    std::fprintf(f, "forward=%.4f, %.4f, %.4f\n", snap.camForward[0], snap.camForward[1], snap.camForward[2]);
    std::fprintf(f, "right=%.4f, %.4f, %.4f\n", snap.camRight[0], snap.camRight[1], snap.camRight[2]);
    std::fprintf(f, "up=%.4f, %.4f, %.4f\n", snap.camUp[0], snap.camUp[1], snap.camUp[2]);
    std::fprintf(f, "yaw_deg=%.2f\n", yawDeg);
    std::fprintf(f, "pitch_deg=%.2f\n", pitchDeg);
    std::fprintf(f, "fov_deg=%.2f\n", snap.fovDeg);
    std::fprintf(f, "clip_near=%.2f\n", snap.clipNear);
    std::fprintf(f, "clip_far=%.2f\n", snap.clipFar);
    if (active3DMod && active3DMod->terrainSampler.IsValid()) {
        const float terrainY = active3DMod->terrainSampler.SampleHeight(snap.camPos[0], snap.camPos[2]);
        std::fprintf(f, "terrain_height_at_cam=%.2f\n", terrainY);
        std::fprintf(f, "height_above_terrain=%.2f\n", snap.camPos[1] - terrainY);
    }

    if (active3DMod) {
        std::fprintf(f, "\n[Active3DModule]\n");
        std::fprintf(f, "handle=%u\n", active3DMod->handleId);
        std::fprintf(f, "name=%s\n", active3DMod->name.c_str());
        std::fprintf(f, "class=%s\n", active3DMod->className.c_str());
        std::fprintf(f, "map_path=%s\n", active3DMod->mapPath.c_str());
        std::fprintf(f, "vision_class=%s\n", active3DMod->visionClass.c_str());
        std::fprintf(f, "fog_type=%d\n", active3DMod->fogType);
        std::fprintf(f, "fog_near=%.2f\n", active3DMod->fogNear);
        std::fprintf(f, "fog_far=%.2f\n", active3DMod->fogFar);
        std::fprintf(f, "fog_density=%.5f\n", active3DMod->fogDensity);
        std::fprintf(f, "fog_color=%.3f, %.3f, %.3f\n",
                     active3DMod->fogColor[0], active3DMod->fogColor[1], active3DMod->fogColor[2]);
        std::fprintf(f, "sky_color=%.3f, %.3f, %.3f\n",
                     active3DMod->skyColor[0], active3DMod->skyColor[1], active3DMod->skyColor[2]);
        std::fprintf(f, "sun_dir=%.4f, %.4f, %.4f\n",
                     active3DMod->skySunDir[0], active3DMod->skySunDir[1], active3DMod->skySunDir[2]);
        std::fprintf(f, "sun_enabled=%d\n", active3DMod->skySunEnabled ? 1 : 0);
        std::fprintf(f, "water_level=%.2f\n", active3DMod->waterLevel);
        std::fprintf(f, "static_map_meshes=%zu\n", active3DMod->staticMapMeshCount);
        std::fprintf(f, "dynamic_map_objects=%zu\n", active3DMod->dynamicMapObjectCount);

        if (active3DMod->movieState.playing || active3DMod->movieState.noStop) {
            std::fprintf(f, "\n[Movie]\n");
            std::fprintf(f, "name=%s\n", active3DMod->movieState.activeMovieName.c_str());
            std::fprintf(f, "playing=%d\n", active3DMod->movieState.playing ? 1 : 0);
            std::fprintf(f, "paused=%d\n", active3DMod->movieState.paused ? 1 : 0);
            std::fprintf(f, "no_stop=%d\n", active3DMod->movieState.noStop ? 1 : 0);
            std::fprintf(f, "time_sec=%.3f\n", active3DMod->movieState.currentTimeSec);
            std::fprintf(f, "duration_sec=%.3f\n", active3DMod->movieState.durationSec);
            std::fprintf(f, "active_subtitle_id=%d\n", active3DMod->movieState.activeSubtitleId);
        }

        // Collect nearest visible MeshObjects around the camera to simplify graphic bug triage
        struct NearbyMeshInfo {
            float dist = 0.0f;
            const jvm::RuntimeMeshObject* mo = nullptr;
        };
        std::vector<NearbyMeshInfo> nearby;
        nearby.reserve(active3DMod->controlObjectIds.size());
        for (uint32_t objH : active3DMod->controlObjectIds) {
            const auto* mo = g_jniBridge->FindMeshObject(objH);
            // SRC: ChromeEngine2.c:20452-20469 (FUN_1001abe0), 55321-55333 (FUN_10058c70)
            if (!mo || mo->deletedInEngine || !mo->renderingEnabled || !g_jniBridge->IsControlObjectActiveForRender(*mo)) {
                continue;
            }
            const float dx = mo->worldPos[0] - snap.camPos[0];
            const float dy = mo->worldPos[1] - snap.camPos[1];
            const float dz = mo->worldPos[2] - snap.camPos[2];
            nearby.push_back({std::sqrt(dx * dx + dy * dy + dz * dz), mo});
        }
        std::sort(nearby.begin(), nearby.end(),
                  [](const NearbyMeshInfo& a, const NearbyMeshInfo& b) { return a.dist < b.dist; });
        const size_t maxNearby = std::min<size_t>(nearby.size(), 15u);
        std::fprintf(f, "\n[NearestVisibleMeshObjects] (showing %zu of %zu)\n", maxNearby, nearby.size());
        for (size_t i = 0; i < maxNearby; ++i) {
            const auto* mo = nearby[i].mo;
            std::string hitObjLabel;
            if (mo->diagLastHitObjId != 0u) {
                if (const auto* hitCo = g_jniBridge->FindControlObject(mo->diagLastHitObjId)) {
                    hitObjLabel = !hitCo->name.empty() ? hitCo->name : hitCo->className;
                }
            }
            const char* hitKind = mo->diagLastHitKind.empty() ? "none" : mo->diagLastHitKind.c_str();
            // QA-064 physics diagnostic fields (SRC: ChromeEngine2.c:55197-55237 CControlObject, 115100-115220 FUN_100fa760)
            std::fprintf(f,
                         "%02zu. dist=%7.1f h=%u name=\"%s\" class=\"%s\" mesh=\"%s\" pos=(%.1f,%.1f,%.1f) flags=0x%08X seq=%d(\"%s\") frame=%.1f"
                         " | ptype=%d pAct=%d coll=0x%08X ell=(%.1f,%.1f,%.1f) spd=(%.1f,%.1f,%.1f) dest=%d(%.1f,%.1f,%.1f,r=%.0f) pm=%d step=%.1f/%.1f tris=%d ellC=%d lastHit=%s(h=%u,\"%s\",n=(%.2f,%.2f,%.2f))\n",
                         i + 1u,
                         nearby[i].dist,
                         mo->handleId,
                         mo->name.c_str(),
                         mo->className.c_str(),
                         mo->meshPath.c_str(),
                         mo->worldPos[0], mo->worldPos[1], mo->worldPos[2],
                         mo->flags,
                         mo->anim.activeSeqId,
                         mo->anim.activeSeqName.c_str(),
                         mo->anim.currentFrame,
                         mo->physicsType,
                         mo->physicsActive ? 1 : 0,
                         mo->collFlags,
                         mo->ellipsoid[0], mo->ellipsoid[1], mo->ellipsoid[2],
                         mo->speed[0], mo->speed[1], mo->speed[2],
                         mo->hasDestinationPos ? 1 : 0,
                         mo->destinationPos[0], mo->destinationPos[1], mo->destinationPos[2],
                         mo->destinationRadius,
                         mo->updatingPathMap ? 1 : 0,
                         mo->diagLastMoveActualLen,
                         mo->diagLastMoveReqLen,
                         mo->diagLastTriCount,
                         mo->diagLastEllCount,
                         hitKind,
                         mo->diagLastHitObjId,
                         hitObjLabel.c_str(),
                         mo->diagLastHitNormal[0], mo->diagLastHitNormal[1], mo->diagLastHitNormal[2]);
        }
    }

    if (hasBridge) {
        const auto& activeMods = g_jniBridge->ActiveModuleHandles();
        std::fprintf(f, "\n[ActiveModules] (count=%zu)\n", activeMods.size());
        for (uint32_t modH : activeMods) {
            const auto* m = g_jniBridge->FindModule(modH);
            if (!m) continue;
            std::fprintf(f,
                         "h=%u name=\"%s\" class=\"%s\" map=\"%s\" active=%d render=%d sprites=%d afterSprites=%d\n",
                         m->handleId,
                         m->name.c_str(),
                         m->className.c_str(),
                         m->mapPath.c_str(),
                         m->active ? 1 : 0,
                         m->renderFlag ? 1 : 0,
                         m->showSprites ? 1 : 0,
                         m->renderAfterSprites ? 1 : 0);
        }

        if (active3DMod) {
            // Non-spatial GameObjects currently active for OnFrame/OnPostUpdate (CModule+0xdc)
            std::fprintf(f, "\n[ActiveChildObjects] (count=%zu)\n", active3DMod->childObjectIds.size());
            for (uint32_t chH : active3DMod->childObjectIds) {
                const auto* ch = g_jniBridge->FindObject(chH);
                if (!ch || ch->deletedInEngine) continue;
                std::fprintf(f, "h=%u class=\"%s\" name=\"%s\" state=\"%s\"\n",
                             ch->handleId,
                             ch->className.c_str(),
                             ch->name.c_str(),
                             ch->currentStateName.c_str());
            }

            // Visible HUD sprites with text, 9-slice frame, or background
            std::vector<const jvm::RuntimeSprite*> visSprites;
            std::function<void(uint32_t, int)> gatherHud = [&](uint32_t sprH, int depth) {
                if (depth > 32) return;
                const auto* spr = g_jniBridge->FindSprite(sprH);
                if (!spr || spr->deletedInEngine || !spr->visible) return;
                if (!spr->text.empty() || spr->frameMode || !spr->backgroundPath.empty() || depth == 0) {
                    visSprites.push_back(spr);
                }
                for (uint32_t kidH : spr->children) {
                    gatherHud(kidH, depth + 1);
                }
            };
            for (uint32_t rootH : active3DMod->spriteMgr.rootSprites) {
                gatherHud(rootH, 0);
            }
            const size_t maxSprites = std::min<size_t>(visSprites.size(), 64u);
            std::fprintf(f, "\n[VisibleHudSprites] (showing %zu of %zu)\n", maxSprites, visSprites.size());
            for (size_t i = 0; i < maxSprites; ++i) {
                const auto* spr = visSprites[i];
                std::string snippet = spr->text.substr(0, 64);
                for (char& c : snippet) {
                    if (c == '\n' || c == '\r') c = ' ';
                }
                std::fprintf(f,
                             "%02zu. h=%u parent=%u class=\"%s\" pos=(%.1f,%.1f) size=(%.1f,%.1f) frame=%d tex=%d text=\"%s\"\n",
                             i + 1u,
                             spr->handleId,
                             spr->parentHandle,
                             spr->className.c_str(),
                             spr->pos[0], spr->pos[1],
                             spr->size[0], spr->size[1],
                             spr->frameMode ? 1 : 0,
                             spr->activeTextureId,
                             snippet.c_str());
            }
        }

        // Active input listeners in OwnedObjects() dispatch order + their current State
        std::fprintf(f, "\n[InputListeners]\n");
        for (const auto& [h, objPtr] : g_jniBridge->OwnedObjects()) {
            if (!objPtr || objPtr->deletedInEngine) continue;
            if (!objPtr->keyRequested && !objPtr->keyRequestedExclusive &&
                !objPtr->mouseAxisRequested && !objPtr->mouseButtonRequested) {
                continue;
            }
            std::fprintf(f,
                         "h=%u class=\"%s\" name=\"%s\" state=\"%s\" key=%d keyExcl=%d mouseAxis=%d mouseBtn=%d\n",
                         h,
                         objPtr->className.c_str(),
                         objPtr->name.c_str(),
                         objPtr->currentStateName.c_str(),
                         objPtr->keyRequested ? 1 : 0,
                         objPtr->keyRequestedExclusive ? 1 : 0,
                         objPtr->mouseAxisRequested ? 1 : 0,
                         objPtr->mouseButtonRequested ? 1 : 0);
        }
    }

    const auto recentEvents = chrome::diag::SnapshotRecentEvents();
    std::fprintf(f, "\n[RecentEvents] (count=%zu)\n", recentEvents.size());
    for (const auto& ev : recentEvents) {
        std::fprintf(f, "#%llu t=%.3fs [%s] %s\n",
                     static_cast<unsigned long long>(ev.seq),
                     ev.elapsedSec,
                     ev.tag.c_str(),
                     ev.message.c_str());
    }

    std::fclose(f);
    AppendDiagnosticLog("Saved screenshot metadata: " + sidecarPath.string());
}

void CGame::RenderCurrentFrame() {
    if (dedicatedServer_ || !vkRenderer_.IsInitialized() || !g_jniBridge) {
        return;
    }
    if (graphicsOverlay_.IsOpen() && !hiddenWindow_) {
        std::string ovErr;
        if (graphicsOverlay_.EnsureInitialized(vkRenderer_, ovErr)) {
            std::vector<renderer::VulkanHudQuad> overlayQuads;
            renderer::LightingMode mode = vkRenderer_.GetLightingMode();
            const std::filesystem::path iniPath = gameDir_.empty()
                                                      ? std::filesystem::path("chrome64_graphics.ini")
                                                      : (gameDir_ / "chrome64_graphics.ini");
            graphicsOverlay_.UpdateAndBuildQuads(
                vkRenderer_.SwapchainWidth(),
                vkRenderer_.SwapchainHeight(),
                smoothedFps_,
                smoothedFrameMs_,
                lastFrameDtSec_,
                mode,
                vkRenderer_.MutableGraphicsParams(),
                iniPath,
                overlayQuads);
            vkRenderer_.SetLightingMode(mode);
            if (graphicsOverlay_.IsOpen()) {
                vkRenderer_.SetDebugOverlayQuads(std::move(overlayQuads));
            } else {
                vkRenderer_.ClearDebugOverlayQuads();
                SDL_HideCursor();
            }
        } else {
            vkRenderer_.ClearDebugOverlayQuads();
        }
    } else {
        vkRenderer_.ClearDebugOverlayQuads();
    }
    std::string renderErr;
    if (!sceneManager_.RenderActiveModules(*g_jniBridge, vkRenderer_, gameDir_, renderErr)) {
        lastError_ = renderErr;
    } else {
        ++framesRendered_;
        if (screenshotPending_ || vkRenderer_.HasCapturedFrame()) {
            SavePendingScreenshot();
        }
    }
}

void CGame::HandleSdlEvent(const SDL_Event& ev) {
    if (!g_jniBridge) {
        return;
    }
    switch (ev.type) {
        case SDL_EVENT_QUIT:
            exitRequested_ = true;
            break;

        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            OnWindowResize(window_.PixelWidth(), window_.PixelHeight());
            break;

        case SDL_EVENT_WINDOW_MOUSE_ENTER:
            // SRC: ChromeEngine2.c:239854 (ShowCursor(0))
            if (!dedicatedServer_ && !hiddenWindow_ && !graphicsOverlay_.IsOpen()) {
                SDL_HideCursor();
            }
            break;

        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            // SRC: ChromeEngine2.c:239877 (ShowCursor(1))
            if (!dedicatedServer_ && !hiddenWindow_) {
                SDL_ShowCursor();
            }
            break;

        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            OnWindowActivate(true);
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            OnWindowActivate(false);
            break;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const bool pressed = (ev.type == SDL_EVENT_KEY_DOWN);
            if (pressed && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F11) {
                graphicsOverlay_.ToggleOpen();
                if (graphicsOverlay_.IsOpen()) {
                    std::string ovErr;
                    graphicsOverlay_.EnsureInitialized(vkRenderer_, ovErr);
                    if (!hiddenWindow_) {
                        if (window_.GetHandle() != nullptr) {
                            SDL_SetWindowRelativeMouseMode(window_.GetHandle(), false);
                        }
                        float mx = 0.0f;
                        float my = 0.0f;
                        SDL_GetMouseState(&mx, &my);
                        const float scaleX = static_cast<float>(vkRenderer_.SwapchainWidth()) /
                                             static_cast<float>(std::max(1, window_.Width()));
                        const float scaleY = static_cast<float>(vkRenderer_.SwapchainHeight()) /
                                             static_cast<float>(std::max(1, window_.Height()));
                        graphicsOverlay_.OnMouseMove(mx * scaleX, my * scaleY);
                        SDL_ShowCursor();
                    }
                    AppendDiagnosticLog("[GraphicsStudio] Overlay opened (F11)");
                } else {
                    if (!hiddenWindow_) {
                        SDL_HideCursor();
                    }
                    vkRenderer_.ClearDebugOverlayQuads();
                    AppendDiagnosticLog("[GraphicsStudio] Overlay closed (F11)");
                }
                break;
            }
            if (pressed && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F10) {
                const auto nextMode = (vkRenderer_.GetLightingMode() == renderer::LightingMode::Dynamic)
                                          ? renderer::LightingMode::Static
                                          : renderer::LightingMode::Dynamic;
                vkRenderer_.SetLightingMode(nextMode);
                AppendDiagnosticLog(std::string("[Lighting] Toggled mode (F10): ") +
                                    (nextMode == renderer::LightingMode::Dynamic ? "Dynamic" : "Static"));
                break;
            }
            if (pressed && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_ESCAPE && graphicsOverlay_.IsOpen()) {
                graphicsOverlay_.SetOpen(false);
                if (!hiddenWindow_) {
                    SDL_HideCursor();
                }
                vkRenderer_.ClearDebugOverlayQuads();
                AppendDiagnosticLog("[GraphicsStudio] Overlay closed (ESC)");
                break;
            }
            if (pressed && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F12) {
                RequestScreenshot();
                break;
            }
            if (pressed && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_RETURN && (ev.key.mod & SDL_KMOD_ALT) != 0) {
                window_.SetFullscreen(!window_.IsFullscreen());
                OnWindowResize(window_.PixelWidth(), window_.PixelHeight());
                break;
            }
            input_.ProcessSdlEvent(ev);
            const int32_t dik = input::RuntimeInput::TranslateSdlScancodeToDik(static_cast<int32_t>(ev.key.scancode));
            if (dik > 0) {
                uint16_t ascii = 0;
                if (pressed && ev.key.key >= 32 && ev.key.key < 127) {
                    ascii = static_cast<uint16_t>(ev.key.key);
                }
                g_jniBridge->DispatchInputKey(dik, pressed, ascii);
            }
            break;
        }

        case SDL_EVENT_MOUSE_MOTION: {
            if (graphicsOverlay_.IsOpen()) {
                if (!dedicatedServer_ && !hiddenWindow_ && !SDL_CursorVisible()) {
                    SDL_ShowCursor();
                }
                const float scaleX = static_cast<float>(vkRenderer_.SwapchainWidth()) /
                                     static_cast<float>(std::max(1, window_.Width()));
                const float scaleY = static_cast<float>(vkRenderer_.SwapchainHeight()) /
                                     static_cast<float>(std::max(1, window_.Height()));
                graphicsOverlay_.OnMouseMove(ev.motion.x * scaleX, ev.motion.y * scaleY);
                break;
            }
            if (!dedicatedServer_ && !hiddenWindow_ && SDL_CursorVisible()) {
                SDL_HideCursor();
            }
            const float winW = static_cast<float>(std::max(1, window_.Width()));
            const float winH = static_cast<float>(std::max(1, window_.Height()));
            const float virtW = static_cast<float>(std::max(1, g_jniBridge->GameState().screenWidth));
            const float virtH = static_cast<float>(std::max(1, g_jniBridge->GameState().screenHeight));
            // Inverse-map window mouse position through the centered 4:3 UI/HUD rect.
            // Allow unclamped virtual X in [-edgeShiftVirt .. virtW + edgeShiftVirt] so CursorChrome travels
            // smoothly to both widescreen edges and edge-anchored menus/buttons hit-test pixel-for-pixel.
            // SRC: JavaChromeEngine/MenuNew/UIWindow.java:322-358, 634-650 (HitTest)
            const auto uiRect = chrome::renderer::ComputeAspectPreservingHudRect(winW, winH);
            const float edgeShiftVirt = (uiRect.w > 0.0f) ? ((uiRect.x / uiRect.w) * virtW) : 0.0f;
            g_jniBridge->SetUiHorizontalEdgeShift(edgeShiftVirt);
            // SRC: ChromeEngine2.c:9672 (FUN_100029d0), 120708-120726 (FUN_10108a40 CSpriteManager::OnMouseMove):
            // In SDL relative mouse mode (gameplay + in-game HUD terminals/inventory), ev.motion.x/y stay frozen;
            // pass virtual-scaled xrel/yrel so CSpriteManager integrates its cursor position identically to DirectInput8.
            const bool isRelative =
                (window_.GetHandle() != nullptr) && SDL_GetWindowRelativeMouseMode(window_.GetHandle());
            if (isRelative) {
                const float relX = (uiRect.w > 0.0f) ? (ev.motion.xrel * (virtW / uiRect.w)) : ev.motion.xrel;
                const float relY = (uiRect.h > 0.0f) ? (ev.motion.yrel * (virtH / uiRect.h)) : ev.motion.yrel;
                g_jniBridge->DispatchInputMouseMove(relX, relY,
                                                    static_cast<int32_t>(ev.motion.xrel),
                                                    static_cast<int32_t>(ev.motion.yrel),
                                                    true);
            } else {
                const float vx = (uiRect.w > 0.0f)
                    ? std::clamp(((ev.motion.x - uiRect.x) / uiRect.w) * virtW, -edgeShiftVirt, virtW + edgeShiftVirt)
                    : 0.0f;
                const float vy = (uiRect.h > 0.0f)
                    ? std::clamp(((ev.motion.y - uiRect.y) / uiRect.h) * virtH, 0.0f, virtH)
                    : 0.0f;
                g_jniBridge->DispatchInputMouseMove(vx, vy,
                                                    static_cast<int32_t>(ev.motion.xrel),
                                                    static_cast<int32_t>(ev.motion.yrel),
                                                    false);
            }
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (graphicsOverlay_.IsOpen()) {
                const float scaleX = static_cast<float>(vkRenderer_.SwapchainWidth()) /
                                     static_cast<float>(std::max(1, window_.Width()));
                const float scaleY = static_cast<float>(vkRenderer_.SwapchainHeight()) /
                                     static_cast<float>(std::max(1, window_.Height()));
                graphicsOverlay_.OnMouseMove(ev.button.x * scaleX, ev.button.y * scaleY);
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    graphicsOverlay_.OnMouseButton(ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                }
                break;
            }
            const int32_t btn = MapSdlMouseButtonToChrome(ev.button.button);
            if (btn >= 0) {
                g_jniBridge->DispatchInputMouseButton(btn, ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
            }
            break;
        }

        case SDL_EVENT_MOUSE_WHEEL: {
            if (graphicsOverlay_.IsOpen()) {
                graphicsOverlay_.OnMouseWheel(ev.wheel.y);
                break;
            }
            const int32_t delta = static_cast<int32_t>(ev.wheel.y * 120.0f);
            if (delta != 0) {
                g_jniBridge->DispatchInputMouseWheel(delta);
            }
            break;
        }

        default:
            break;
    }
}

void CGame::OnWindowActivate(bool active) {
    // SRC: ChromeEngine2.c:239854 (ShowCursor(0)), 239877 (ShowCursor(1))
    if (!dedicatedServer_ && !hiddenWindow_) {
        if (active && !graphicsOverlay_.IsOpen()) {
            SDL_HideCursor();
        } else {
            SDL_ShowCursor();
        }
    }
    if (g_jniBridge && gameHandle_ != 0) {
        g_jniBridge->InvokeGameOnWindowActivate(gameHandle_, active);
    }
}

void CGame::OnWindowResize(int32_t width, int32_t height) {
    if (width <= 0 || height <= 0 || !vkRenderer_.IsInitialized()) {
        return;
    }
    std::string err;
    vkRenderer_.Resize(static_cast<uint32_t>(width), static_cast<uint32_t>(height), err);
}

void CGame::SetGameName(const std::string& name) {
    gameName_ = name;
    if (window_.IsOpen()) {
        window_.SetTitle(gameName_);
    }
}

void CGame::SetScreenParams(int32_t width, int32_t height, int32_t bpp, bool windowed) {
    // SRC: ChromeEngine2.c:244505-244575 (FUN_101d6600 ApplyVideoSettings -> window/renderer reconfigure)
    if (width > 0) videoSettings_.width = width;
    if (height > 0) videoSettings_.height = height;
    if (bpp > 0) videoSettings_.bpp = bpp;
    videoSettings_.fullscreen = !windowed;

    if (window_.IsOpen() && !dedicatedServer_ && !hiddenWindow_) {
        bool needResize = false;
        if (window_.IsFullscreen() != videoSettings_.fullscreen) {
            window_.SetFullscreen(videoSettings_.fullscreen);
            needResize = true;
        }
        if (!videoSettings_.fullscreen &&
            (window_.Width() != videoSettings_.width || window_.Height() != videoSettings_.height)) {
            window_.SetSize(videoSettings_.width, videoSettings_.height);
            needResize = true;
        }
        if (needResize) {
            OnWindowResize(window_.PixelWidth(), window_.PixelHeight());
        }
    }
}

void CGame::GoDedicatedServer() {
    dedicatedServer_ = true;
}

void CGame::Destroy() {
    if (g_jniBridge) {
        g_jniBridge->Callbacks() = {};
        if (gameHandle_ != 0) {
            g_jniBridge->DestroyJavaObject(gameHandle_);
            gameHandle_ = 0;
        }
        g_jniBridge->SetAudioEngine(nullptr);
    }

    if (!dedicatedServer_ && !hiddenWindow_) {
        SDL_ShowCursor();
    }
    if (vkRenderer_.IsInitialized()) {
        graphicsOverlay_.Shutdown(vkRenderer_);
        sceneManager_.DestroyAll(vkRenderer_);
        vkRenderer_.Shutdown();
    }
    audioEngine_.Shutdown();
    window_.Destroy();
    if (!hiddenWindow_) {
        chrome::diag::CloseLogFile();
    }
    initialized_ = false;
}

} // namespace chrome::engine
