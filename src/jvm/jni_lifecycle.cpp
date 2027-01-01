#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"

#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

std::string JStringToStd(JNIEnv* env, jstring jstr) {
    if (env == nullptr || jstr == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string out(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return out;
}

std::string GetJniClassName(JNIEnv* env, jclass cls) {
    if (env == nullptr || cls == nullptr) {
        return {};
    }
    jclass classCls = env->FindClass("java/lang/Class");
    if (classCls == nullptr) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return {};
    }
    jmethodID getNameMid = env->GetMethodID(classCls, "getName", "()Ljava/lang/String;");
    env->DeleteLocalRef(classCls);
    if (getNameMid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return {};
    }
    auto jname = static_cast<jstring>(env->CallObjectMethod(cls, getNameMid));
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return {};
    }
    std::string name = JStringToStd(env, jname);
    if (jname != nullptr) {
        env->DeleteLocalRef(jname);
    }
    std::replace(name.begin(), name.end(), '.', '/');
    return name;
}

} // namespace

// ============================================================================
// Timers: CGameTimer & CLevelTimer
// SRC: ChromeEngine2.c:12905-12990 (FUN_10007bc0), 13040-13155 (FUN_10007e00/7e50/7ee0/7f00)
// ============================================================================

void RuntimeJniBridge::TickGameTimer(float dtSeconds) {
    // SRC: ChromeEngine2.c:12905-12990 (FUN_10007bc0), 238570 (CGame+0x680 -> FUN_101d0b10)
    const float clampedRaw = std::max(0.0f, dtSeconds);
    gameState_.gameTimer.absoluteTimeSec += clampedRaw;

    if (gameState_.resetTimerOnNextTick) {
        // SRC: ChromeEngine2.c:238570 (CGame+0x680) — suppress multi-second jump on first tick after LoadModule
        gameState_.resetTimerOnNextTick = false;
        gameState_.gameTimer.frameCount++;
        return;
    }

    float stepSec = 0.0f;
    if (gameState_.constantGrain > 0.0f) {
        // SRC: ChromeEngine2.c:237890 (CGame+0x668 constant grain)
        stepSec = gameState_.constantGrain;
    } else {
        const float maxSec = static_cast<float>(gameState_.gameTimer.maxUpdateMs) * 0.001f;
        stepSec = (maxSec > 0.0f) ? std::min(clampedRaw, maxSec) : clampedRaw;
    }

    const float scaledStep = gameState_.gameTimer.globalSpeedUp * stepSec;
    gameState_.gameTimer.lastDtSec = scaledStep;
    gameState_.gameTimer.currentTimeSec += scaledStep;
    gameState_.gameTimer.frameCount++;
}

void RuntimeJniBridge::ResetLevelTimer(RuntimeLevelTimer& timer) const {
    // SRC: ChromeEngine2.c:13095 (FUN_10007ee0)
    timer.currentTimeSec = 0.0f;
    timer.prevTimeSec = 0.0f;
    timer.lastGameTimeSec = gameState_.gameTimer.currentTimeSec;
    if (timer.smoothingRing.empty()) {
        timer.smoothingRing.push_back(0.0f);
    } else {
        std::fill(timer.smoothingRing.begin(), timer.smoothingRing.end(), 0.0f);
    }
    timer.smoothingIndex = 0;
}

float RuntimeJniBridge::TickLevelTimer(RuntimeLevelTimer& timer) const {
    // SRC: ChromeEngine2.c:13060-13095 (FUN_10007e50: forceFromGameTimer (+0x08) checked BEFORE stopped (+0x04)), Module.java:963-984
    timer.prevTimeSec = timer.currentTimeSec;
    const float gameTime = gameState_.gameTimer.currentTimeSec;

    if (timer.forceFromGameTimer) {
        // SRC: ChromeEngine2.c:13060-13068 (+0x08 forceFromGameTimer always syncs from gameTimer)
        timer.currentTimeSec = gameTime;
        timer.lastGameTimeSec = gameTime;
        return timer.currentTimeSec - timer.prevTimeSec;
    }

    if (timer.stopped) {
        // SRC: ChromeEngine2.c:13070-13075 (FUN_10007e50: when stopped, update prevTime only; do NOT write smoothing ring)
        timer.lastGameTimeSec = gameTime;
        return 0.0f;
    }

    const float rawDt = std::max(0.0f, gameTime - timer.lastGameTimeSec);
    timer.lastGameTimeSec = gameTime;

    if (timer.smoothingRing.empty()) {
        timer.smoothingRing.push_back(0.0f);
        timer.smoothingIndex = 0;
    }
    timer.smoothingRing[timer.smoothingIndex] = rawDt;
    timer.smoothingIndex = (timer.smoothingIndex + 1) % timer.smoothingRing.size();

    float sum = 0.0f;
    for (float sample : timer.smoothingRing) {
        sum += sample;
    }
    const float avgDt = sum / static_cast<float>(timer.smoothingRing.size());

    timer.currentTimeSec += avgDt * timer.speedUp;
    return timer.currentTimeSec - timer.prevTimeSec;
}

void RuntimeJniBridge::SetAllActiveTimersStopped(bool stopped) {
    // SRC: ChromeEngine2.c:239906, 239923 (Game.TimersStop / Game.TimersStart)
    for (uint32_t modHandle : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modHandle)) {
            mod->timer.stopped = stopped;
        }
    }
}

void RuntimeJniBridge::SetGlobalTimerSpeedUp(float speedUp) {
    // SRC: ChromeEngine2.c:239957-239968 (FUN_101d0c20: writes ONLY mod+0xff4 speedUp, avoiding speedUp^2)
    for (uint32_t modHandle : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modHandle)) {
            mod->timer.speedUp = speedUp;
        }
    }
}

float RuntimeJniBridge::GetObjectTime(uint32_t objectHandle) const {
    // SRC: ChromeEngine2.c:12905, 13066, GameObject.java:1779
    const auto* obj = FindObject(objectHandle);
    if (const auto* mod = ResolveOwnerModule(obj)) {
        return mod->timer.currentTimeSec;
    }
    return gameState_.gameTimer.currentTimeSec;
}

// ============================================================================
// Core Main Loop: CGame::Tick -> Simulate -> Render, CModule::Simulate
// SRC: ChromeEngine2.c:237853-237965 (FUN_101cd6b0), 238552-238615 (FUN_101cef60),
//      238664-239085 (FUN_101cf1c0), 17635-17995 (CModule::Simulate)
// ============================================================================

void RuntimeJniBridge::TickGame(float dtSeconds) {
    // SRC: ChromeEngine2.c:237853-237965 (FUN_101cd6b0)
    gameState_.lastSimPerf = RuntimeSimPerfStats{};
    gameState_.lastSimPerf.activeModuleCount = static_cast<uint32_t>(gameState_.activeModuleHandles.size());
    const auto t0 = std::chrono::steady_clock::now();
    SimulateGame(dtSeconds);
    const auto t1 = std::chrono::steady_clock::now();
    RenderGame();
    const auto t1b = std::chrono::steady_clock::now();
    // Update CSoundMixer every frame (refill OGG/WAV streams, reap finished one-shots, mix 3D voices)
    // SRC: ChromeEngine2.c:239059-239074 (FUN_101cf1c0 -> CSoundMixer::Update vtable+0x10),
    //      ChromeEngine2.c:230839-230866 (FUN_101c28a0)
    if (audioEngine_ != nullptr) {
        audioEngine_->Tick(dtSeconds);
    }
    const auto t2 = std::chrono::steady_clock::now();

    gameState_.lastSimPerf.renderCbMs = std::chrono::duration<double, std::milli>(t1b - t1).count();
    gameState_.lastSimPerf.audioMs = std::chrono::duration<double, std::milli>(t2 - t1b).count();
    gameState_.lastSimTime =
        std::chrono::duration<float, std::milli>(t1 - t0).count();
    gameState_.lastRenderTime =
        std::chrono::duration<float, std::milli>(t2 - t1).count();
    gameState_.lastFrameTime =
        std::chrono::duration<float, std::milli>(t2 - t0).count();
}

void RuntimeJniBridge::SimulateGame(float dtSeconds) {
    // SRC: ChromeEngine2.c:238552-238615 (FUN_101cef60)
    // 1. Advance global CGameTimer (or one-shot reset after LoadModule)
    TickGameTimer(dtSeconds);

    // 2. Game.OnFrame() (FUN_100a4ad0)
    if (gameState_.gameHandle != 0) {
        InvokeHandler(gameState_.gameHandle, "OnFrame");
    }

    // 3. Active modules loop (CGame+0x5c4..0x5c8): Module.OnFrame -> CModule::Simulate -> Module.OnPostUpdate
    // SRC: ChromeEngine2.c:238585-238605 (FUN_101cef60 -> FUN_100a4ad0 / FUN_100a4af0)
    const std::vector<uint32_t> activeMods = gameState_.activeModuleHandles;
    for (uint32_t modHandle : activeMods) {
        auto* mod = FindModule(modHandle);
        if (!mod || !mod->active || mod->deletedInEngine) {
            continue;
        }
        InvokeHandler(modHandle, "OnFrame");

        mod = FindModule(modHandle);
        if (!mod || !mod->active || mod->deletedInEngine) {
            continue;
        }
        SimulateModule(*mod);

        mod = FindModule(modHandle);
        if (!mod || !mod->active || mod->deletedInEngine) {
            continue;
        }
        InvokeHandler(modHandle, "OnPostUpdate");
    }

    // 4. Advance active Sprite AVI decoders (RE-028 / RE-021)
    UpdateSpriteAviPlayers(dtSeconds);

    // 5. CGame::FlushFrameEndCalls() (FUN_101d0da0)
    FlushFrameEndCalls();
}

void RuntimeJniBridge::RenderGame() {
    // SRC: ChromeEngine2.c:238664-239085 (FUN_101cf1c0)
    const std::vector<uint32_t> activeMods = gameState_.activeModuleHandles;
    for (uint32_t modHandle : activeMods) {
        auto* mod = FindModule(modHandle);
        if (!mod || !mod->active || mod->deletedInEngine) {
            continue;
        }
        InvokeHandler(modHandle, "OnRender");

        mod = FindModule(modHandle);
        if (!mod || !mod->active || mod->deletedInEngine) {
            continue;
        }
        InvokeHandler(modHandle, "OnPostRender");
    }
}

void RuntimeJniBridge::SimulateModule(RuntimeModule& mod) {
    // SRC: ChromeEngine2.c:17673-18030 (FUN_1000d930: CModule::Simulate)
    const uint32_t modHandle = mod.handleId;

    // 1. CLevelTimer::Tick (FUN_10007e50)
    const float modDt = TickLevelTimer(mod.timer);

    // 1b. Pre-frame cutscene (CMovieManager), camera & 3D audio update; determine freezeGame
    // SRC: ChromeEngine2.c:17700-17765 (FUN_1000d930: activeMovie->freezeGame)
    const auto tPre0 = std::chrono::steady_clock::now();
    const bool isMovieFrozen = UpdateModulePreFrameWorld3D(mod, modDt);

    // 1c. Recompute dynamic unImportance [0..1] for active ControlObjects with frustum check (FUN_1005b0e0 / FUN_1005b120)
    // SRC: ChromeEngine2.c:57005-57072 (FUN_1005b120: threshold 2000 cm +0x290, frustum FUN_102030a0 != 2 -> 1.0f if outside)
    {
        const RuntimeCamera* activeCam = FindCamera(mod.activeCameraHandle);
        if (!activeCam) {
            for (const auto& v : mod.views) {
                if (v.active && v.cameraId != 0) {
                    activeCam = FindCamera(v.cameraId);
                    if (activeCam) break;
                }
            }
        }
        float camLook[3] = {0.0f, 0.0f, -1.0f};
        float camRight[3] = {1.0f, 0.0f, 0.0f};
        float camUp[3] = {0.0f, 1.0f, 0.0f};
        float camInvProj00 = 0.7673f;
        float camInvF = 0.5755f;
        // Precompute 5 outward-pointing camera frustum plane normals (near, left, right, bottom, top)
        // matching CCamera frustum test FUN_102030a0 called from CControlObject::UpdateUnImportance (FUN_1005b120).
        // SRC: ChromeEngine2.c:55460-55515 (FUN_10058e50), 57025-57072 (FUN_1005b120), 272599-272645 (FUN_102030a0)
        float frustumPlanes[5][3]{};
        if (activeCam) {
            const float fovRad = std::clamp(activeCam->fovDeg, 10.0f, 160.0f) * (3.14159265358979323846f / 180.0f);
            const float aspect = (gameState_.screenHeight > 0)
                                     ? (static_cast<float>(gameState_.screenWidth) / static_cast<float>(gameState_.screenHeight))
                                     : (4.0f / 3.0f);
            const float f43 = 1.0f / std::tan(fovRad * 0.5f);
            const float proj00 = f43 * (4.0f / 3.0f) / std::max(0.1f, aspect);
            const float proj11 = f43 * (4.0f / 3.0f);
            camInvProj00 = (proj00 > 1e-4f) ? (1.0f / proj00) : 1.0f;
            camInvF = (proj11 > 1e-4f) ? (1.0f / proj11) : 1.0f;
            // Camera looks along -forward (FUN_10203290)
            const float fl = std::sqrt(activeCam->forward[0] * activeCam->forward[0] +
                                       activeCam->forward[1] * activeCam->forward[1] +
                                       activeCam->forward[2] * activeCam->forward[2]);
            if (fl > 1e-6f) {
                camLook[0] = -activeCam->forward[0] / fl;
                camLook[1] = -activeCam->forward[1] / fl;
                camLook[2] = -activeCam->forward[2] / fl;
            }
            const float rl = std::sqrt(activeCam->right[0] * activeCam->right[0] +
                                       activeCam->right[1] * activeCam->right[1] +
                                       activeCam->right[2] * activeCam->right[2]);
            if (rl > 1e-6f) {
                camRight[0] = activeCam->right[0] / rl;
                camRight[1] = activeCam->right[1] / rl;
                camRight[2] = activeCam->right[2] / rl;
            }
            const float ul = std::sqrt(activeCam->up[0] * activeCam->up[0] +
                                       activeCam->up[1] * activeCam->up[1] +
                                       activeCam->up[2] * activeCam->up[2]);
            if (ul > 1e-6f) {
                camUp[0] = activeCam->up[0] / ul;
                camUp[1] = activeCam->up[1] / ul;
                camUp[2] = activeCam->up[2] / ul;
            }
            for (int ax = 0; ax < 3; ++ax) {
                frustumPlanes[0][ax] = -camLook[ax];                                 // Near: -zCam > r => outside
                frustumPlanes[1][ax] =  camRight[ax] - camInvProj00 * camLook[ax];   // Right: +xCam - zCam*invProj00 > r
                frustumPlanes[2][ax] = -camRight[ax] - camInvProj00 * camLook[ax];   // Left:  -xCam - zCam*invProj00 > r
                frustumPlanes[3][ax] =  camUp[ax]    - camInvF      * camLook[ax];   // Top:   +yCam - zCam*invF > r
                frustumPlanes[4][ax] = -camUp[ax]    - camInvF      * camLook[ax];   // Bottom:-yCam - zCam*invF > r
            }
        }
        for (uint32_t coHandle : mod.controlObjectIds) {
            auto* co = FindControlObject(coHandle);
            if (!co || co->deletedInEngine || !co->activeOnModule) continue;
            if (!activeCam) {
                co->unImportance = 0.0f;
                continue;
            }
            const float dx = co->worldPos[0] - activeCam->pos[0];
            const float dy = co->worldPos[1] - activeCam->pos[1];
            const float dz = co->worldPos[2] - activeCam->pos[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            // SRC: ChromeEngine2.c:55460-55515 (FUN_10058e50 GetWorldAABB), 57042-57072 (FUN_1005b120:
            //      if dist > threshold and FUN_102030a0(camFrustum, worldAabb) == 2 (outside) -> 1.0f;
            //      else if dist <= threshold || fVar2 <= 0 -> 0.0f; else 1 - fVar3 / ((dist - threshold) * fVar2 + fVar3))
            const float fVar2 = mod.levelUnImportanceFactor * co->unImportanceFactor;
            if (dist <= co->unImportanceThreshold || fVar2 <= 0.0f) {
                co->unImportance = 0.0f;
            } else {
                // Compute world-space AABB matching FUN_10058e50 (ChromeEngine2.c:55460-55515);
                // fallback for non-mesh ControlObjects uses co->objectSize (+0x294, default 100.0f, ChromeEngine2.c:55259).
                float wc[3] = {co->worldPos[0], co->worldPos[1], co->worldPos[2]};
                float wh[3] = {co->objectSize, co->objectSize, co->objectSize};
                if (co->handleType == RuntimeHandleType::MeshObject) {
                    const auto* mo = static_cast<const RuntimeMeshObject*>(co);
                    const float* lMin = nullptr;
                    const float* lMax = nullptr;
                    if (mo->hasCustomExtents) {
                        lMin = mo->customExtentsMin;
                        lMax = mo->customExtentsMax;
                    } else if (const auto* mesh = GetCached3da(mo->meshAssetId); mesh && mesh->has_local_aabb) {
                        lMin = mesh->local_aabb_min;
                        lMax = mesh->local_aabb_max;
                    }
                    if (lMin != nullptr && lMax != nullptr) {
                        const float lc[3] = {
                            0.5f * (lMin[0] + lMax[0]),
                            0.5f * (lMin[1] + lMax[1]),
                            0.5f * (lMin[2] + lMax[2])
                        };
                        const float lh[3] = {
                            0.5f * (lMax[0] - lMin[0]),
                            0.5f * (lMax[1] - lMin[1]),
                            0.5f * (lMax[2] - lMin[2])
                        };
                        const float sx = (mo->scale[0] != 0.0f) ? mo->scale[0] : 1.0f;
                        const float sy = (mo->scale[1] != 0.0f) ? mo->scale[1] : 1.0f;
                        const float sz = (mo->scale[2] != 0.0f) ? mo->scale[2] : 1.0f;
                        const float m00 = mo->basisRight[0] * sx,   m10 = mo->basisRight[1] * sx,   m20 = mo->basisRight[2] * sx;
                        const float m01 = mo->basisUp[0] * sy,      m11 = mo->basisUp[1] * sy,      m21 = mo->basisUp[2] * sy;
                        const float m02 = mo->basisForward[0] * sz, m12 = mo->basisForward[1] * sz, m22 = mo->basisForward[2] * sz;
                        wc[0] = lc[0] * m00 + lc[1] * m01 + lc[2] * m02 + mo->worldPos[0];
                        wc[1] = lc[0] * m10 + lc[1] * m11 + lc[2] * m12 + mo->worldPos[1];
                        wc[2] = lc[0] * m20 + lc[1] * m21 + lc[2] * m22 + mo->worldPos[2];
                        wh[0] = std::fabs(m00) * lh[0] + std::fabs(m01) * lh[1] + std::fabs(m02) * lh[2];
                        wh[1] = std::fabs(m10) * lh[0] + std::fabs(m11) * lh[1] + std::fabs(m12) * lh[2];
                        wh[2] = std::fabs(m20) * lh[0] + std::fabs(m21) * lh[1] + std::fabs(m22) * lh[2];
                    }
                }
                const float relX = wc[0] - activeCam->pos[0];
                const float relY = wc[1] - activeCam->pos[1];
                const float relZ = wc[2] - activeCam->pos[2];
                bool inFrustum = true;
                for (int pi = 0; pi < 5; ++pi) {
                    const float* pn = frustumPlanes[pi];
                    const float s = relX * pn[0] + relY * pn[1] + relZ * pn[2];
                    const float r = std::fabs(wh[0] * pn[0]) + std::fabs(wh[1] * pn[1]) + std::fabs(wh[2] * pn[2]);
                    if (s > r) {
                        inFrustum = false;
                        break;
                    }
                }
                if (!inFrustum) {
                    co->unImportance = 1.0f;
                } else {
                    const float camScale = (activeCam->farZoom > 0.01f) ? activeCam->farZoom : 1.0f;
                    const float fVar3 = camScale * co->objectSize;
                    const float denom = (dist - co->unImportanceThreshold) * fVar2 + fVar3;
                    co->unImportance = (denom > 1e-6f) ? std::clamp(1.0f - fVar3 / denom, 0.0f, 1.0f) : 1.0f;
                }
            }
        }
    }

    // 2. OnFrame() on active ControlObjects (activeOnModule == true), non-spatial GameObjects (m+0xdc), and Sprites
    // SRC: ChromeEngine2.c:17760-17805 (skipped when cutscene freezeGame == true)
    const auto tOnF0 = std::chrono::steady_clock::now();
    if (!isMovieFrozen) {
        const std::vector<uint32_t> controlIds = mod.controlObjectIds;
        gameState_.lastSimPerf.controlObjectCount += static_cast<uint32_t>(controlIds.size());
        for (uint32_t coHandle : controlIds) {
            if (auto* co = FindControlObject(coHandle); co && !co->deletedInEngine && co->activeOnModule) {
                InvokeHandler(coHandle, "OnFrame");
            }
        }

        auto* modAfterCo = FindModule(modHandle);
        if (!modAfterCo || modAfterCo->deletedInEngine) {
            return;
        }

        const std::vector<uint32_t> childIds = modAfterCo->childObjectIds;
        for (uint32_t childHandle : childIds) {
            if (auto* obj = FindObject(childHandle); obj && !obj->deletedInEngine) {
                InvokeHandler(childHandle, "OnFrame");
            }
        }

        // 2b. OnFrame() on Sprite tree (respecting visible || callOnFrameWhileHidden)
        // SRC: JavaChromeEngine/Menu/Sprite.java:37 (CallOnFrameWhileHidden), ChromeEngine2.c:17777 (RE-026)
        auto* modForSprites = FindModule(modHandle);
        if (modForSprites && !modForSprites->deletedInEngine) {
            std::vector<uint32_t> spriteQueue;
            std::function<void(uint32_t, bool)> collectSprites = [&](uint32_t sprH, bool parentVisible) {
                const auto* spr = FindSprite(sprH);
                if (!spr || spr->deletedInEngine) {
                    return;
                }
                const bool effVisible = parentVisible && spr->visible;
                if (effVisible || spr->callOnFrameWhileHidden) {
                    spriteQueue.push_back(sprH);
                }
                const auto kids = spr->children;
                for (uint32_t cH : kids) {
                    collectSprites(cH, effVisible);
                }
            };
            const auto roots = modForSprites->spriteMgr.rootSprites;
            for (uint32_t rootH : roots) {
                collectSprites(rootH, true);
            }
            for (uint32_t sprH : spriteQueue) {
                if (auto* spr = FindSprite(sprH); spr && !spr->deletedInEngine) {
                    InvokeHandler(sprH, "OnFrame");
                }
            }
        }
    }

    auto* modNow = FindModule(modHandle);
    const auto tOnF1 = std::chrono::steady_clock::now();
    gameState_.lastSimPerf.onFrameMs += std::chrono::duration<double, std::milli>(tOnF1 - tOnF0).count();
    if (!modNow || modNow->deletedInEngine) {
        return;
    }

    // 2c. Update MeshObject animations, attached children, broken glass, grass pushers (AFTER OnFrame, BEFORE physics)
    // SRC: ChromeEngine2.c:17822 (FUN_1000d930)
    const auto tW3d0 = std::chrono::steady_clock::now();
    UpdateModuleWorld3D(*modNow, modDt);
    const auto tW3d1 = std::chrono::steady_clock::now();
    gameState_.lastSimPerf.world3dMs += std::chrono::duration<double, std::milli>((tOnF0 - tPre0) + (tW3d1 - tW3d0)).count();

    modNow = FindModule(modHandle);
    if (!modNow || modNow->deletedInEngine) {
        return;
    }

    // Lazy removal of destroyed object handles (SRC: ChromeEngine2.c:17795)
    modNow->controlObjectIds.erase(
        std::remove_if(modNow->controlObjectIds.begin(), modNow->controlObjectIds.end(),
                       [this](uint32_t h) {
                           auto* o = FindObject(h);
                           return o == nullptr || o->deletedInEngine;
                       }),
        modNow->controlObjectIds.end());
    modNow->dynamicMeshObjectIds.erase(
        std::remove_if(modNow->dynamicMeshObjectIds.begin(), modNow->dynamicMeshObjectIds.end(),
                       [this](uint32_t h) {
                           auto* mo = FindMeshObject(h);
                           return mo == nullptr || mo->deletedInEngine || mo->isStaticMapMesh;
                       }),
        modNow->dynamicMeshObjectIds.end());
    modNow->activeOdeBipedHandles.erase(
        std::remove_if(modNow->activeOdeBipedHandles.begin(), modNow->activeOdeBipedHandles.end(),
                       [this](uint32_t h) {
                           auto* mo = FindMeshObject(h);
                           return mo == nullptr || mo->deletedInEngine;
                       }),
        modNow->activeOdeBipedHandles.end());
    modNow->childObjectIds.erase(
        std::remove_if(modNow->childObjectIds.begin(), modNow->childObjectIds.end(),
                       [this](uint32_t h) {
                           auto* o = FindObject(h);
                           return o == nullptr || o->deletedInEngine;
                       }),
        modNow->childObjectIds.end());

    // 3. Physics, ODE, FX & CallMethod timers (skipped when cutscene freezeGame == true)
    // SRC: ChromeEngine2.c:17760, 17888-17995, 243200 (FUN_101d5230)
    if (!isMovieFrozen) {
        const float gran = (modNow->phUpdateGranularity > 0.0f) ? modNow->phUpdateGranularity : 0.05f;
        float simTime = modNow->timer.prevTimeSec;
        const float frameStartSimTime = simTime;
        const float targetTime = modNow->timer.currentTimeSec;

        if (targetTime > simTime) {
            while (simTime < targetTime) {
                const float nextTime = std::min(simTime + gran, targetTime);
                const float subDt = nextTime - simTime;
                simTime = nextTime;
                modNow = FindModule(modHandle);
                if (!modNow || modNow->deletedInEngine) {
                    return;
                }
                // SRC: ChromeEngine2.c:17883-17888, 17958-17961 (CModule::Simulate -> CPhysics::Update(subDt) + OnUpdatePhysics(simTime))
                const auto tPhys0 = std::chrono::steady_clock::now();
                UpdateControlObjectPhysics(*modNow, subDt, simTime);
                const auto tTh0 = std::chrono::steady_clock::now();
                gameState_.lastSimPerf.physicsMs += std::chrono::duration<double, std::milli>(tTh0 - tPhys0).count();
                modNow = FindModule(modHandle);
                if (!modNow || modNow->deletedInEngine) {
                    return;
                }
                UpdateTimeHandlers(*modNow, simTime);
                gameState_.lastSimPerf.timeHandlerMs +=
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tTh0).count();
            }
            const auto tOde0 = std::chrono::steady_clock::now();
            // Step ODE physics world at fixed 64 Hz (0.015625 s) via accumulator
            // SRC: ChromeEngine2.c:18195-18275 (FUN_1000e900: CLevel::Update -> CODEPhysicsManager::Update)
            modNow = FindModule(modHandle);
            if (modNow && !modNow->deletedInEngine && modNow->odeWorld) {
                modNow->odeWorld->SetTerrainSampler(&modNow->terrainSampler);
                modNow->odeWorld->SetCollisionWorld(&modNow->collisionWorld);
                modNow->odeWorld->Update(targetTime - frameStartSimTime, modNow->timer.speedUp);
            }
            // Sync active ODE Biped ragdolls into MeshObject elementWorldOverrides (FUN_1018f6d0 / FUN_1018f730)
            // SRC: ChromeEngine2.c:200854-201020 (FUN_1018f6d0 / FUN_1018f730)
            modNow = FindModule(modHandle);
            if (modNow && !modNow->deletedInEngine) {
                UpdateMeshOdeBipeds(*modNow);
            }
            const auto tFx0 = std::chrono::steady_clock::now();
            gameState_.lastSimPerf.odeMs += std::chrono::duration<double, std::milli>(tFx0 - tOde0).count();

            // Update FX & Particle System per frame (RE-031)
            // SRC: ChromeEngine2.c:173000-173004 (FUN_10162ea0: fxTimeMs = levelTimeSec * 1000.0f)
            modNow = FindModule(modHandle);
            if (modNow && !modNow->deletedInEngine && modNow->fxManager) {
                float camPos[3] = {0.0f, 0.0f, 0.0f};
                if (const auto* cam = FindCamera(modNow->activeCameraHandle)) {
                    camPos[0] = cam->pos[0];
                    camPos[1] = cam->pos[1];
                    camPos[2] = cam->pos[2];
                } else {
                    for (const auto& v : modNow->views) {
                        if (v.active && v.cameraId != 0) {
                            if (const auto* vcam = FindCamera(v.cameraId)) {
                                camPos[0] = vcam->pos[0];
                                camPos[1] = vcam->pos[1];
                                camPos[2] = vcam->pos[2];
                                break;
                            }
                        }
                    }
                }
                auto resolveTransform = [this](uint32_t objH, int32_t elemIdx, const std::string& elemName,
                                               chrome::fx::FxObjectTransform& outTr) -> bool {
                    return ResolveFxAttachmentTransform(objH, elemIdx, elemName, outTr);
                };
                modNow->fxManager->Update(targetTime - frameStartSimTime,
                                          camPos,
                                          targetTime,
                                          &modNow->terrainSampler,
                                          &modNow->collisionWorld,
                                          resolveTransform);
            }
            const auto tFx1 = std::chrono::steady_clock::now();
            gameState_.lastSimPerf.fxMs += std::chrono::duration<double, std::milli>(tFx1 - tFx0).count();
        } else {
            const auto tTh0 = std::chrono::steady_clock::now();
            UpdateTimeHandlers(*modNow, targetTime);
            gameState_.lastSimPerf.timeHandlerMs +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tTh0).count();
        }
    }

    // 4. OnPostUpdate() on active ControlObjects (m+0xcc) and non-spatial GameObjects (m+0xdc, e.g. CameraPlayer)
    // SRC: ChromeEngine2.c:18000-18030 (CModule::Simulate -> FUN_100a4af0), ChromeEngine2.c:81272 (FUN_100a4af0),
    //      JavaChromeEngine/GameObject.java:1285-1286
    if (!isMovieFrozen) {
        modNow = FindModule(modHandle);
        if (!modNow || modNow->deletedInEngine) {
            return;
        }
        const auto tPost0 = std::chrono::steady_clock::now();
        const std::vector<uint32_t> postControlIds = modNow->controlObjectIds;
        for (uint32_t coHandle : postControlIds) {
            if (auto* co = FindControlObject(coHandle); co && !co->deletedInEngine && co->activeOnModule) {
                InvokeHandler(coHandle, "OnPostUpdate");
            }
        }

        modNow = FindModule(modHandle);
        if (!modNow || modNow->deletedInEngine) {
            gameState_.lastSimPerf.postUpdateMs +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tPost0).count();
            return;
        }
        const std::vector<uint32_t> postChildIds = modNow->childObjectIds;
        for (uint32_t childHandle : postChildIds) {
            if (auto* obj = FindObject(childHandle); obj && !obj->deletedInEngine) {
                InvokeHandler(childHandle, "OnPostUpdate");
            }
        }
        gameState_.lastSimPerf.postUpdateMs +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tPost0).count();
    }
}

// ============================================================================
// State System: SetStateNew / StateChanged / IgnoreHandler / InvokeHandler
// SRC: GameObject.java:78, 84, 183-294, State.java:1-26,
//      ChromeEngine2.c:78274 (FUN_1009ff70), 78298 (FUN_1009ffc0), 78675 (FUN_100a0530)
// ============================================================================

bool RuntimeJniBridge::SetObjectStateNew(uint32_t objectHandle, const std::string& stateName) {
    // SRC: GameObject.java:183-294
    if (env_ == nullptr || objectHandle == 0 || stateName.empty()) {
        return false;
    }
    auto* obj = FindObject(objectHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef || !gameObjectCreateStateObjMid_) {
        return false;
    }

    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject thiz = static_cast<jobject>(obj->javaGlobalRef);
    jmethodID createStateMid = static_cast<jmethodID>(gameObjectCreateStateObjMid_);

    auto tryOuterClass = [&](jclass outerCls) -> bool {
        if (outerCls == nullptr) {
            return false;
        }
        const std::string outerName = GetJniClassName(env, outerCls);
        if (outerName.empty()) {
            return false;
        }
        const std::string candidateName = outerName + "$" + stateName;
        jclass innerCls = env->FindClass(candidateName.c_str());
        if (innerCls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) {
                env->ExceptionClear();
            }
            return false;
        }
        const jboolean created = env->CallBooleanMethod(thiz, createStateMid, innerCls, outerCls);
        env->DeleteLocalRef(innerCls);
        if (env->ExceptionCheck() == JNI_TRUE) {
            RecordException(("CreateStateObject " + candidateName).c_str());
            return false;
        }
        return created == JNI_TRUE;
    };

    // 1. Check CurrentState$stateName first if object already has a state
    // SRC: GameObject.java:240-260
    if (obj->currentStateGlobalRef != nullptr) {
        jclass curStateCls = env->GetObjectClass(static_cast<jobject>(obj->currentStateGlobalRef));
        if (curStateCls != nullptr) {
            const bool ok = tryOuterClass(curStateCls);
            env->DeleteLocalRef(curStateCls);
            if (ok) {
                return true;
            }
        }
    }

    // 2. Walk up the class hierarchy of thiz looking for Class$stateName
    // SRC: GameObject.java:262-290
    jclass cls = env->GetObjectClass(thiz);
    while (cls != nullptr) {
        const bool ok = tryOuterClass(cls);
        if (ok) {
            env->DeleteLocalRef(cls);
            return true;
        }
        jclass superCls = env->GetSuperclass(cls);
        env->DeleteLocalRef(cls);
        cls = superCls;
    }

    HandleJavaLog("ERROR", "SetStateNew: state '" + stateName + "' not found on " + obj->className);
    return false;
}

void RuntimeJniBridge::OnObjectStateChanged(uint32_t objectHandle, void* stateJObj) {
    // SRC: GameObject.java:78, ChromeEngine2.c:78274 (FUN_1009ff70)
    if (env_ == nullptr || objectHandle == 0) {
        return;
    }
    auto* obj = FindObject(objectHandle);
    if (!obj) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    if (obj->currentStateGlobalRef != nullptr) {
        env->DeleteGlobalRef(static_cast<jobject>(obj->currentStateGlobalRef));
        obj->currentStateGlobalRef = nullptr;
    }
    if (stateJObj != nullptr) {
        obj->currentStateGlobalRef = env->NewGlobalRef(static_cast<jobject>(stateJObj));
        jclass stateCls = env->GetObjectClass(static_cast<jobject>(stateJObj));
        if (stateCls != nullptr) {
            obj->currentStateName = GetJniClassName(env, stateCls);
            env->DeleteLocalRef(stateCls);
        } else {
            obj->currentStateName.clear();
        }
    } else {
        obj->currentStateName.clear();
    }
    obj->ignoredHandlers.clear();
    obj->InvalidateStateHandlerCache();
    chrome::diag::RecordEvent(
        "State",
        "h=" + std::to_string(objectHandle) + " class=" + obj->className +
            " name=\"" + obj->name + "\" state=" +
            (obj->currentStateName.empty() ? "<none>" : obj->currentStateName));
}

void RuntimeJniBridge::IgnoreObjectHandler(uint32_t objectHandle, const std::string& handlerName) {
    // SRC: GameObject.java:84
    if (auto* obj = FindObject(objectHandle); obj && !handlerName.empty()) {
        obj->ignoredHandlers.insert(handlerName);
    }
}

bool RuntimeJniBridge::InvokeHandler(uint32_t objectHandle, const char* methodName) {
    // SRC: ChromeEngine2.c:78298-78325 (FUN_1009ffc0 cached jmethodID lookup),
    //      78675-78695 (FUN_100a0530 state-first dispatch), 81255-81275 (FUN_100a4ad0/FUN_100a4af0), GameObject.java:84
    if (env_ == nullptr || objectHandle == 0 || methodName == nullptr || methodName[0] == '\0') {
        return false;
    }
    auto* obj = FindObject(objectHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (!obj->ignoredHandlers.empty() && obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }

    RuntimeGameObject::CachedJniHandler* slot = nullptr;
    void* baseEmptyObjMid = nullptr;
    void* baseEmptyStateMid = nullptr;
    if (std::strcmp(methodName, "OnFrame") == 0) {
        slot = &obj->cachedOnFrame;
        baseEmptyObjMid = baseGameObjectOnFrameMid_;
        baseEmptyStateMid = baseStateOnFrameMid_;
    } else if (std::strcmp(methodName, "OnPostUpdate") == 0) {
        slot = &obj->cachedOnPostUpdate;
        baseEmptyObjMid = baseGameObjectOnPostUpdateMid_;
        baseEmptyStateMid = baseStateOnPostUpdateMid_;
    } else {
        slot = &obj->cachedHandlers[methodName];
    }

    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // Check CurrentState override first (CGameObject+0x14), resolving jmethodID once per state change (FUN_1009ffc0)
    if (obj->currentStateGlobalRef != nullptr) {
        jobject stateObj = static_cast<jobject>(obj->currentStateGlobalRef);
        if (!slot->stateResolved) {
            jclass stateCls = env->GetObjectClass(stateObj);
            jmethodID mid = nullptr;
            if (stateCls != nullptr) {
                mid = env->GetMethodID(stateCls, methodName, "()V");
                env->DeleteLocalRef(stateCls);
                if (env->ExceptionCheck() == JNI_TRUE) {
                    env->ExceptionClear();
                    mid = nullptr;
                }
            }
            // Skip unoverridden empty base State method (HotSpot returns identical jmethodID when not overridden)
            // SRC: ChromeEngine2.c:78303-78328 (FUN_1009ffc0), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.1
            if (baseEmptyStateMid != nullptr && static_cast<void*>(mid) == baseEmptyStateMid) {
                mid = nullptr;
            }
            slot->stateMethodId = mid;
            slot->stateResolved = true;
        }
        if (slot->stateMethodId != nullptr) {
            env->CallVoidMethod(stateObj, static_cast<jmethodID>(slot->stateMethodId));
            if (env->ExceptionCheck() == JNI_TRUE) {
                RecordException(methodName);
                return false;
            }
            return true;
        }
    }

    // Fallback to GameObject instance method (CGameObject+0x10), resolved once per object lifetime (FUN_100a0530)
    jobject objRef = static_cast<jobject>(obj->javaGlobalRef);
    if (!slot->objResolved) {
        jclass objCls = env->GetObjectClass(objRef);
        jmethodID mid = nullptr;
        if (objCls != nullptr) {
            mid = env->GetMethodID(objCls, methodName, "()V");
            env->DeleteLocalRef(objCls);
            if (env->ExceptionCheck() == JNI_TRUE) {
                env->ExceptionClear();
                mid = nullptr;
            }
        }
        // Skip unoverridden empty base GameObject.OnFrame/OnPostUpdate (0 JNI calls for ~85-95% of scene objects)
        // SRC: ChromeEngine2.c:78303-78328 (FUN_1009ffc0), 78675-78695 (FUN_100a0530), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.1
        if (baseEmptyObjMid != nullptr && static_cast<void*>(mid) == baseEmptyObjMid) {
            mid = nullptr;
        }
        slot->objMethodId = mid;
        slot->objResolved = true;
    }
    if (slot->objMethodId == nullptr) {
        return false;
    }
    env->CallVoidMethod(objRef, static_cast<jmethodID>(slot->objMethodId));
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException(methodName);
        return false;
    }
    return true;
}

// ============================================================================
// CallOnFrameEnd (CGame+0x7d0) & CTimeHandlerManager (Module+0x3a0)
// SRC: ChromeEngine2.c:239974-240120, 242850-243720, GameObject.java:593-761
// ============================================================================

RuntimeRegisteredCallMethod* RuntimeJniBridge::FindRegisteredCallMethod(uint32_t handle) const {
    return static_cast<RuntimeRegisteredCallMethod*>(
        handles_.Resolve(handle, RuntimeHandleType::RegisteredCallMethod));
}

RuntimeModule* RuntimeJniBridge::ResolveOwnerModule(const RuntimeGameObject* obj) const {
    if (obj == nullptr) {
        return nullptr;
    }
    if (obj->handleType == RuntimeHandleType::Module) {
        return FindModule(obj->handleId);
    }
    if (obj->ownerModuleHandle != 0) {
        return FindModule(obj->ownerModuleHandle);
    }
    return nullptr;
}

std::vector<uint32_t> RuntimeJniBridge::CollectObjectsByClass(const std::string& className,
                                                              bool includeSubclasses,
                                                              uint32_t filterModuleHandle) const {
    // SRC: ChromeEngine2.c:88670-88975 (FUN_100bc160 GetObjectsOfClass, FUN_100bc370 GetObjectsFromClass,
    //      FUN_100bc590 GetObjectsFromClassModule), JavaChromeEngine/GameObject.java:1512-1529
    std::vector<uint32_t> result;
    if (env_ == nullptr || className.empty()) {
        return result;
    }

    JNIEnv* env = static_cast<JNIEnv*>(env_);
    std::string jniClassName = className;
    std::replace(jniClassName.begin(), jniClassName.end(), '.', '/');

    jclass targetCls = env->FindClass(jniClassName.c_str());
    if (targetCls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        if (targetCls != nullptr) {
            env->DeleteLocalRef(targetCls);
        }
        return result;
    }

    const RuntimeModule* filterMod = (filterModuleHandle != 0) ? FindModule(filterModuleHandle) : nullptr;
    if (filterModuleHandle != 0 && filterMod == nullptr) {
        env->DeleteLocalRef(targetCls);
        return result;
    }

    for (const auto& [handle, objPtr] : ownedObjects_) {
        if (!objPtr || objPtr->deletedInEngine || objPtr->javaGlobalRef == nullptr) {
            continue;
        }
        if (filterMod != nullptr && ResolveOwnerModule(objPtr.get()) != filterMod) {
            continue;
        }
        jobject objRef = static_cast<jobject>(objPtr->javaGlobalRef);
        bool matches = false;
        if (includeSubclasses) {
            matches = (env->IsInstanceOf(objRef, targetCls) == JNI_TRUE);
        } else {
            jclass objCls = env->GetObjectClass(objRef);
            if (objCls != nullptr) {
                matches = (env->IsSameObject(objCls, targetCls) == JNI_TRUE);
                env->DeleteLocalRef(objCls);
            }
        }
        if (matches) {
            result.push_back(handle);
        }
    }

    env->DeleteLocalRef(targetCls);
    // Preserve deterministic creation order matching DAT_10424f44 global object list (ChromeEngine2.c:88729)
    std::sort(result.begin(), result.end());
    return result;
}

uint32_t RuntimeJniBridge::RegisterCallMethod(uint32_t objectHandle, const std::string& methodName) {
    // SRC: ChromeEngine2.c:243557 (FUN_101d5740), GameObject.java:593-600
    auto* obj = FindObject(objectHandle);
    if (!obj || obj->deletedInEngine || methodName.empty()) {
        return 0;
    }
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        // Fallback to latest active module if object was created before module assignment
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return 0;
    }

    auto rec = std::make_unique<RuntimeRegisteredCallMethod>();
    rec->ownerModuleHandle = mod->handleId;
    rec->targetObjectHandle = objectHandle;
    rec->methodName = methodName;
    const uint32_t handle = handles_.Allocate(rec.get(), RuntimeHandleType::RegisteredCallMethod);
    rec->handleId = handle;
    mod->registeredCallMethods.push_back(std::move(rec));
    return handle;
}

void RuntimeJniBridge::QueueFrameEndCall(uint32_t objectHandle, const std::string& methodName) {
    // SRC: ChromeEngine2.c:239974 (FUN_101d0c50) — deduplicate by (targetHandle, methodName)
    if (objectHandle == 0 || methodName.empty()) {
        return;
    }
    auto* obj = FindObject(objectHandle);
    if (!obj || obj->deletedInEngine) {
        return;
    }
    for (const auto& existing : gameState_.frameEndCalls) {
        if (existing.targetHandle == objectHandle && existing.methodName == methodName) {
            return;
        }
    }
    gameState_.frameEndCalls.push_back(RuntimeFrameEndCall{objectHandle, methodName});
}

void RuntimeJniBridge::QueueFrameEndCallById(uint32_t objectHandle, uint32_t funcHandle) {
    // SRC: ChromeEngine2.c:240050 (FUN_101d0cf0), GameObject.java:610
    auto* rec = FindRegisteredCallMethod(funcHandle);
    if (!rec) {
        return;
    }
    const uint32_t target = (objectHandle != 0) ? objectHandle : rec->targetObjectHandle;
    QueueFrameEndCall(target, rec->methodName);
}

size_t RuntimeJniBridge::FlushFrameEndCalls() {
    // SRC: ChromeEngine2.c:240080 (FUN_101d0da0)
    if (gameState_.frameEndCalls.empty()) {
        return 0;
    }
    std::vector<RuntimeFrameEndCall> batch = std::move(gameState_.frameEndCalls);
    gameState_.frameEndCalls.clear();

    size_t executed = 0;
    for (const auto& call : batch) {
        if (call.targetHandle == 0) {
            continue;
        }
        if (InvokeHandler(call.targetHandle, call.methodName.c_str())) {
            ++executed;
        }
    }
    return executed;
}

void RuntimeJniBridge::ScheduleTimeHandler(uint32_t objectHandle,
                                           const std::string& methodName,
                                           float intervalOrMin,
                                           float maxTime,
                                           float delayTime,
                                           bool periodic,
                                           bool useMinMax) {
    // SRC: ChromeEngine2.c:242855 (FUN_101d4be0), 242945 (FUN_101d4d50), 242994 (FUN_101d4df0)
    auto* obj = FindObject(objectHandle);
    if (!obj || obj->deletedInEngine || methodName.empty()) {
        return;
    }
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }

    if (periodic) {
        // CallMethodEvery* replaces previous entries for the same (obj, methodName) (FUN_101d4df0)
        DisableCallMethod(objectHandle, methodName);
    }

    RuntimeTimeHandlerEntry entry{};
    entry.interval = std::max(0.0f, intervalOrMin);
    entry.maxMinusMin = useMinMax ? (maxTime - intervalOrMin) : 0.0f;
    entry.methodName = methodName;
    entry.targetHandle = objectHandle;
    entry.periodic = periodic;
    entry.frozen = obj->callMethodsFrozen;
    entry.useMinMax = useMinMax;

    if (entry.frozen) {
        entry.startTime = std::max(0.0f, entry.interval + delayTime);
    } else {
        entry.startTime = mod->timer.currentTimeSec + delayTime;
    }

    mod->timeHandlers.push_back(std::move(entry));
}

void RuntimeJniBridge::ScheduleTimeHandlerById(uint32_t objectHandle,
                                               uint32_t funcHandle,
                                               float intervalOrMin,
                                               float maxTime,
                                               float delayTime,
                                               bool periodic,
                                               bool useMinMax) {
    // SRC: ChromeEngine2.c:243503 (INVALID nMethodID check), GameObject.java:622-716
    auto* rec = FindRegisteredCallMethod(funcHandle);
    if (!rec) {
        return;
    }
    auto* obj = FindObject(objectHandle != 0 ? objectHandle : rec->targetObjectHandle);
    if (!obj) {
        return;
    }
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod || rec->ownerModuleHandle != mod->handleId) {
        HandleJavaLog("ERROR", "ScheduleTimeHandlerById: INVALID nMethodID (module mismatch)");
        return;
    }
    ScheduleTimeHandler(obj->handleId, rec->methodName, intervalOrMin, maxTime, delayTime, periodic, useMinMax);
}

void RuntimeJniBridge::DisableCallMethod(uint32_t objectHandle, const std::string& methodName) {
    // SRC: ChromeEngine2.c:242994 (FUN_101d4df0), GameObject.java:723
    auto* obj = FindObject(objectHandle);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == objectHandle && entry.methodName == methodName) {
            entry.targetHandle = 0;
        }
    }
    for (auto& entry : mod->disabledTimeHandlers) {
        if (entry.targetHandle == objectHandle && entry.methodName == methodName) {
            entry.targetHandle = 0;
        }
    }
}

void RuntimeJniBridge::DisableCallMethodById(uint32_t objectHandle, uint32_t funcHandle) {
    // SRC: ChromeEngine2.c:243503, GameObject.java:730
    auto* rec = FindRegisteredCallMethod(funcHandle);
    if (!rec) {
        return;
    }
    const uint32_t target = (objectHandle != 0) ? objectHandle : rec->targetObjectHandle;
    auto* obj = FindObject(target);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod || rec->ownerModuleHandle != mod->handleId) {
        HandleJavaLog("ERROR", "DisableCallMethodById: INVALID nMethodID (module mismatch)");
        return;
    }
    DisableCallMethod(target, rec->methodName);
}

void RuntimeJniBridge::DisableCallMethods(uint32_t objectHandle) {
    // SRC: ChromeEngine2.c:243319-243365 (FUN_101d53c0), GameObject.java:735
    auto* obj = FindObject(objectHandle);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == objectHandle) {
            mod->disabledTimeHandlers.push_back(entry);
            entry.targetHandle = 0;
        }
    }
}

void RuntimeJniBridge::EnableCallMethods(uint32_t objectHandle) {
    // SRC: ChromeEngine2.c:243370-243415, GameObject.java:740
    auto* obj = FindObject(objectHandle);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }
    std::vector<RuntimeTimeHandlerEntry> remaining;
    for (auto& entry : mod->disabledTimeHandlers) {
        if (entry.targetHandle == objectHandle) {
            mod->timeHandlers.push_back(std::move(entry));
        } else if (entry.targetHandle != 0) {
            remaining.push_back(std::move(entry));
        }
    }
    mod->disabledTimeHandlers = std::move(remaining);
}

void RuntimeJniBridge::FreezeCallMethods(uint32_t objectHandle) {
    // SRC: ChromeEngine2.c:243451 (FUN_101d5490), GameObject.java:745
    auto* obj = FindObject(objectHandle);
    if (!obj) {
        return;
    }
    obj->callMethodsFrozen = true;
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }
    const float curTime = mod->timer.currentTimeSec;
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == objectHandle && !entry.frozen) {
            const float remaining = (entry.interval - curTime) + entry.startTime;
            entry.startTime = std::max(0.0f, remaining);
            entry.frozen = true;
        }
    }
}

void RuntimeJniBridge::UnfreezeCallMethods(uint32_t objectHandle) {
    // SRC: ChromeEngine2.c:243475 (FUN_101d55a0), GameObject.java:750
    auto* obj = FindObject(objectHandle);
    if (!obj) {
        return;
    }
    obj->callMethodsFrozen = false;
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }
    const float curTime = mod->timer.currentTimeSec;
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == objectHandle && entry.frozen) {
            entry.startTime = curTime - (entry.interval - entry.startTime);
            entry.frozen = false;
        }
    }
}

void RuntimeJniBridge::FreezeCallMethodById(uint32_t objectHandle, uint32_t funcHandle) {
    // SRC: ChromeEngine2.c:243497 (FUN_101d55f0), GameObject.java:755
    auto* rec = FindRegisteredCallMethod(funcHandle);
    if (!rec) {
        return;
    }
    const uint32_t target = (objectHandle != 0) ? objectHandle : rec->targetObjectHandle;
    auto* obj = FindObject(target);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod || rec->ownerModuleHandle != mod->handleId) {
        HandleJavaLog("ERROR", "FreezeCallMethodById: INVALID nMethodID (module mismatch)");
        return;
    }
    const float curTime = mod->timer.currentTimeSec;
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == target && entry.methodName == rec->methodName && !entry.frozen) {
            const float remaining = (entry.interval - curTime) + entry.startTime;
            entry.startTime = std::max(0.0f, remaining);
            entry.frozen = true;
        }
    }
}

void RuntimeJniBridge::UnfreezeCallMethodById(uint32_t objectHandle, uint32_t funcHandle) {
    // SRC: ChromeEngine2.c:243525 (FUN_101d5640), GameObject.java:760
    auto* rec = FindRegisteredCallMethod(funcHandle);
    if (!rec) {
        return;
    }
    const uint32_t target = (objectHandle != 0) ? objectHandle : rec->targetObjectHandle;
    auto* obj = FindObject(target);
    auto* mod = ResolveOwnerModule(obj);
    if (!mod) {
        mod = FindModule(ActiveModuleHandle());
    }
    if (!mod || rec->ownerModuleHandle != mod->handleId) {
        HandleJavaLog("ERROR", "UnfreezeCallMethodById: INVALID nMethodID (module mismatch)");
        return;
    }
    const float curTime = mod->timer.currentTimeSec;
    for (auto& entry : mod->timeHandlers) {
        if (entry.targetHandle == target && entry.methodName == rec->methodName && entry.frozen) {
            entry.startTime = curTime - (entry.interval - entry.startTime);
            entry.frozen = false;
        }
    }
}

size_t RuntimeJniBridge::UpdateTimeHandlers(RuntimeModule& mod, float simTime) {
    // SRC: ChromeEngine2.c:243200-243280 (FUN_101d5230)
    // Snapshot tail count before executing callbacks so newly added entries run on the next tick.
    const uint32_t modHandle = mod.handleId;
    const size_t initialCount = mod.timeHandlers.size();
    size_t executed = 0;

    for (size_t i = 0; i < initialCount; ++i) {
        auto* modNow = FindModule(modHandle);
        if (!modNow || modNow->deletedInEngine || i >= modNow->timeHandlers.size()) {
            return executed;
        }
        auto& entry = modNow->timeHandlers[i];
        if (entry.targetHandle == 0 || entry.frozen) {
            continue;
        }

        float effectiveInterval = entry.interval;
        if (entry.useMinMax) {
            // SRC: ChromeEngine2.c:57005-57068 (FUN_1005b0e0/FUN_1005b120), 243240-243244 (FUN_101d5230: obj+0x29c unImportance)
            float unImportance = 0.0f;
            if (auto* co = FindControlObject(entry.targetHandle)) {
                unImportance = co->unImportance;
            }
            effectiveInterval = entry.interval + unImportance * entry.maxMinusMin;
        }

        if (simTime - entry.startTime >= effectiveInterval) {
            const uint32_t targetHandle = entry.targetHandle;
            const std::string methodName = entry.methodName;
            if (entry.periodic) {
                entry.startTime = simTime;
            } else {
                entry.targetHandle = 0;
            }
            if (InvokeHandler(targetHandle, methodName.c_str())) {
                ++executed;
            }
        }
    }

    // Second pass: compact erased entries (SRC: ChromeEngine2.c:243265)
    if (auto* modNow = FindModule(modHandle)) {
        modNow->timeHandlers.erase(
            std::remove_if(modNow->timeHandlers.begin(), modNow->timeHandlers.end(),
                           [](const RuntimeTimeHandlerEntry& e) { return e.targetHandle == 0; }),
            modNow->timeHandlers.end());
    }
    return executed;
}

void RuntimeJniBridge::RemoveObjectFromQueues(uint32_t objectHandle) {
    // SRC: ChromeEngine2.c:240111 (FUN_101d0e20), 243282 (FUN_101d5340), 120764 (CSpriteManager+0x3c)
    for (auto& call : gameState_.frameEndCalls) {
        if (call.targetHandle == objectHandle) {
            call.targetHandle = 0;
        }
    }
    for (auto& [h, obj] : ownedObjects_) {
        if (obj && obj->handleType == RuntimeHandleType::Module) {
            auto* mod = static_cast<RuntimeModule*>(obj.get());
            if (mod->spriteMgr.capturedSpriteHandle == objectHandle) {
                mod->spriteMgr.capturedSpriteHandle = 0;
            }
            for (auto& entry : mod->timeHandlers) {
                if (entry.targetHandle == objectHandle) {
                    entry.targetHandle = 0;
                }
            }
            for (auto& entry : mod->disabledTimeHandlers) {
                if (entry.targetHandle == objectHandle) {
                    entry.targetHandle = 0;
                }
            }
        }
    }
}

} // namespace chrome::jvm
