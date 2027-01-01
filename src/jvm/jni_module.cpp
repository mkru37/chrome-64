#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace chrome::jvm {

using detail::JStringToStdString;
using detail::RegisterClassNatives;
using detail::StdStringToJString;

namespace {

// ============================================================================
// 4. Module native implementations
// ============================================================================

void JNICALL JniModuleActivate(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->ActivateModule(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniModuleDeactivate(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DeactivateModule(b->ReadThisIdFromJava(thiz));
    }
}

jint JNICALL JniModuleAddViewI(JNIEnv*, jobject thiz, jobject camera, jint x, jint y, jint w, jint h) {
    // SRC: ChromeEngine2.c:23656 (FUN_1001f350 CLevelView+0x58 active=1), 23961-23997 (FUN_1001f7a0),
    //      JavaChromeEngine/Module.java:562 ("Dodaje i aktywuje nowy widok levelu")
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return -1;
    }
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) {
        return -1;
    }
    RuntimeView view{};
    view.viewId = mod->nextViewId++;
    view.cameraId = camera ? b->ReadThisIdFromJava(camera) : 0;
    view.x = static_cast<float>(x);
    view.y = static_cast<float>(y);
    view.w = static_cast<float>(w);
    view.h = static_cast<float>(h);
    view.active = true;
    // SRC: ChromeEngine2.c:23648-23649 (FUN_1001f350 CLevelView+0x78 clearColor=0, +0x79 clearDepth=0)
    view.forceClear = false;
    view.clearColor = false;
    view.clearDepth = false;
    mod->views.push_back(view);
    // SRC: ChromeEngine2.c:65524 (0x1d OnAttachedToView(I)V, RE-027)
    if (view.cameraId != 0) {
        if (auto* cam = b->FindCamera(view.cameraId)) {
            cam->attachedViewId = view.viewId;
        }
        b->InvokeCameraViewCallback(view.cameraId, "OnAttachedToView", view.viewId);
    }
    return view.viewId;
}

jint JNICALL JniModuleAddViewF(JNIEnv* env, jobject thiz, jobject camera, jfloat x, jfloat y, jfloat w, jfloat h) {
    // SRC: ChromeEngine2.c:24001-24024 (FUN_1001f860 multiplies normalized [0..1] view coords by screenWidth/screenHeight)
    auto* b = RuntimeJniBridge::ActiveInstance();
    const float sw = b ? static_cast<float>(std::max(1, b->GameState().screenWidth)) : 1024.0f;
    const float sh = b ? static_cast<float>(std::max(1, b->GameState().screenHeight)) : 768.0f;
    return JniModuleAddViewI(env, thiz, camera,
                             static_cast<jint>(std::floor(x * sw)),
                             static_cast<jint>(std::floor(y * sh)),
                             static_cast<jint>(std::floor(w * sw)),
                             static_cast<jint>(std::floor(h * sh)));
}

void JNICALL JniModuleActivateView(JNIEnv*, jobject thiz, jint viewId) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) {
        return;
    }
    for (auto& v : mod->views) {
        if (v.viewId == viewId) {
            v.active = true;
            break;
        }
    }
}

void JNICALL JniModuleDeactivateView(JNIEnv*, jobject thiz, jint viewId) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) {
        return;
    }
    for (auto& v : mod->views) {
        if (v.viewId == viewId) {
            v.active = false;
            break;
        }
    }
}

void JNICALL JniModuleForceClearView(JNIEnv*, jobject thiz, jint viewId, jboolean forceClear) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) {
        return;
    }
    for (auto& v : mod->views) {
        if (v.viewId == viewId) {
            // SRC: ChromeEngine2.c:24508-24514 (FUN_10020160 sets +0x78 clearColor and +0x79 clearDepth)
            const bool clr = (forceClear == JNI_TRUE);
            v.forceClear = clr;
            v.clearColor = clr;
            v.clearDepth = clr;
            break;
        }
    }
}

void JNICALL JniModuleSetViewCamera(JNIEnv*, jobject thiz, jint viewId, jobject camera) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) {
        return;
    }
    const uint32_t camId = camera ? b->ReadThisIdFromJava(camera) : 0;
    for (auto& v : mod->views) {
        if (v.viewId == viewId) {
            const uint32_t oldCamId = v.cameraId;
            v.cameraId = camId;
            // SRC: ChromeEngine2.c:65524 (0x1e OnDetachedFromView / 0x1d OnAttachedToView, RE-027)
            if (oldCamId != 0 && oldCamId != camId) {
                if (auto* oldCam = b->FindCamera(oldCamId)) {
                    oldCam->attachedViewId = -1;
                }
                b->InvokeCameraViewCallback(oldCamId, "OnDetachedFromView", viewId);
            }
            if (camId != 0 && camId != oldCamId) {
                if (auto* newCam = b->FindCamera(camId)) {
                    newCam->attachedViewId = viewId;
                }
                b->InvokeCameraViewCallback(camId, "OnAttachedToView", viewId);
            }
            break;
        }
    }
}

void JNICALL JniModuleAddSprite(JNIEnv*, jobject thiz, jobject sprite) {
    // SRC: JavaChromeEngine/GameObject.java:2661, ChromeEngine2.c:120583 (RE-026)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !sprite) {
        return;
    }
    const uint32_t modId = b->ReadThisIdFromJava(thiz);
    const uint32_t sprId = b->ReadThisIdFromJava(sprite);
    if (modId != 0 && sprId != 0) {
        b->AttachSpriteToModule(modId, sprId);
    }
}

void JNICALL JniModuleTimerStart(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:13066, Module.java:972 (RE-025)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
        mod->timer.stopped = false;
    }
}

void JNICALL JniModuleInitGrid(JNIEnv*, jobject thiz, jfloat x, jfloat y, jfloat z) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return;
    }
    if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
        mod->gridBounds[0] = x;
        mod->gridBounds[1] = y;
        mod->gridBounds[2] = z;
    }
}

// Per-module sound mute/unmute (pauses ONLY this module's ControlObject sounds & PlayWave streams)
// SRC: ChromeEngine2.c:17237-17264, 17339-17341 (FUN_1000d3f0/d520), 57656-57699 (FUN_10060150/1a0),
//      233596-233626 (FUN_101c7b60/ba0)
void JNICALL JniModuleMuteAllSounds(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b != nullptr && thiz != nullptr) {
        b->MuteAllSoundsForModule(b->ReadThisIdFromJava(thiz));
    }
}
void JNICALL JniModuleUnMuteAllSounds(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b != nullptr && thiz != nullptr) {
        b->UnMuteAllSoundsForModule(b->ReadThisIdFromJava(thiz));
    }
}
void JNICALL JniModuleListenerOnViewActive(JNIEnv*, jobject thiz, jint viewId, jboolean active) {
    // SRC: JavaChromeEngine/Module.java:547-715 (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            for (auto& v : mod->views) {
                if (v.viewId == viewId) {
                    v.listenerActive = (active == JNI_TRUE);
                    break;
                }
            }
        }
    }
}

void JNICALL JniModuleODEEnable(JNIEnv*, jobject thiz, jboolean enable) {
    // SRC: ChromeEngine2.c:18195-18275 (FUN_1000e900 EnableODE)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->odeEnabled = (enable == JNI_TRUE);
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->SetOdeEnabled(mod->odeEnabled);
            }
        }
    }
}
jboolean JNICALL JniModuleIsODEEnable(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:18195-18275 (FUN_1000e900 EnableODE)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return (mod->odeWorld ? mod->odeWorld->IsOdeEnabled() : mod->odeEnabled) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}
void JNICALL JniModuleODERenderEnable(JNIEnv*, jobject thiz, jboolean enable) {
    // SRC: ChromeEngine2.c:107709-108110 (EnableRender)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->odeRenderEnabled = (enable == JNI_TRUE);
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->SetRenderEnabled(mod->odeRenderEnabled);
            }
        }
    }
}
jboolean JNICALL JniModuleIsODERenderEnable(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return (mod->odeWorld ? mod->odeWorld->IsRenderEnabled() : mod->odeRenderEnabled) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}
void JNICALL JniModuleEnableODEInterlace(JNIEnv*, jobject thiz, jboolean enable) {
    // SRC: ChromeEngine2.c:107709-108110 (EnableUpdateInterlace)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->Config().enableUpdateInterlace = (enable == JNI_TRUE);
            }
        }
    }
}
void JNICALL JniModuleEnableODEFixedTime(JNIEnv*, jobject thiz, jboolean enable) {
    // SRC: ChromeEngine2.c:18195-18275 (EnableFixedUpdateTime)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->Config().enableFixedUpdateTime = (enable == JNI_TRUE);
            }
        }
    }
}
void JNICALL JniModuleSetODEFixedTime(JNIEnv*, jobject thiz, jfloat stepSec) {
    // SRC: ChromeEngine2.c:18195-18275 (SetFixedUpdateTime)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->SetStepSize(stepSec);
            }
        }
    }
}
void JNICALL JniModuleInitFXSystem(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:166191-166262 (FUN_1014aa50), 172750 (CFXManager::Create)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InitFxDefinitions();
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            b->EnsureModuleFxManager(*mod);
        }
    }
}
void JNICALL JniModuleSetODEMinMaxTime(JNIEnv*, jobject thiz, jfloat minSec, jfloat maxSec) {
    // SRC: ChromeEngine2.c:107709-108110 (SetMinUpdateTime / SetMaxUpdateTime)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (auto* w = b->EnsureModuleOdeWorld(*mod)) {
                w->Config().minUpdateTime = minSec;
                w->Config().maxUpdateTime = maxSec;
            }
        }
    }
}

void JNICALL JniModuleSetPhUpdateGranularity(JNIEnv*, jobject thiz, jfloat gran) {
    // SRC: JavaChromeEngine/Module.java (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->phUpdateGranularity = gran;
        }
    }
}
jfloat JNICALL JniModuleGetPhUpdateGranularity(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Module.java (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return mod->phUpdateGranularity;
        }
    }
    return 0.05f;
}
jfloat JNICALL JniModuleGetPhysicsLastUpdateTime(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Module.java (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return mod->physicsLastUpdateTime;
        }
    }
    return 0.0f;
}
void JNICALL JniModuleSetPhysicsLastUpdateTime(JNIEnv*, jobject thiz, jfloat t) {
    // SRC: JavaChromeEngine/Module.java (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->physicsLastUpdateTime = t;
        }
    }
}

jboolean JNICALL JniModuleTerrainRecalcErrors(JNIEnv*, jobject thiz, jfloat errParam) {
    // SRC: ChromeEngine2.c:32765-32870 (FUN_1002c910 CMipMapTerrainBlock error recalc),
    //      34957-34964 (FUN_10030e40 Module JNI registration), 36162 (s_Terrain_RecalcErrors),
    //      JavaChromeGame/ChromeModule.java:260 (RE-009 / RE-024 / E11-03)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (errParam > 0.0f) {
                mod->terrainHeightErrorParam = errParam;
            }
            mod->terrainErrorsDirty = true;
        }
    }
    return JNI_FALSE;
}
void JNICALL JniModuleSetMeshCullSize(JNIEnv*, jobject thiz, jfloat sz) {
    // SRC: JavaChromeEngine/Module.java (RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->meshCullSize = sz;
        }
    }
}

// Module Group A — Lifecycle, objects, timer and grid (RE-024 section 4.2)
// SRC: JavaChromeEngine/Module.java:1-1400
void JNICALL JniModuleAddControlObject(JNIEnv*, jobject thiz, jobject coObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !coObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return;
    const uint32_t coHandle = b->ReadThisIdFromJava(coObj);
    if (coHandle == 0) return;
    if (std::find(mod->controlObjectIds.begin(), mod->controlObjectIds.end(), coHandle) == mod->controlObjectIds.end()) {
        mod->controlObjectIds.push_back(coHandle);
    }
    if (auto* mo = b->FindMeshObject(coHandle); mo && !mo->isStaticMapMesh) {
        if (std::find(mod->dynamicMeshObjectIds.begin(), mod->dynamicMeshObjectIds.end(), coHandle) ==
            mod->dynamicMeshObjectIds.end()) {
            mod->dynamicMeshObjectIds.push_back(coHandle);
        }
    }
    if (auto* co = b->FindControlObject(coHandle)) {
        co->ownerModuleHandle = mod->handleId;
    }
}

void JNICALL JniModuleRemoveControlObject(JNIEnv*, jobject thiz, jobject coObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !coObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return;
    const uint32_t coHandle = b->ReadThisIdFromJava(coObj);
    auto& ids = mod->controlObjectIds;
    ids.erase(std::remove(ids.begin(), ids.end(), coHandle), ids.end());
    auto& dmIds = mod->dynamicMeshObjectIds;
    dmIds.erase(std::remove(dmIds.begin(), dmIds.end(), coHandle), dmIds.end());
    auto& bipIds = mod->activeOdeBipedHandles;
    bipIds.erase(std::remove(bipIds.begin(), bipIds.end(), coHandle), bipIds.end());
    if (auto* co = b->FindControlObject(coHandle)) {
        if (co->ownerModuleHandle == mod->handleId) {
            co->ownerModuleHandle = 0;
        }
    }
}

jobject JNICALL JniModuleGetObjectByID(JNIEnv* env, jobject thiz, jint objId) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return nullptr;
    auto it = mod->mapObjectIdToHandle.find(objId);
    if (it == mod->mapObjectIdToHandle.end()) return nullptr;
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(it->second));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

jstring JNICALL JniModuleGetModulePath(JNIEnv* env, jobject thiz) {
    // SRC: ChromeEngine2.c:16115 (FUN_1000b620 CModule+0xb84 = FUN_101ffc60(CGame+0x68c, '\x01')),
    //      ChromeEngine2.c:269741-269764 (FUN_101ffc60 strips filename and appends trailing '/'),
    //      JavaChromeGame/NewAI/WaypointSystem/WaypointSystem.java:312-324 (expects directory + trailing slash for Waypoints.zip),
    //      JavaChromeGame/NetModule/Levels/ModuleNet.java:832
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return StdStringToJString(env, "");
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod || mod->mapPath.empty()) return StdStringToJString(env, "");
    const size_t slashPos = mod->mapPath.find_last_of("/\\");
    if (slashPos == std::string::npos) {
        return StdStringToJString(env, "");
    }
    std::string dirPath = mod->mapPath.substr(0, slashPos);
    dirPath.push_back('/');
    return StdStringToJString(env, dirPath);
}

jstring JNICALL JniModuleGetComment(JNIEnv* env, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return StdStringToJString(env, "");
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    return StdStringToJString(env, mod ? mod->comment : std::string());
}

jint JNICALL JniModuleGetNextIDValue(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Module.java:1201, docs/re/RE-029-save-load-and-quicksave.md §4.3
    // Must return nextObjectId WITHOUT incrementing it.
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return mod->nextObjectId;
        }
    }
    return 1;
}

void JNICALL JniModuleSetNextIDValue(JNIEnv*, jobject thiz, jint nextId) {
    // SRC: JavaChromeEngine/Module.java:1202, docs/re/RE-029-save-load-and-quicksave.md §4.3
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->nextObjectId = nextId;
        }
    }
}

void JNICALL JniModuleSaveExpressionVarMan(JNIEnv*, jobject, jobject chunkObj) {
    // SRC: ChromeEngine2.c:70656-70720 (FUN_100969f0: int32 count + count*(string name, int32 varType +0x24, int32 value +0x04))
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!fc) return;
    const auto& vars = b->MissionScript().Variables();
    fc->SaveInt(static_cast<int32_t>(vars.size()));
    for (const auto& [name, val] : vars) {
        fc->SaveString(name);
        fc->SaveInt(b->MissionScript().GetVariableType(name));
        fc->SaveInt(val);
    }
}

void JNICALL JniModuleLoadExpressionVarMan(JNIEnv*, jobject, jobject chunkObj) {
    // SRC: ChromeEngine2.c:70725-70835 (FUN_10096ae0: int32 count + count*(string name, int32 varType +0x24, int32 value +0x04))
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!fc) return;
    b->MissionScript().Clear();
    const int32_t count = fc->LoadInt();
    for (int32_t i = 0; i < count && fc->GetDataToRead() > 0; ++i) {
        const std::string name = fc->LoadChunkString();
        const int32_t varType = fc->LoadInt();
        const int32_t val = fc->LoadInt();
        if (!name.empty()) {
            b->MissionScript().SetVariableWithType(name, val, varType);
        }
    }
}

void JNICALL JniModuleSaveInput(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:75866-75925 (FUN_1009cac0: save exclusive key owner CInput+0xd4 & ordered key focus list CInput+0xc0)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mod || !fc) return;

    int32_t exclusiveKeyOwnerUid = -1;
    const uint32_t exclH = b->ExclusiveKeyOwnerHandle();
    if (exclH != 0) {
        if (auto* exclObj = b->FindObject(exclH);
            exclObj && !exclObj->deletedInEngine && exclObj->ownerModuleHandle == mod->handleId && exclObj->uniqueId >= 0) {
            exclusiveKeyOwnerUid = exclObj->uniqueId;
        }
    }
    // Fallback: if keyRequestedExclusive was set directly on an object without going through JNI
    if (exclusiveKeyOwnerUid < 0) {
        auto findExcl = [&](const std::vector<uint32_t>& ids) {
            for (uint32_t h : ids) {
                if (exclusiveKeyOwnerUid >= 0) break;
                if (auto* obj = b->FindObject(h); obj && !obj->deletedInEngine && obj->keyRequestedExclusive && obj->uniqueId >= 0) {
                    exclusiveKeyOwnerUid = obj->uniqueId;
                }
            }
        };
        findExcl(mod->childObjectIds);
        findExcl(mod->controlObjectIds);
    }

    // Collect ordered keyboard focus queue (CInput+0xc0), followed by any remaining keyRequested objects
    std::vector<int32_t> keyStackUids;
    std::unordered_set<uint32_t> seenHandles;
    for (uint32_t h : b->KeyRequestOrder()) {
        if (auto* obj = b->FindObject(h);
            obj && !obj->deletedInEngine && obj->ownerModuleHandle == mod->handleId && obj->keyRequested && obj->uniqueId >= 0) {
            if (seenHandles.insert(h).second) {
                keyStackUids.push_back(obj->uniqueId);
            }
        }
    }
    auto collectRemaining = [&](const std::vector<uint32_t>& ids) {
        for (uint32_t h : ids) {
            if (seenHandles.count(h) != 0) continue;
            if (auto* obj = b->FindObject(h); obj && !obj->deletedInEngine && obj->keyRequested && obj->uniqueId >= 0) {
                seenHandles.insert(h);
                keyStackUids.push_back(obj->uniqueId);
            }
        }
    };
    collectRemaining(mod->childObjectIds);
    collectRemaining(mod->controlObjectIds);

    fc->SaveInt(exclusiveKeyOwnerUid);
    fc->SaveInt(static_cast<int32_t>(keyStackUids.size()));
    for (int32_t uid : keyStackUids) {
        fc->SaveInt(uid);
    }
}

void JNICALL JniModuleLoadInput(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:75930-75990 (FUN_1009cda0: restore CInput+0xd4 exclusive key owner & CInput+0xc0 key queue
    //      WITHOUT clobbering independent mouseAxisRequested/mouseButtonRequested flags restored by CGameObject::NativeSGLoad)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mod || !fc) return;

    if (const uint32_t prevExcl = b->ExclusiveKeyOwnerHandle(); prevExcl != 0) {
        if (auto* prevObj = b->FindObject(prevExcl); !prevObj || prevObj->ownerModuleHandle == mod->handleId) {
            b->SetExclusiveKeyOwnerHandle(0);
        }
    }

    auto& order = b->MutableKeyRequestOrder();
    order.erase(std::remove_if(order.begin(), order.end(),
                               [&](uint32_t h) {
                                   const auto* obj = b->FindObject(h);
                                   return !obj || obj->ownerModuleHandle == mod->handleId;
                               }),
                order.end());

    auto clearKeyFlags = [&](const std::vector<uint32_t>& ids) {
        for (uint32_t h : ids) {
            if (auto* obj = b->FindObject(h)) {
                obj->keyRequested = false;
                obj->keyRequestedExclusive = false;
            }
        }
    };
    clearKeyFlags(mod->childObjectIds);
    clearKeyFlags(mod->controlObjectIds);

    const int32_t exclusiveKeyOwnerUid = fc->LoadInt();
    if (exclusiveKeyOwnerUid >= 0) {
        if (auto it = mod->mapObjectIdToHandle.find(exclusiveKeyOwnerUid); it != mod->mapObjectIdToHandle.end()) {
            if (auto* obj = b->FindObject(it->second)) {
                obj->keyRequestedExclusive = true;
                b->SetExclusiveKeyOwnerHandle(it->second);
            }
        }
    }

    const int32_t count = fc->LoadInt();
    for (int32_t i = 0; i < count && fc->GetDataToRead() >= 4; ++i) {
        const int32_t uid = fc->LoadInt();
        if (auto it = mod->mapObjectIdToHandle.find(uid); it != mod->mapObjectIdToHandle.end()) {
            if (auto* obj = b->FindObject(it->second)) {
                obj->keyRequested = true;
                if (std::find(order.begin(), order.end(), it->second) == order.end()) {
                    order.push_back(it->second);
                }
            }
        }
    }
}

void JNICALL JniModuleNativeSGSaveInteractionMap(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:210665-210735 (FUN_101a0770: bool exists, marker 0x0C, entries, marker 0x0E)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mod || !fc) return;

    std::vector<RuntimeControlObject*> registered;
    for (uint32_t h : mod->controlObjectIds) {
        if (auto* co = b->FindControlObject(h); co && co->inInteractionMap && co->uniqueId >= 0) {
            registered.push_back(co);
        }
    }
    const bool hasMap = !registered.empty();
    fc->SaveBool(hasMap);
    if (!hasMap) return;

    fc->SaveByte(0x0Cu);
    fc->SaveInt(static_cast<int32_t>(registered.size()));
    for (auto* co : registered) {
        fc->SaveInt(co->uniqueId);
        std::vector<int32_t> noInteractIds;
        for (uint32_t otherH : co->noInteractHandles) {
            if (auto* other = b->FindObject(otherH); other && other->uniqueId >= 0) {
                noInteractIds.push_back(other->uniqueId);
            }
        }
        fc->SaveInt(static_cast<int32_t>(noInteractIds.size()));
        for (int32_t otherUid : noInteractIds) {
            fc->SaveInt(otherUid);
        }
    }
    fc->SaveByte(0x0Eu);
}

void JNICALL JniModuleNativeSGLoadInteractionMap(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:210740-210815 (FUN_101a07f0: bool exists, marker 0x0C, entries, marker 0x0E)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mod || !fc) return;

    for (uint32_t h : mod->controlObjectIds) {
        if (auto* co = b->FindControlObject(h)) {
            co->inInteractionMap = false;
            co->noInteractHandles.clear();
        }
    }

    const bool hasMap = fc->LoadBool();
    if (!hasMap) return;

    const uint8_t startMarker = fc->LoadByte();
    if (startMarker != 0x0Cu) return;

    const int32_t count = fc->LoadInt();
    for (int32_t i = 0; i < count && fc->GetDataToRead() >= 8; ++i) {
        const int32_t uid = fc->LoadInt();
        const int32_t pairCount = fc->LoadInt();
        RuntimeControlObject* co = nullptr;
        if (auto it = mod->mapObjectIdToHandle.find(uid); it != mod->mapObjectIdToHandle.end()) {
            co = b->FindControlObject(it->second);
            if (co) co->inInteractionMap = true;
        }
        for (int32_t j = 0; j < pairCount && fc->GetDataToRead() >= 4; ++j) {
            const int32_t otherUid = fc->LoadInt();
            if (co) {
                if (auto oit = mod->mapObjectIdToHandle.find(otherUid); oit != mod->mapObjectIdToHandle.end()) {
                    co->noInteractHandles.insert(oit->second);
                }
            }
        }
    }
    (void)fc->LoadByte(); // end marker 0x0E
}

void JNICALL JniModuleDisableAllCallMethods(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->ClearDeferredCallsForModule(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniModuleTimerStop(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:13066, Module.java:976 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->timer.stopped = true;
        }
    }
}

void JNICALL JniModuleTimerSetSpeedUp(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: ChromeEngine2.c:13040, Module.java:963 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->timer.speedUp = v;
        }
    }
}

void JNICALL JniModuleTimerSetSmoothing(JNIEnv*, jobject thiz, jint v) {
    // SRC: ChromeEngine2.c:13135 (FUN_10007f00), Module.java:980 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            const size_t count = static_cast<size_t>(std::max<jint>(1, v));
            mod->timer.smoothingRing.assign(count, 0.0f);
            mod->timer.smoothingIndex = 0;
        }
    }
}

void JNICALL JniModuleTimerSetForceFromGameTimer(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: ChromeEngine2.c:13055, Module.java:984 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->timer.forceFromGameTimer = (v == JNI_TRUE);
        }
    }
}

void JNICALL JniModuleInitGrid8(JNIEnv*, jobject thiz, jfloat a, jfloat b0, jfloat c, jfloat d, jfloat e, jfloat f, jfloat g, jfloat h) {
    if (auto* br = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = br->FindModule(br->ReadThisIdFromJava(thiz))) {
            mod->gridExtents[0] = a; mod->gridExtents[1] = b0; mod->gridExtents[2] = c; mod->gridExtents[3] = d;
            mod->gridExtents[4] = e; mod->gridExtents[5] = f;  mod->gridExtents[6] = g; mod->gridExtents[7] = h;
        }
    }
}

void JNICALL JniModuleSetExtentsV(JNIEnv*, jobject thiz, jobject vecObj) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj != nullptr) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            b->ReadJavaVector(vecObj, mod->extents);
        }
    }
}

jboolean JNICALL JniModuleSetExtentsF(JNIEnv*, jobject thiz, jfloat x, jfloat y, jfloat z) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->extents[0] = x; mod->extents[1] = y; mod->extents[2] = z;
            return JNI_TRUE;
        }
    }
    return JNI_FALSE;
}

jobject JNICALL JniModuleGetExtents(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    return static_cast<jobject>(b->CreateJavaVector(mod->extents[0], mod->extents[1], mod->extents[2]));
}

void JNICALL JniModuleSetSimulateAllObjects(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->simulateAllObjects = (v == JNI_TRUE);
    }
}
jboolean JNICALL JniModuleGetSimulateAllObjects(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->simulateAllObjects ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniModuleSetRenderFlag(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->renderFlag = (v == JNI_TRUE);
    }
}
jboolean JNICALL JniModuleGetRenderFlag(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->renderFlag ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

void JNICALL JniModuleSetRenderAfterSprites(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->renderAfterSprites = (v == JNI_TRUE);
    }
}
void JNICALL JniModuleShowSprites(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: ChromeEngine2.c:120871 (CSpriteManager+0x98 showSprites) (RE-026)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            const bool show = (v == JNI_TRUE);
            mod->showSprites = show;
            mod->spriteMgr.showSprites = show;
        }
    }
}

void JNICALL JniModuleEnableInputs(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->inputsEnabled = (v == JNI_TRUE);
    }
}
jboolean JNICALL JniModuleInputsEnabled(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->inputsEnabled ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

// Module Group B — Cameras & 3D views (RE-024 section 4.2)
// SRC: JavaChromeEngine/Module.java:547-715, ChromeEngine2.c:24570-25050
RuntimeView* FindModuleView(RuntimeModule* mod, jint viewId) {
    if (!mod) return nullptr;
    for (auto& v : mod->views) {
        if (v.viewId == viewId) return &v;
    }
    return nullptr;
}

void JNICALL JniModuleActivateCamera(JNIEnv*, jobject thiz, jobject camObj) {
    // SRC: ChromeEngine2.c:65524 (0x1b OnActivate / 0x1c OnDeactivate, RE-027)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            const uint32_t oldCam = mod->activeCameraHandle;
            const uint32_t newCam = camObj ? b->ReadThisIdFromJava(camObj) : 0;
            if (oldCam != newCam) {
                if (oldCam != 0) {
                    b->InvokeHandler(oldCam, "OnDeactivate");
                }
                mod->activeCameraHandle = newCam;
                if (newCam != 0) {
                    b->InvokeHandler(newCam, "OnActivate");
                }
            }
        }
    }
}

jobject JNICALL JniModuleGetActiveCamera(JNIEnv* env, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod || mod->activeCameraHandle == 0) return nullptr;
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(mod->activeCameraHandle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

void JNICALL JniModuleRemoveView(JNIEnv*, jobject thiz, jint viewId) {
    // SRC: ChromeEngine2.c:65524 (0x1e OnDetachedFromView(I)V, RE-027)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            uint32_t detachedCam = 0;
            for (const auto& v : mod->views) {
                if (v.viewId == viewId) {
                    detachedCam = v.cameraId;
                    break;
                }
            }
            auto& vs = mod->views;
            vs.erase(std::remove_if(vs.begin(), vs.end(), [viewId](const RuntimeView& v) { return v.viewId == viewId; }), vs.end());
            if (detachedCam != 0) {
                if (auto* cam = b->FindCamera(detachedCam)) {
                    cam->attachedViewId = -1;
                }
                b->InvokeCameraViewCallback(detachedCam, "OnDetachedFromView", viewId);
            }
        }
    }
}

jint JNICALL JniModuleGetViewID(JNIEnv*, jobject thiz, jint index) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (index >= 0 && static_cast<size_t>(index) < mod->views.size()) {
                return mod->views[static_cast<size_t>(index)].viewId;
            }
        }
    }
    return -1;
}

void JNICALL JniModuleMoveViewToTop(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            auto& vs = mod->views;
            auto it = std::find_if(vs.begin(), vs.end(), [viewId](const RuntimeView& v) { return v.viewId == viewId; });
            if (it != vs.end() && it + 1 != vs.end()) {
                RuntimeView tmp = *it;
                vs.erase(it);
                vs.push_back(tmp);
            }
        }
    }
}

void JNICALL JniModuleMoveViewToBottom(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            auto& vs = mod->views;
            auto it = std::find_if(vs.begin(), vs.end(), [viewId](const RuntimeView& v) { return v.viewId == viewId; });
            if (it != vs.end() && it != vs.begin()) {
                RuntimeView tmp = *it;
                vs.erase(it);
                vs.insert(vs.begin(), tmp);
            }
        }
    }
}

void JNICALL JniModuleSetViewOriginI(JNIEnv*, jobject thiz, jint viewId, jint x, jint y) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            v->x = static_cast<float>(x);
            v->y = static_cast<float>(y);
        }
    }
}
void JNICALL JniModuleSetViewOriginF(JNIEnv*, jobject thiz, jint viewId, jfloat x, jfloat y) {
    // SRC: ChromeEngine2.c:24001-24024 (FUN_1001f860), JavaChromeEngine/Module.java:616-625
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            const float sw = static_cast<float>(std::max(1, b->GameState().screenWidth));
            const float sh = static_cast<float>(std::max(1, b->GameState().screenHeight));
            v->x = std::floor(x * sw);
            v->y = std::floor(y * sh);
        }
    }
}
jint JNICALL JniModuleGetViewOriginX(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) return static_cast<jint>(v->x);
    }
    return 0;
}
jint JNICALL JniModuleGetViewOriginY(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) return static_cast<jint>(v->y);
    }
    return 0;
}

void JNICALL JniModuleSetViewSizeI(JNIEnv*, jobject thiz, jint viewId, jint w, jint h) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            v->w = static_cast<float>(w);
            v->h = static_cast<float>(h);
        }
    }
}
void JNICALL JniModuleSetViewSizeF(JNIEnv*, jobject thiz, jint viewId, jfloat w, jfloat h) {
    // SRC: ChromeEngine2.c:24001-24024 (FUN_1001f860), JavaChromeEngine/Module.java:640-650
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            const float sw = static_cast<float>(std::max(1, b->GameState().screenWidth));
            const float sh = static_cast<float>(std::max(1, b->GameState().screenHeight));
            v->w = std::floor(w * sw);
            v->h = std::floor(h * sh);
        }
    }
}
jint JNICALL JniModuleGetViewSizeX(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) return static_cast<jint>(v->w);
    }
    return 0;
}
jint JNICALL JniModuleGetViewSizeY(JNIEnv*, jobject thiz, jint viewId) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) return static_cast<jint>(v->h);
    }
    return 0;
}

jobject JNICALL JniModuleGetViewCamera(JNIEnv* env, jobject thiz, jint viewId) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId);
    if (!v || v->cameraId == 0) return nullptr;
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(v->cameraId));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

void JNICALL JniModuleForceClearViewIndependent(JNIEnv*, jobject thiz, jint viewId, jboolean color, jboolean depth) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            v->clearColor = (color == JNI_TRUE);
            v->clearDepth = (depth == JNI_TRUE);
            v->forceClear = v->clearColor || v->clearDepth;
        }
    }
}

void JNICALL JniModuleViewRenderTerrain(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderTerrain = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewRenderTrees(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderTrees = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewRenderGrass(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderGrass = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewRenderWater(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderWater = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewRenderSky(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderSky = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewRenderObjects(JNIEnv*, jobject thiz, jint viewId, jboolean en) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->renderObjects = (en == JNI_TRUE);
    }
}
void JNICALL JniModuleViewVisionEffect(JNIEnv*, jobject thiz, jint viewId, jint effect) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) v->visionEffect = effect;
    }
}
void JNICALL JniModulePortalSystemActive(JNIEnv*, jobject thiz, jint viewId, jboolean active) {
    // SRC: JavaChromeEngine/Module.java:697-722, ChromeEngine2.c:25630-25760
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            v->portalSystemActive = (active == JNI_TRUE);
        }
    }
}
jboolean JNICALL JniModuleIsPortalSystemActive(JNIEnv*, jobject thiz, jint viewId) {
    // SRC: JavaChromeEngine/Module.java:697-722, ChromeEngine2.c:25630-25760
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* v = FindModuleView(b->FindModule(b->ReadThisIdFromJava(thiz)), viewId)) {
            return v->portalSystemActive ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}
jint JNICALL JniModuleCheckPortalSystemActive(JNIEnv*, jobject thiz, jobject camPosObj) {
    // SRC: JavaChromeEngine/Module.java:697-722, ChromeEngine2.c:25630-25760
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !camPosObj) return 0;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return 0;
    float camPos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(camPosObj, camPos);
    bool anyViewActive = false;
    for (const auto& v : mod->views) {
        if (v.portalSystemActive) {
            anyViewActive = true;
            break;
        }
    }
    return mod->portalSystem.CheckPortalSystemActive(camPos, anyViewActive);
}

// RE-033: Module PathMap (.pfm) & TerrainTypeMap (*_tt.png) JNI handlers
// SRC: JavaChromeEngine/Module.java:491-543, ChromeEngine2.c:23380-23462, 122140-122588
std::string ModuleJStringToStd(JNIEnv* env, jstring js) {
    if (!env || !js) return {};
    const char* raw = env->GetStringUTFChars(js, nullptr);
    if (!raw) return {};
    std::string out(raw);
    env->ReleaseStringUTFChars(js, raw);
    return out;
}

void JNICALL JniModuleSetPathMap(JNIEnv* env, jobject thiz, jstring pathStr) {
    // SRC: JavaChromeEngine/Module.java:491-496, ChromeEngine2.c:122517-122588 (FUN_1010bd40)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod) return;
    const std::string raw = ModuleJStringToStd(env, pathStr);
    if (raw.empty()) return;
    std::string err;
    mod->pathMap.LoadFromFile(b->ResolveGamePath(raw), err);
    const auto iniPath = b->ResolveGamePath("Data/PathMap.ini");
    if (std::filesystem::exists(iniPath)) {
        std::string iniErr;
        mod->pathMap.LoadPathMapIni(iniPath, iniErr);
    }
}

void JNICALL JniModuleSavePathMap(JNIEnv* env, jobject thiz, jstring pathStr) {
    // SRC: JavaChromeEngine/Module.java:491-496, ChromeEngine2.c:122560-122588 (FUN_1010beb0)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod || !mod->pathMap.IsValid()) return;
    const std::string raw = ModuleJStringToStd(env, pathStr);
    if (raw.empty()) return;
    std::string err;
    mod->pathMap.SaveToFile(b->ResolveGamePath(raw), err);
}

jint JNICALL JniModuleLoadStamp(JNIEnv* env, jobject thiz, jstring pathStr) {
    // SRC: JavaChromeEngine/Module.java:498-525, ChromeEngine2.c:122140-122245
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod) return -1;
    const std::string raw = ModuleJStringToStd(env, pathStr);
    return mod->pathMap.LoadStamp(b->ResolveGamePath(raw), raw);
}

jboolean JNICALL JniModuleIsOverlapped(JNIEnv*, jobject thiz, jobject posObj, jint stampHandle) {
    // SRC: JavaChromeEngine/Module.java:502-508, ChromeEngine2.c:122140-122245 (FUN_1010b4a0)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod || !posObj) return JNI_FALSE;
    float pos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    return mod->pathMap.IsOverlapped(pos[0], pos[2], stampHandle) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniModulePutStamp(JNIEnv*, jobject thiz, jobject posObj, jint stampHandle) {
    // SRC: JavaChromeEngine/Module.java:510-515, ChromeEngine2.c:122140-122245 (FUN_1010b510)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod || !posObj) return;
    float pos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    mod->pathMap.PutStamp(pos[0], pos[2], stampHandle);
}

void JNICALL JniModuleRemoveStamp(JNIEnv*, jobject thiz, jobject posObj, jint stampHandle) {
    // SRC: JavaChromeEngine/Module.java:517-522, ChromeEngine2.c:122140-122245 (FUN_1010b590)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod || !posObj) return;
    float pos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    mod->pathMap.RemoveStamp(pos[0], pos[2], stampHandle);
}

jboolean JNICALL JniModuleInitTerrainTypeMap(JNIEnv* env, jobject thiz, jstring pathStr,
                                             jfloat sizeX, jfloat sizeZ, jfloat originX, jfloat originZ) {
    // SRC: JavaChromeEngine/Module.java:540-543 (sMapPath, fSizeX, fSizeZ, fOriginX, fOriginZ),
    //      ChromeEngine2.c:23380-23462 (FUN_1001e920)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = b ? b->FindModule(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!mod) return JNI_FALSE;
    const std::string raw = ModuleJStringToStd(env, pathStr);
    if (raw.empty()) return JNI_FALSE;
    std::string err;
    const bool ok = mod->terrainTypeMap.InitFromPngFile(b->ResolveGamePath(raw),
                                                        originX, originZ, sizeX, sizeZ, err);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// Module Group C — Fog, Sky, Environment & Stubs (RE-024 section 4.2)
// SRC: JavaChromeEngine/Module.java:334-489
void JNICALL JniModuleFogSetColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->fogColor[0] = r; mod->fogColor[1] = g; mod->fogColor[2] = bl;
        }
    }
}
jobject JNICALL JniModuleFogGetColor(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    return static_cast<jobject>(mod ? b->CreateJavaVector(mod->fogColor[0], mod->fogColor[1], mod->fogColor[2])
                                    : b->CreateJavaVector(0.5f, 0.5f, 0.5f));
}
void JNICALL JniModuleFogSetNear(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->fogNear = v;
    }
}
jfloat JNICALL JniModuleFogGetNear(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->fogNear;
    }
    return 100.0f;
}
void JNICALL JniModuleFogSetFar(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->fogFar = v;
    }
}
jfloat JNICALL JniModuleFogGetFar(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->fogFar;
    }
    return 2000.0f;
}
void JNICALL JniModuleFogSetType(JNIEnv*, jobject thiz, jint t) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->fogType = t;
    }
}
jint JNICALL JniModuleFogGetType(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->fogType;
    }
    return 0;
}
void JNICALL JniModuleFogSetDensity(JNIEnv*, jobject thiz, jfloat d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->fogDensity = d;
    }
}
jfloat JNICALL JniModuleFogGetDensity(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->fogDensity;
    }
    return 0.0f;
}

void JNICALL JniModuleSkySetColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->skyColor[0] = r; mod->skyColor[1] = g; mod->skyColor[2] = bl;
        }
    }
}
jobject JNICALL JniModuleSkyGetColor(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    return static_cast<jobject>(mod ? b->CreateJavaVector(mod->skyColor[0], mod->skyColor[1], mod->skyColor[2])
                                    : b->CreateJavaVector(0.5f, 0.7f, 1.0f));
}
void JNICALL JniModuleSkySetSunDir(JNIEnv*, jobject thiz, jfloat x, jfloat y, jfloat z) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->skySunDir[0] = x; mod->skySunDir[1] = y; mod->skySunDir[2] = z;
        }
    }
}
jobject JNICALL JniModuleSkyGetSunDir(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    return static_cast<jobject>(mod ? b->CreateJavaVector(mod->skySunDir[0], mod->skySunDir[1], mod->skySunDir[2])
                                    : b->CreateJavaVector(0.0f, -1.0f, 0.0f));
}
void JNICALL JniModuleSkySetSunShadowDir(JNIEnv*, jobject thiz, jfloat x, jfloat y, jfloat z) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->skySunShadowDir[0] = x; mod->skySunShadowDir[1] = y; mod->skySunShadowDir[2] = z;
        }
    }
}
jobject JNICALL JniModuleSkyGetSunShadowDir(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    return static_cast<jobject>(mod ? b->CreateJavaVector(mod->skySunShadowDir[0], mod->skySunShadowDir[1], mod->skySunShadowDir[2])
                                    : b->CreateJavaVector(0.0f, -1.0f, 0.0f));
}
void JNICALL JniModuleSkySetSunOpaque(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->skySunOpaque = v;
    }
}
void JNICALL JniModuleSkySetSunColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->skySunColor[0] = r; mod->skySunColor[1] = g; mod->skySunColor[2] = bl;
        }
    }
}
void JNICALL JniModuleSkySetBlinding(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->skyBlinding = (v == JNI_TRUE);
    }
}
void JNICALL JniModuleSkySunEnable(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->skySunEnabled = (v == JNI_TRUE);
    }
}
void JNICALL JniModuleSkySunFXName(JNIEnv* env, jobject thiz, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->skySunFXName = JStringToStdString(env, s);
    }
}
void JNICALL JniModuleSkyBlindFXName(JNIEnv* env, jobject thiz, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->skyBlindFXName = JStringToStdString(env, s);
    }
}
void JNICALL JniModuleSetBackgroundColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->backgroundColor[0] = r; mod->backgroundColor[1] = g; mod->backgroundColor[2] = bl;
        }
    }
}
void JNICALL JniModuleSetVisionClass(JNIEnv* env, jobject thiz, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->visionClass = JStringToStdString(env, s);
    }
}
void JNICALL JniModuleEnableIndoorLighting(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->indoorLighting = (v == JNI_TRUE);
    }
}
void JNICALL JniModuleSetLevelUnImportanceFactor(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->levelUnImportanceFactor = v;
    }
}
jfloat JNICALL JniModuleGetLevelUnImportanceFactor(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->levelUnImportanceFactor;
    }
    return 1.0f;
}
void JNICALL JniModuleSetWaterLevel(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: ChromeEngine2.c:37691 (CWater+0x38), JavaChromeEngine/Module.java:410
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterLevel = v;
            mod->waterSystem.SetWaterLevel(v);
        }
    }
}
jfloat JNICALL JniModuleGetWaterLevel(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Module.java:412
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            return mod->waterSystem.IsWaterLoaded() ? mod->waterSystem.GetWaterLevel() : mod->waterLevel;
        }
    }
    return 0.0f;
}
void JNICALL JniModuleLoadWater(JNIEnv* env, jobject thiz, jstring jScript, jfloat fLevel) {
    // SRC: ChromeEngine2.c:37658-37760 (FUN_10037390), JavaChromeEngine/Module.java:405
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterLevel = fLevel;
            const std::filesystem::path dataDir = b->ResolveGamePath("Data");
            mod->waterSystem.LoadWater(JStringToStdString(env, jScript), fLevel, dataDir);
        }
    }
}
void JNICALL JniModuleSetWaterTreeLOD(JNIEnv*, jobject thiz, jint lod) {
    // SRC: JavaChromeEngine/Module.java:416
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterSystem.SetWaterTreeLOD(lod);
        }
    }
}
void JNICALL JniModuleSetUnderWaterFog(JNIEnv*, jobject thiz, jboolean en, jfloat r, jfloat g, jfloat bCol, jfloat nearD, jfloat farD) {
    // SRC: ChromeEngine2.c:37750-37758, JavaChromeEngine/Module.java:430
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterSystem.SetUnderWaterFog(en == JNI_TRUE, r, g, bCol, nearD, farD);
        }
    }
}
void JNICALL JniModuleSetUnderWaterFOVWave(JNIEnv*, jobject thiz, jfloat speedLR, jfloat speedTB, jfloat amp) {
    // SRC: ChromeEngine2.c:37745-37748, JavaChromeEngine/Module.java:425
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterSystem.SetUnderWaterFOVWave(speedLR, speedTB, amp);
        }
    }
}
void JNICALL JniModuleSetUnderWaterParams(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bCol, jfloat a, jboolean skyVis) {
    // SRC: ChromeEngine2.c:37735-37744, JavaChromeEngine/Module.java:434
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->waterSystem.SetUnderWaterParams(r, g, bCol, a, skyVis == JNI_TRUE);
        }
    }
}
void JNICALL JniModuleReplaceGrassMaterial(JNIEnv* env, jobject thiz, jstring jPat, jstring jMat) {
    // SRC: JavaChromeEngine/Module.java:250-265, ChromeEngine2.c:42126-42225
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            const std::filesystem::path dataDir = b->ResolveGamePath("Data");
            mod->grassSystem.ReplaceGrassMaterial(JStringToStdString(env, jPat),
                                                  JStringToStdString(env, jMat),
                                                  dataDir);
        }
    }
}
void JNICALL JniModuleSetGrassVisibilityRange(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: JavaChromeEngine/Module.java:255, ChromeEngine2.c:41700-41850
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            mod->grassVisibilityRange = v;
            mod->grassSystem.SetVisibilityRangeMultiplier(v);
        }
    }
}
jfloat JNICALL JniModuleGetGrassVisibilityRange(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Module.java:258
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->grassVisibilityRange;
    }
    return 0.0f;
}
void JNICALL JniModuleSetTreesVisibilityRange(JNIEnv*, jobject thiz, jfloat blendStart, jfloat blendEnd) {
    // SRC: ChromeEngine2.c:46886-46896 (FUN_10047370 CTrees::SetVisibilityRange),
    //      JavaChromeEngine/Module.java:189 (SetTreesVisibilityRange(blendStart, blendEnd))
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) {
            if (blendEnd < blendStart) {
                blendStart = blendEnd;
            }
            mod->treesVisibilityBlendRange = blendStart;
            mod->treesVisibilityRange = blendEnd;
        }
    }
}
jfloat JNICALL JniModuleGetTreesVisibilityRange(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->treesVisibilityRange;
    }
    return 0.0f;
}
jfloat JNICALL JniModuleGetTreesVisibilityBlendRange(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->treesVisibilityBlendRange;
    }
    return 0.0f;
}
void JNICALL JniModuleSetBlobsVisibilityRangeFactor(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->blobsVisibilityRangeFactor = v;
    }
}
jfloat JNICALL JniModuleGetBlobsVisibilityRangeFactor(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->blobsVisibilityRangeFactor;
    }
    return 1.0f;
}
void JNICALL JniModuleTerrainSetZoomFactor(JNIEnv*, jobject thiz, jfloat v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->terrainZoomFactor = v;
    }
}
jfloat JNICALL JniModuleTerrainGetZoomFactor(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->terrainZoomFactor;
    }
    return 1.0f;
}
void JNICALL JniModuleTerrainEnableHorizon(JNIEnv*, jobject thiz, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) mod->terrainHorizonEnabled = (v == JNI_TRUE);
    }
}
jboolean JNICALL JniModuleTerrainIsHorizonEnabled(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz))) return mod->terrainHorizonEnabled ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

// Generic Module stub trampolines for future-milestone subsystems (RE-024 section 4.2 Group C)
// SRC: JavaChromeEngine/Module.java:1-1400
void JNICALL JniModuleStubVoid(JNIEnv*, jobject) { CHROME_STUB("Module::StubVoid"); }
jint JNICALL JniModuleStubMinusOne(JNIEnv*, jobject) { CHROME_STUB("Module::StubInt"); return -1; }
jboolean JNICALL JniModuleStubFalse(JNIEnv*, jobject) { CHROME_STUB("Module::StubFalse"); return JNI_FALSE; }
jboolean JNICALL JniModuleStubTrue(JNIEnv*, jobject) { CHROME_STUB("Module::StubTrue"); return JNI_TRUE; }

// 5. Sprite, UIWindow & UI/Input natives are implemented in src/jvm/jni_ui_input.cpp (RE-026)

void RegisterDynamicTreeInstance(RuntimeJniBridge& b,
                                 RuntimeModule& mod,
                                 const std::string& meshPath,
                                 const float worldMat[16],
                                 float visDist,
                                 bool noCollision) {
    // SRC: ChromeEngine2.c:44160-44314 (FUN_10042de0, FUN_10042fa0), 44518-44545 (FUN_10043720),
    //      47325 (FUN_10048000: flags & 1 disables movement collision)
    if (meshPath.empty()) return;
    if (!mod.levelMap) {
        mod.levelMap = std::make_unique<chrome::level::RuntimeLevelMap>();
    }
    std::string lowerPath = meshPath;
    for (char& c : lowerPath) {
        if (c == '/') c = '\\';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    uint32_t typeIdx = static_cast<uint32_t>(mod.levelMap->tree_types.size());
    for (size_t i = 0; i < mod.levelMap->tree_types.size(); ++i) {
        const auto& tt = mod.levelMap->tree_types[i];
        if (tt.kind == 2) continue;
        std::string cur = tt.path;
        for (char& c : cur) {
            if (c == '/') c = '\\';
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (cur == lowerPath) {
            typeIdx = static_cast<uint32_t>(i);
            break;
        }
    }
    if (typeIdx == mod.levelMap->tree_types.size()) {
        chrome::level::RuntimeTreeType tt{};
        tt.kind = 0;
        tt.path = meshPath;
        mod.levelMap->tree_types.push_back(std::move(tt));
    }

    chrome::level::RuntimeTreeInstance inst{};
    std::memcpy(inst.world_matrix, worldMat, sizeof(inst.world_matrix));
    inst.tree_type_index = typeIdx;
    inst.param_60 = visDist;
    inst.param_64 = 1.0f;
    inst.flags = noCollision ? 1u : 0u;
    mod.levelMap->trees.push_back(inst);
    mod.treesDirty = true;

    std::string meshErr;
    const uint32_t assetId = b.LoadOrGetCached3da(meshPath, meshErr);
    if (assetId != 0) {
        if (const auto* mesh = b.GetCached3da(assetId); mesh && mesh->has_collision && !mesh->collision.Empty()) {
            chrome::level::Runtime3daCollisionData copyColl = mesh->collision;
            const uint32_t collMeshIdx = mod.collisionWorld.AddCollisionMesh(std::move(copyColl));
            const bool blocksMove = !noCollision;
            mod.collisionWorld.AddInstance(0u, true, collMeshIdx, inst.world_matrix, blocksMove, true);
            mod.collisionWorld.BuildSpatialGrid(1000.0f);
        }
    }
}

void JNICALL JniModuleAddTreeVector(JNIEnv* env,
                                    jobject thiz,
                                    jstring jpath,
                                    jobject posObj,
                                    jfloat scale,
                                    jfloat rotY,
                                    jfloat sinkY,
                                    jfloat visDist,
                                    jboolean bCollision) {
    // SRC: ChromeEngine2.c:44160-44226 (FUN_10042de0), 47740-47765, JavaChromeEngine/Module.java:215 (bCollision: true=collision)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return;
    const std::string meshPath = JStringToStdString(env, jpath);
    float pos[3] = {0.0f, 0.0f, 0.0f};
    if (posObj) b->ReadJavaVector(posObj, pos);
    const float y = mod->terrainSampler.IsValid()
                        ? (mod->terrainSampler.SampleHeight(pos[0], pos[2]) - sinkY)
                        : (pos[1] - sinkY);
    const float s = (std::fabs(scale) > 1e-4f) ? scale : 1.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float rad = rotY * kDegToRad;
    const float c = std::cos(rad);
    const float sn = std::sin(rad);
    const float mat[16] = {
        c * s,  0.0f, -sn * s, 0.0f,
        0.0f,   s,    0.0f,    0.0f,
        sn * s, 0.0f, c * s,   0.0f,
        pos[0], y,    pos[2],  1.0f
    };
    RegisterDynamicTreeInstance(*b, *mod, meshPath, mat, visDist, bCollision == JNI_FALSE);
}

void JNICALL JniModuleAddTreeControlObject(JNIEnv* env,
                                           jobject thiz,
                                           jstring jpath,
                                           jobject coObj,
                                           jfloat sinkY,
                                           jfloat visDist,
                                           jboolean bCollision) {
    // SRC: ChromeEngine2.c:44239-44314 (FUN_10042fa0), 47780-47805, JavaChromeEngine/Module.java:224 (bCollision: true=collision)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !coObj) return;
    auto* mod = b->FindModule(b->ReadThisIdFromJava(thiz));
    if (!mod) return;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(coObj));
    if (!co) return;
    const std::string meshPath = JStringToStdString(env, jpath);
    const float sx = co->scale[0];
    const float sy = co->scale[1];
    const float sz = co->scale[2];
    const float mat[16] = {
        co->basisRight[0] * sx,   co->basisRight[1] * sx,   co->basisRight[2] * sx,   0.0f,
        co->basisUp[0] * sy,      co->basisUp[1] * sy,      co->basisUp[2] * sy,      0.0f,
        co->basisForward[0] * sz, co->basisForward[1] * sz, co->basisForward[2] * sz, 0.0f,
        co->worldPos[0],          co->worldPos[1] - sinkY,  co->worldPos[2],          1.0f
    };
    RegisterDynamicTreeInstance(*b, *mod, meshPath, mat, visDist, bCollision == JNI_FALSE);
}

} // namespace

bool RuntimeJniBridge::RegisterModuleNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    static const JNINativeMethod kModuleMethods[] = {
        // SRC: JavaChromeEngine/Module.java:1-1400, ChromeEngine2.c:24570-25050 (RE-024 section 4.2)
        // Group A: Lifecycle, objects, timer and grid
        {const_cast<char*>("Activate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleActivate)},
        {const_cast<char*>("Deactivate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleDeactivate)},
        {const_cast<char*>("AddControlObject"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniModuleAddControlObject)},
        {const_cast<char*>("RemoveControlObject"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniModuleRemoveControlObject)},
        {const_cast<char*>("GetObjectByID"), const_cast<char*>("(I)LGameObject;"), reinterpret_cast<void*>(&JniModuleGetObjectByID)},
        {const_cast<char*>("GetModulePath"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniModuleGetModulePath)},
        {const_cast<char*>("GetComment"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniModuleGetComment)},
        {const_cast<char*>("GetNextIDValue"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniModuleGetNextIDValue)},
        {const_cast<char*>("SetNextIDValue"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleSetNextIDValue)},
        {const_cast<char*>("DisableAllCallMethods"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleDisableAllCallMethods)},
        {const_cast<char*>("TimerStart"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleTimerStart)},
        {const_cast<char*>("TimerStop"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleTimerStop)},
        {const_cast<char*>("TimerSetSpeedUp"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleTimerSetSpeedUp)},
        {const_cast<char*>("TimerSetSmoothing"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleTimerSetSmoothing)},
        {const_cast<char*>("TimerSetForceFromGameTimer"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleTimerSetForceFromGameTimer)},
        {const_cast<char*>("InitGrid"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleInitGrid)},
        {const_cast<char*>("InitGrid"), const_cast<char*>("(FFFFFFFF)V"), reinterpret_cast<void*>(&JniModuleInitGrid8)},
        {const_cast<char*>("SetExtents"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniModuleSetExtentsV)},
        {const_cast<char*>("SetExtents"), const_cast<char*>("(FFF)Z"), reinterpret_cast<void*>(&JniModuleSetExtentsF)},
        {const_cast<char*>("GetExtents"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniModuleGetExtents)},
        {const_cast<char*>("SetSimulateAllObjects"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleSetSimulateAllObjects)},
        {const_cast<char*>("GetSimulateAllObjects"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleGetSimulateAllObjects)},
        {const_cast<char*>("SetRenderFlag"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleSetRenderFlag)},
        {const_cast<char*>("GetRenderFlag"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleGetRenderFlag)},
        {const_cast<char*>("SetRenderAfterSprites"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleSetRenderAfterSprites)},
        {const_cast<char*>("ShowSprites"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleShowSprites)},
        {const_cast<char*>("EnableInputs"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleEnableInputs)},
        {const_cast<char*>("InputsEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleInputsEnabled)},
        {const_cast<char*>("SetPhUpdateGranularity"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetPhUpdateGranularity)},
        {const_cast<char*>("GetPhUpdateGranularity"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetPhUpdateGranularity)},
        {const_cast<char*>("GetPhysicsLastUpdateTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetPhysicsLastUpdateTime)},
        {const_cast<char*>("SetPhysicsLastUpdateTime"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetPhysicsLastUpdateTime)},
        {const_cast<char*>("AddSprite"), const_cast<char*>("(LSprite;)V"), reinterpret_cast<void*>(&JniModuleAddSprite)},
        // Group B: Cameras & 3D Views
        {const_cast<char*>("ActivateCamera"), const_cast<char*>("(LCamera;)V"), reinterpret_cast<void*>(&JniModuleActivateCamera)},
        {const_cast<char*>("GetActiveCamera"), const_cast<char*>("()LCamera;"), reinterpret_cast<void*>(&JniModuleGetActiveCamera)},
        {const_cast<char*>("AddView"), const_cast<char*>("(LCamera;FFFF)I"), reinterpret_cast<void*>(&JniModuleAddViewF)},
        {const_cast<char*>("AddView"), const_cast<char*>("(LCamera;IIII)I"), reinterpret_cast<void*>(&JniModuleAddViewI)},
        {const_cast<char*>("RemoveView"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleRemoveView)},
        {const_cast<char*>("GetViewID"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniModuleGetViewID)},
        {const_cast<char*>("ActivateView"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleActivateView)},
        {const_cast<char*>("DeactivateView"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleDeactivateView)},
        {const_cast<char*>("MoveViewToTop"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleMoveViewToTop)},
        {const_cast<char*>("MoveViewToBottom"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleMoveViewToBottom)},
        {const_cast<char*>("SetViewOrigin"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(&JniModuleSetViewOriginI)},
        {const_cast<char*>("SetViewOrigin"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniModuleSetViewOriginF)},
        {const_cast<char*>("GetViewOriginX"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniModuleGetViewOriginX)},
        {const_cast<char*>("GetViewOriginY"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniModuleGetViewOriginY)},
        {const_cast<char*>("SetViewSize"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(&JniModuleSetViewSizeI)},
        {const_cast<char*>("SetViewSize"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniModuleSetViewSizeF)},
        {const_cast<char*>("GetViewSizeX"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniModuleGetViewSizeX)},
        {const_cast<char*>("GetViewSizeY"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniModuleGetViewSizeY)},
        {const_cast<char*>("SetViewCamera"), const_cast<char*>("(ILCamera;)V"), reinterpret_cast<void*>(&JniModuleSetViewCamera)},
        {const_cast<char*>("GetViewCamera"), const_cast<char*>("(I)LCamera;"), reinterpret_cast<void*>(&JniModuleGetViewCamera)},
        {const_cast<char*>("ForceClearView"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleForceClearView)},
        {const_cast<char*>("ForceClearViewIndependent"), const_cast<char*>("(IZZ)V"), reinterpret_cast<void*>(&JniModuleForceClearViewIndependent)},
        {const_cast<char*>("ViewRenderTerrain"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderTerrain)},
        {const_cast<char*>("ViewRenderTrees"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderTrees)},
        {const_cast<char*>("ViewRenderGrass"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderGrass)},
        {const_cast<char*>("ViewRenderWater"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderWater)},
        {const_cast<char*>("ViewRenderSky"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderSky)},
        {const_cast<char*>("ViewRenderObjects"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleViewRenderObjects)},
        {const_cast<char*>("ViewVisionEffect"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniModuleViewVisionEffect)},
        {const_cast<char*>("ListenerOnViewActive"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModuleListenerOnViewActive)},
        {const_cast<char*>("PortalSystemActive"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniModulePortalSystemActive)},
        {const_cast<char*>("IsPortalSystemActive"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniModuleIsPortalSystemActive)},
        {const_cast<char*>("CheckPortalSystemActive"), const_cast<char*>("(LVector;)I"), reinterpret_cast<void*>(&JniModuleCheckPortalSystemActive)},
        // Group C: Fog, Sky, Audio, Terrain, Trees, Water, ODE & SaveGame
        {const_cast<char*>("FogSetColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleFogSetColor)},
        {const_cast<char*>("FogGetColor"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniModuleFogGetColor)},
        {const_cast<char*>("FogSetNear"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleFogSetNear)},
        {const_cast<char*>("FogGetNear"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleFogGetNear)},
        {const_cast<char*>("FogSetFar"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleFogSetFar)},
        {const_cast<char*>("FogGetFar"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleFogGetFar)},
        {const_cast<char*>("FogSetType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleFogSetType)},
        {const_cast<char*>("FogGetType"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniModuleFogGetType)},
        {const_cast<char*>("FogSetDensity"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleFogSetDensity)},
        {const_cast<char*>("FogGetDensity"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleFogGetDensity)},
        {const_cast<char*>("SkySetColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSkySetColor)},
        {const_cast<char*>("SkyGetColor"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniModuleSkyGetColor)},
        {const_cast<char*>("SkySetSunDir"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSkySetSunDir)},
        {const_cast<char*>("SkyGetSunDir"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniModuleSkyGetSunDir)},
        {const_cast<char*>("SkySetSunShadowDir"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSkySetSunShadowDir)},
        {const_cast<char*>("SkyGetSunShadowDir"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniModuleSkyGetSunShadowDir)},
        {const_cast<char*>("SkySetSunOpaque"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSkySetSunOpaque)},
        {const_cast<char*>("SkySetSunColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSkySetSunColor)},
        {const_cast<char*>("SkySetBlinding"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleSkySetBlinding)},
        {const_cast<char*>("SkySunEnable"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleSkySunEnable)},
        {const_cast<char*>("SkySunFXName"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleSkySunFXName)},
        {const_cast<char*>("SkyBlindFXName"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleSkyBlindFXName)},
        {const_cast<char*>("SetBackgroundColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSetBackgroundColor)},
        {const_cast<char*>("SetMeshCullSize"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetMeshCullSize)},
        {const_cast<char*>("SetVisionClass"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleSetVisionClass)},
        {const_cast<char*>("EnableIndoorLighting"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleEnableIndoorLighting)},
        {const_cast<char*>("SetLevelUnImportanceFactor"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetLevelUnImportanceFactor)},
        {const_cast<char*>("GetLevelUnImportanceFactor"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetLevelUnImportanceFactor)},
        {const_cast<char*>("MuteAllSounds"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleMuteAllSounds)},
        {const_cast<char*>("UnMuteAllSounds"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleUnMuteAllSounds)},
        {const_cast<char*>("Terrain_RecalcErrors"), const_cast<char*>("(F)Z"), reinterpret_cast<void*>(&JniModuleTerrainRecalcErrors)},
        {const_cast<char*>("Terrain_SetZoomFactor"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleTerrainSetZoomFactor)},
        {const_cast<char*>("Terrain_GetZoomFactor"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleTerrainGetZoomFactor)},
        {const_cast<char*>("Terrain_EnableHorizon"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleTerrainEnableHorizon)},
        {const_cast<char*>("Terrain_IsHorizonEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleTerrainIsHorizonEnabled)},
        {const_cast<char*>("Terrain_SetTileColorDist"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::Terrain_SetTileColorDist">)},
        {const_cast<char*>("ODEEnable"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleODEEnable)},
        {const_cast<char*>("IsODEEnable"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleIsODEEnable)},
        {const_cast<char*>("ODERenderEnable"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleODERenderEnable)},
        {const_cast<char*>("IsODERenderEnable"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniModuleIsODERenderEnable)},
        {const_cast<char*>("EnableODEWithPhysicsUpdateInterlace"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleEnableODEInterlace)},
        {const_cast<char*>("EnableODEFixedUpdateTime"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniModuleEnableODEFixedTime)},
        {const_cast<char*>("SetODEFixedUpdateTime"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetODEFixedTime)},
        {const_cast<char*>("SetODEMinMaxUpdateTime"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniModuleSetODEMinMaxTime)},
        {const_cast<char*>("LoadTerrain"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::LoadTerrain">)},
        {const_cast<char*>("LoadTrees"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::LoadTrees">)},
        {const_cast<char*>("InitFXSystem"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniModuleInitFXSystem)},
        {const_cast<char*>("SetTreesVisibilityRange"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniModuleSetTreesVisibilityRange)},
        {const_cast<char*>("GetTreesVisibilityRange"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetTreesVisibilityRange)},
        {const_cast<char*>("GetTreesVisibilityBlendRange"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetTreesVisibilityBlendRange)},
        {const_cast<char*>("SetTreesBBMaterials"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetTreesBBMaterials">)},
        {const_cast<char*>("SetTreesBBReflMaterials"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetTreesBBReflMaterials">)},
        {const_cast<char*>("SetTreesLODMorphTime"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetTreesLODMorphTime">)},
        {const_cast<char*>("SetTreesLODSelectionFactor"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetTreesLODSelectionFactor">)},
        {const_cast<char*>("AddTree"), const_cast<char*>("(Ljava/lang/String;LVector;FFFFZ)V"), reinterpret_cast<void*>(&JniModuleAddTreeVector)},
        {const_cast<char*>("AddTree"), const_cast<char*>("(Ljava/lang/String;LControlObject;FFZ)V"), reinterpret_cast<void*>(&JniModuleAddTreeControlObject)},
        {const_cast<char*>("RemoveTree"), const_cast<char*>("(Ljava/lang/String;LVector;FFFFZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::RemoveTree(Vector)">)},
        {const_cast<char*>("RemoveTree"), const_cast<char*>("(Ljava/lang/String;LControlObject;FFZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::RemoveTree(ControlObject)">)},
        {const_cast<char*>("ReplaceGrassMaterial"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleReplaceGrassMaterial)},
        {const_cast<char*>("SetGrassVisibilityRange"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetGrassVisibilityRange)},
        {const_cast<char*>("GetGrassVisibilityRange"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetGrassVisibilityRange)},
        {const_cast<char*>("ReinitializeTreeGrid"), const_cast<char*>("(FFFFFF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::ReinitializeTreeGrid">)},
        {const_cast<char*>("ReinitializeTreeGridSize"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::ReinitializeTreeGridSize">)},
        {const_cast<char*>("LoadWater"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniModuleLoadWater)},
        {const_cast<char*>("SetWaterLevel"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetWaterLevel)},
        {const_cast<char*>("GetWaterLevel"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetWaterLevel)},
        {const_cast<char*>("SetWaterTreeLOD"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniModuleSetWaterTreeLOD)},
        {const_cast<char*>("SetUnderWaterFog"), const_cast<char*>("(ZFFFFF)V"), reinterpret_cast<void*>(&JniModuleSetUnderWaterFog)},
        {const_cast<char*>("SetUnderWaterFOVWave"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniModuleSetUnderWaterFOVWave)},
        {const_cast<char*>("SetUnderWaterParams"), const_cast<char*>("(FFFFZ)V"), reinterpret_cast<void*>(&JniModuleSetUnderWaterParams)},
        {const_cast<char*>("SetPathMap"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleSetPathMap)},
        {const_cast<char*>("SavePathMap"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniModuleSavePathMap)},
        {const_cast<char*>("IsOverlapped"), const_cast<char*>("(LVector;I)Z"), reinterpret_cast<void*>(&JniModuleIsOverlapped)},
        {const_cast<char*>("PutStamp"), const_cast<char*>("(LVector;I)V"), reinterpret_cast<void*>(&JniModulePutStamp)},
        {const_cast<char*>("RemoveStamp"), const_cast<char*>("(LVector;I)V"), reinterpret_cast<void*>(&JniModuleRemoveStamp)},
        {const_cast<char*>("LoadStamp"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniModuleLoadStamp)},
        {const_cast<char*>("InitTerrainTypeMap"), const_cast<char*>("(Ljava/lang/String;FFFF)Z"), reinterpret_cast<void*>(&JniModuleInitTerrainTypeMap)},
        {const_cast<char*>("SetShadowMapBrightness"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetShadowMapBrightness">)},
        {const_cast<char*>("SetShadowMapFrustum"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetShadowMapFrustum">)},
        {const_cast<char*>("SetShadowMapTarget"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetShadowMapTarget">)},
        {const_cast<char*>("SetBlobsVisibilityRangeFactor"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniModuleSetBlobsVisibilityRangeFactor)},
        {const_cast<char*>("GetBlobsVisibilityRangeFactor"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniModuleGetBlobsVisibilityRangeFactor)},
        {const_cast<char*>("SetDynLightVisibilityRanges"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"Module::SetDynLightVisibilityRanges">)},
        {const_cast<char*>("NativeSGLoadInteractionMap"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleNativeSGLoadInteractionMap)},
        {const_cast<char*>("NativeSGSaveInteractionMap"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleNativeSGSaveInteractionMap)},
        {const_cast<char*>("LoadExpressionVarMan"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleLoadExpressionVarMan)},
        {const_cast<char*>("SaveExpressionVarMan"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleSaveExpressionVarMan)},
        {const_cast<char*>("LoadInput"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleLoadInput)},
        {const_cast<char*>("SaveInput"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniModuleSaveInput)},
    };
    if (!RegisterClassNatives(env, "Module", kModuleMethods, std::size(kModuleMethods), outError)) {
        return false;
    }

    return true;
}

} // namespace chrome::jvm
