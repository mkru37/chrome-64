#include "jvm/jni_bridge.h"

#include "audio/audio_engine.h"
#include "core/diagnostics.h"
#include "jvm/jni_internal.h"
#include "scene/collision_world.h"
#include "scene/runtime_camera.h"
#include "script/game_settings.h"
#include "script/video_settings.h"
#include "video/video_player.h"

#include <jni.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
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

bool RegisterClassNativesTakeover(JNIEnv* env,
                                  const char* className,
                                  const JNINativeMethod* methods,
                                  size_t count,
                                  std::string& outError) {
    jclass cls = env->FindClass(className);
    if (cls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        outError = std::string("FindClass failed for ") + className;
        return false;
    }
    const jint rc = env->RegisterNatives(cls, methods, static_cast<jint>(count));
    env->DeleteLocalRef(cls);
    if (rc != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        outError = std::string("RegisterNatives failed for ") + className;
        return false;
    }
    return true;
}

// ============================================================================
// Generic safe stub trampolines for FX, FXTexture, FileChunk, Net/MP, Editor
// ============================================================================
void JNICALL JniTakeoverStubVoid(JNIEnv*, jobject) {}
jboolean JNICALL JniGameObjectIsLeaning(JNIEnv*, jclass) {
    // SRC: code.pak Player.CheckMotionKeys (offsets 174-183: requires IsLeaning_() == true && IsLeaning3_() == false to process EGameControl.FORWARD)
    return JNI_TRUE;
}

jboolean JNICALL JniTakeoverStubFalse(JNIEnv*, jobject) { return JNI_FALSE; }
jbyte JNICALL JniTakeoverStubByteZero(JNIEnv*, jobject) { return 0; }
jint JNICALL JniTakeoverStubZero(JNIEnv*, jobject) { return 0; }
jint JNICALL JniTakeoverStubMinusOne(JNIEnv*, jobject) { return -1; }
jlong JNICALL JniTakeoverStubLongZero(JNIEnv*, jobject) { return 0; }
jfloat JNICALL JniTakeoverStubFloatZero(JNIEnv*, jobject) { return 0.0f; }
jobject JNICALL JniTakeoverStubNull(JNIEnv*, jobject) { return nullptr; }
jstring JNICALL JniTakeoverStubEmptyString(JNIEnv* env, jobject) {
    return env ? env->NewStringUTF("") : nullptr;
}

// ============================================================================
// FileChunk & GameObject SaveGame binary stream (RE-029)
// SRC: ChromeEngine2.c:75550-75856, 75994-77450 (FUN_1009d250, FUN_1009d580)
// ============================================================================
jobject JNICALL JniGameObjectNewFile(JNIEnv* env, jclass, jstring pathStr) {
    // SRC: ChromeEngine2.c:76060-76115 (FUN_1009d580 -> NewFile), docs/re/RE-029-save-load-and-quicksave.md §4.1
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !env || !pathStr) {
        return nullptr;
    }
    const std::string relPath = JStringToStd(env, pathStr);
    const std::filesystem::path fullPath = b->ResolveGamePath(relPath);
    auto chunk = std::make_unique<RuntimeFileChunk>();
    std::string err;
    if (!chunk->OpenRootForWrite(fullPath, err)) {
        b->HandleJavaLog("ERROR", "GameObject.NewFile('" + relPath + "') failed: " + err);
        if (jclass ioCls = env->FindClass("java/io/IOException")) {
            env->ThrowNew(ioCls, err.c_str());
            env->DeleteLocalRef(ioCls);
        }
        return nullptr;
    }
    const uint32_t handle = b->RegisterFileChunk(std::move(chunk));
    return static_cast<jobject>(b->CreateJavaFileChunk(handle));
}

jobject JNICALL JniGameObjectNewChunk(JNIEnv*, jclass, jint chunkId, jobject parentObj) {
    // SRC: ChromeEngine2.c:76120-76170 (NewChunk -> FUN_1009c970), docs/re/RE-029-save-load-and-quicksave.md §4.1
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !parentObj) {
        return nullptr;
    }
    auto* parent = b->FindFileChunkFromJava(parentObj);
    if (!parent) {
        return nullptr;
    }
    auto chunk = std::make_unique<RuntimeFileChunk>();
    if (!chunk->OpenChildForWrite(*parent, static_cast<int32_t>(chunkId))) {
        return nullptr;
    }
    const uint32_t handle = b->RegisterFileChunk(std::move(chunk));
    return static_cast<jobject>(b->CreateJavaFileChunk(handle));
}

jobject JNICALL JniGameObjectOpenFile(JNIEnv* env, jclass, jstring pathStr) {
    // SRC: ChromeEngine2.c:76175-76210 (OpenFile -> FUN_1009c8b0), docs/re/RE-029-save-load-and-quicksave.md §4.1
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !env || !pathStr) {
        return nullptr;
    }
    const std::string relPath = JStringToStd(env, pathStr);
    const std::filesystem::path fullPath = b->ResolveGamePath(relPath);
    auto chunk = std::make_unique<RuntimeFileChunk>();
    std::string err;
    if (!chunk->OpenRootForRead(fullPath, err)) {
        return nullptr;
    }
    const uint32_t handle = b->RegisterFileChunk(std::move(chunk));
    return static_cast<jobject>(b->CreateJavaFileChunk(handle));
}

jobject JNICALL JniGameObjectLoadChunk(JNIEnv*, jclass, jobject parentObj) {
    // SRC: ChromeEngine2.c:76215-76240 (LoadChunk -> FUN_1009c8b0), docs/re/RE-029-save-load-and-quicksave.md §4.1
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !parentObj) {
        return nullptr;
    }
    auto* parent = b->FindFileChunkFromJava(parentObj);
    if (!parent) {
        return nullptr;
    }
    auto chunk = std::make_unique<RuntimeFileChunk>();
    if (!chunk->OpenChildForRead(*parent)) {
        return nullptr;
    }
    const uint32_t handle = b->RegisterFileChunk(std::move(chunk));
    return static_cast<jobject>(b->CreateJavaFileChunk(handle));
}

void JNICALL JniFileChunkSetActive(JNIEnv*, jobject, jboolean active) {
    // SRC: ChromeEngine2.c:76245 (FileChunk._SetActive -> DAT_102d8e60)
    SetFileChunkSaveActive(active == JNI_TRUE);
}

void JNICALL JniFileChunkDelete(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75765-75856 (FUN_1009c8f0, FUN_1009c9c0, FUN_1009ca20)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    if (auto* fc = b->FindFileChunkFromJava(thiz)) {
        const uint32_t h = fc->HandleId();
        b->DestroyFileChunk(h);
        b->WriteFileChunkCppIdToJava(thiz, 0);
    }
}

void JNICALL JniFileChunkLockSave(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:76260 (FileChunk.LockSave)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            fc->LockSave();
        }
    }
}

jint JNICALL JniFileChunkGetID(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:76280 (FileChunk.GetID)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            return static_cast<jint>(fc->GetID());
        }
    }
    return 0;
}

jint JNICALL JniFileChunkGetDataToRead(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75785 (FUN_1009c940 -> FileChunk.GetDataToRead)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            return static_cast<jint>(fc->GetDataToRead());
        }
    }
    return 0;
}

void JNICALL JniFileChunkSaveByte(JNIEnv*, jobject thiz, jbyte val) {
    // SRC: ChromeEngine2.c:75617 (FUN_1009c6f0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) fc->SaveByte(static_cast<uint8_t>(val));
    }
}

void JNICALL JniFileChunkSaveBool(JNIEnv*, jobject thiz, jboolean val) {
    // SRC: ChromeEngine2.c:75617 (FUN_1009c6f0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) fc->SaveBool(val == JNI_TRUE);
    }
}

void JNICALL JniFileChunkSaveInt(JNIEnv*, jobject thiz, jint val) {
    // SRC: ChromeEngine2.c:75601 (FUN_1009c6b0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) fc->SaveInt(static_cast<int32_t>(val));
    }
}

void JNICALL JniFileChunkSaveLong(JNIEnv*, jobject thiz, jlong val) {
    // SRC: ChromeEngine2.c:76500 (LAB_1009d3e0 -> FUN_1009c7f0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) fc->SaveLong(static_cast<int64_t>(val));
    }
}

void JNICALL JniFileChunkSaveFloat(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:75601 (LAB_1009d2a0 -> FUN_1009c6b0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) fc->SaveFloat(static_cast<float>(val));
    }
}

void JNICALL JniFileChunkSaveString(JNIEnv* env, jobject thiz, jstring val) {
    // SRC: ChromeEngine2.c:22915 (fwritestring2)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            fc->SaveString(JStringToStd(env, val));
        }
    }
}

void JNICALL JniFileChunkSaveVector(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:75718 (FUN_1009c850)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            float v[3] = {0.0f, 0.0f, 0.0f};
            if (vecObj) b->ReadJavaVector(vecObj, v);
            fc->SaveVector(v);
        }
    }
}

jbyte JNICALL JniFileChunkLoadByte(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75645 (FUN_1009c750)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) return static_cast<jbyte>(fc->LoadByte());
    }
    return 0;
}

jboolean JNICALL JniFileChunkLoadBool(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75645 (FUN_1009c750)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) return fc->LoadBool() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

jint JNICALL JniFileChunkLoadInt(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75634 (FUN_1009c730)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) return static_cast<jint>(fc->LoadInt());
    }
    return 0;
}

jlong JNICALL JniFileChunkLoadLong(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:76545 (LAB_1009d440 -> FUN_1009c830)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) return static_cast<jlong>(fc->LoadLong());
    }
    return 0;
}

jfloat JNICALL JniFileChunkLoadFloat(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75682 (FUN_1009c7d0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) return static_cast<jfloat>(fc->LoadFloat());
    }
    return 0.0f;
}

jstring JNICALL JniFileChunkLoadString(JNIEnv* env, jobject thiz) {
    // SRC: ChromeEngine2.c:22864 (freadstring2)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            const std::string s = fc->LoadChunkString();
            return env ? env->NewStringUTF(s.c_str()) : nullptr;
        }
    }
    return env ? env->NewStringUTF("") : nullptr;
}

jobject JNICALL JniFileChunkLoadVector(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:75736 (FUN_1009c890)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* fc = b->FindFileChunkFromJava(thiz)) {
            float v[3] = {0.0f, 0.0f, 0.0f};
            fc->LoadVector(v);
            return static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2]));
        }
    }
    return nullptr;
}

namespace {

void SaveOdePhysicsSnapshotToChunk(chrome::jvm::RuntimeFileChunk& fc,
                                   const chrome::physics::RuntimeOdePhysics::OdePhysicsSnapshot& s) {
    // SRC: ChromeEngine2.c:99630-99925 (FUN_100d7170 CODEPhysics::SGSave)
    for (int i = 0; i < 5; ++i) fc.SaveInt(s.collisionResponse[i]);
    for (int i = 0; i < 5; ++i) fc.SaveFloat(s.collisionResponseParam[i]);
    fc.SaveBool(s.massPoint);
    fc.SaveBool(s.collisionHullForTrees);
    fc.SaveBool(s.frozen);
    fc.SaveFloat(s.maxLinearVel);
    fc.SaveFloat(s.maxAngularVel);
    fc.SaveFloat(s.autoDisableLinearVel);
    fc.SaveFloat(s.autoDisableAngularVel);
    fc.SaveFloat(s.linearVelGate);
    fc.SaveFloat(s.angularVelGate);
    fc.SaveFloat(s.airTime);
    fc.SaveBool(s.forceAirFlag);
    fc.SaveFloat(s.freeFallTime);
    fc.SaveBool(s.hasBody);
    if (s.hasBody) {
        fc.SaveVector(s.pos);
        for (int i = 0; i < 9; ++i) fc.SaveFloat(s.rot[i]);
        fc.SaveVector(s.linVel);
        fc.SaveVector(s.angVel);
        fc.SaveVector(s.force);
        fc.SaveVector(s.torque);
        fc.SaveBool(s.gravityMode);
        fc.SaveBool(s.autoDisableFlag);
        fc.SaveFloat(s.mass);
        fc.SaveBool(s.enabled);
    }
}

chrome::physics::RuntimeOdePhysics::OdePhysicsSnapshot LoadOdePhysicsSnapshotFromChunk(
    chrome::jvm::RuntimeFileChunk& fc) {
    // SRC: ChromeEngine2.c:99630-99925 (FUN_100d7590 CODEPhysics::SGLoad)
    chrome::physics::RuntimeOdePhysics::OdePhysicsSnapshot s{};
    for (int i = 0; i < 5; ++i) s.collisionResponse[i] = fc.LoadInt();
    for (int i = 0; i < 5; ++i) s.collisionResponseParam[i] = fc.LoadFloat();
    s.massPoint = fc.LoadBool();
    s.collisionHullForTrees = fc.LoadBool();
    s.frozen = fc.LoadBool();
    s.maxLinearVel = fc.LoadFloat();
    s.maxAngularVel = fc.LoadFloat();
    s.autoDisableLinearVel = fc.LoadFloat();
    s.autoDisableAngularVel = fc.LoadFloat();
    s.linearVelGate = fc.LoadFloat();
    s.angularVelGate = fc.LoadFloat();
    s.airTime = fc.LoadFloat();
    s.forceAirFlag = fc.LoadBool();
    s.freeFallTime = fc.LoadFloat();
    s.hasBody = fc.LoadBool();
    if (s.hasBody) {
        fc.LoadVector(s.pos);
        for (int i = 0; i < 9; ++i) s.rot[i] = fc.LoadFloat();
        fc.LoadVector(s.linVel);
        fc.LoadVector(s.angVel);
        fc.LoadVector(s.force);
        fc.LoadVector(s.torque);
        s.gravityMode = fc.LoadBool();
        s.autoDisableFlag = fc.LoadBool();
        s.mass = fc.LoadFloat();
        s.enabled = fc.LoadBool();
    }
    return s;
}

int32_t FindMeshBoneElementIdx(const chrome::level::Runtime3daMesh* mesh,
                               const std::string& boneName,
                               int32_t savedElemId) {
    // SRC: ChromeEngine2.c:26397-26456 (CMesh::CreateTree keeps "_0" LOD0 elements and strips "_0" suffix),
    //      ChromeEngine2.c:31577-31597 (FUN_1002af20 _stricmp over LOD0 element table)
    if (mesh && savedElemId >= 0 && static_cast<size_t>(savedElemId) < mesh->elements.size()) {
        return savedElemId;
    }
    if (!mesh || boneName.empty()) return savedElemId;
    auto toLow = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    auto findByName = [&](const std::string& needle) -> int32_t {
        for (size_t i = 0; i < mesh->elements.size(); ++i) {
            if (toLow(mesh->elements[i].name) == needle) {
                return static_cast<int32_t>(i);
            }
        }
        const std::string needleLod0 = needle + "_0";
        for (size_t i = 0; i < mesh->elements.size(); ++i) {
            if (toLow(mesh->elements[i].name) == needleLod0) {
                return static_cast<int32_t>(i);
            }
        }
        for (size_t i = 0; i < mesh->elements.size(); ++i) {
            std::string en = toLow(mesh->elements[i].name);
            if (en.size() > 2 && en[en.size() - 2] == '_' && std::isdigit(static_cast<unsigned char>(en.back()))) {
                en.resize(en.size() - 2);
                if (en == needle) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    };
    if (const int32_t idx1 = findByName(toLow("Bip01 " + boneName)); idx1 >= 0) {
        return idx1;
    }
    if (const int32_t idx2 = findByName(toLow(boneName)); idx2 >= 0) {
        return idx2;
    }
    return savedElemId;
}

} // namespace

jboolean JNICALL JniGameObjectNativeSGSave(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:81774-81920 (CGameObject::NativeSGSave), 56371-56525 (CControlObject::NativeSGSave),
    //      63371-63428 (CMeshObject::NativeSGSave), 243715-243950 (CCallMethodManager::Save)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !chunkObj) return JNI_FALSE;
    const uint32_t handle = b->ReadThisIdFromJava(thiz);
    auto* obj = b->FindObject(handle);
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!obj || !fc) return JNI_FALSE;

    RuntimeModule* mod = b->ResolveOwnerModule(obj);

    // 1. Base CGameObject state (name, activeOnModule, input subscriptions, callMethodsFrozen, active + disabled timers)
    // SRC: ChromeEngine2.c:81774-81920 (FUN_100a5550/FUN_100a55b0), 243715-243950 (FUN_101d5c90)
    fc->SaveString(obj->name);
    fc->SaveBool(obj->activeOnModule);
    fc->SaveBool(obj->keyRequested);
    fc->SaveBool(obj->keyRequestedExclusive);
    fc->SaveBool(obj->mouseAxisRequested);
    fc->SaveBool(obj->mouseButtonRequested);
    fc->SaveBool(obj->callMethodsFrozen);

    auto saveTimerList = [&](const std::vector<RuntimeTimeHandlerEntry>& srcList) {
        std::vector<const RuntimeTimeHandlerEntry*> objTimers;
        for (const auto& entry : srcList) {
            if (entry.targetHandle == handle) {
                objTimers.push_back(&entry);
            }
        }
        fc->SaveInt(static_cast<int32_t>(objTimers.size()));
        for (const auto* e : objTimers) {
            fc->SaveString(e->methodName);
            fc->SaveFloat(e->startTime);
            fc->SaveFloat(e->interval);
            fc->SaveFloat(e->maxMinusMin);
            fc->SaveBool(e->periodic);
            fc->SaveBool(e->frozen);
            fc->SaveBool(e->useMinMax);
        }
    };
    if (mod) {
        saveTimerList(mod->timeHandlers);
        saveTimerList(mod->disabledTimeHandlers);
    } else {
        fc->SaveInt(0);
        fc->SaveInt(0);
    }

    // 2. CControlObject state (flags, activeOnModule, physics, velocities, destination, polymorphic CPhysics)
    // SRC: ChromeEngine2.c:56371-56525 (FUN_1005a480), 99630-99925 (FUN_100d7170), 114049-114091 (FUN_100f93d0),
    //      113165-113187 (FUN_100f6aa0), 113425-113445 (FUN_100f74f0), 115400-115428 (FUN_100fb5c0)
    auto* co = b->FindControlObject(handle);
    fc->SaveBool(co != nullptr);
    if (co) {
        fc->SaveInt(static_cast<int32_t>(co->flags));
        fc->SaveBool(co->activeOnModule);
        fc->SaveBool(co->gridIndependent);
        fc->SaveInt(co->physicsType);
        fc->SaveBool(co->physicsActive);
        fc->SaveInt(co->physicsEnv);
        fc->SaveFloat(co->mass);
        fc->SaveVector(co->speed);
        fc->SaveVector(co->destSpeed);
        fc->SaveFloat(co->walkAccel);
        fc->SaveVector(co->walkDestSpeed);
        fc->SaveVector(co->fallSpeed);
        fc->SaveVector(co->maxFallSpeed);
        fc->SaveVector(co->jumpSpeed);
        fc->SaveFloat(co->angSpeed);
        fc->SaveFloat(co->maxAngSpeed);
        fc->SaveFloat(co->maxClimbAngle);
        fc->SaveFloat(co->maxAcceleration);
        fc->SaveVector(co->destDir);
        fc->SaveBool(co->hasDestDir);
        fc->SaveBool(co->facingFlag);
        fc->SaveBool(co->hasDestinationPos);
        fc->SaveVector(co->destinationPos);
        fc->SaveFloat(co->destinationRadius);
        // SRC: ChromeEngine2.c:55198 (FUN_10058910: unified 32-bit collFlags at +0x200)
        fc->SaveInt(static_cast<int32_t>(co->collFlags & 0x0000000Fu));
        fc->SaveInt(static_cast<int32_t>(co->collFlags & 0x000000F0u));
        fc->SaveInt(static_cast<int32_t>(co->collFlags & 0x00000F00u));
        fc->SaveInt(static_cast<int32_t>(co->collFlags));

        // Polymorphic CPhysics::SGSave
        if (co->physicsType == 9 && mod && mod->odeWorld) {
            if (auto* gw = mod->odeWorld->FindGravityWalkForObject(handle)) {
                fc->SaveInt(9);
                const auto gwSnap = gw->CaptureGravityWalkSnapshot();
                SaveOdePhysicsSnapshotToChunk(*fc, gwSnap.base);
                fc->SaveVector(gwSnap.desiredVelChrome);
                fc->SaveVector(gwSnap.velAccumulator);
                fc->SaveVector(gwSnap.fdir1);
                fc->SaveBool(gwSnap.onGround);
                fc->SaveBool(gwSnap.moveBlockedBySlope);
                fc->SaveBool(gwSnap.jumpingInAir);
                fc->SaveBool(gwSnap.disabledUntilInputImpulse);
                fc->SaveBool(gwSnap.ignorePositionChange);
                fc->SaveFloat(gwSnap.blockMoveTimer);
                fc->SaveInt(gwSnap.doneUpdates);
                fc->SaveFloat(gwSnap.capsuleRadiusChrome);
                fc->SaveFloat(gwSnap.capsuleHeightChrome);
                fc->SaveFloat(gwSnap.footOffsetChrome);
                for (int i = 0; i < 5; ++i) fc->SaveInt(gwSnap.savedCollisionResponse[i]);
                for (int i = 0; i < 2; ++i) fc->SaveBool(gwSnap.stateBParams[i]);
                for (int i = 0; i < 5; ++i) fc->SaveFloat(gwSnap.stateFParams[i]);
            } else {
                fc->SaveInt(0);
            }
        } else if (co->physicsType == 1) {
            // CPhysicsWalk (FUN_100f6aa0: 3x Vector)
            fc->SaveInt(1);
            fc->SaveVector(co->walkDestSpeed);
            fc->SaveVector(co->fallSpeed);
            fc->SaveVector(co->maxFallSpeed);
        } else if (co->physicsType == 3 || co->physicsType == 4) {
            // CPhysicsFly / non-ODE GravityWalk (FUN_100f74f0: 2x Vector)
            fc->SaveInt(3);
            fc->SaveVector(co->destSpeed);
            fc->SaveVector(co->fallSpeed);
        } else if (co->physicsType == 5) {
            // CPhysicsBullet (FUN_100fb5c0: Vector + int32 + float + bool)
            fc->SaveInt(5);
            fc->SaveVector(co->speed);
            fc->SaveInt(co->bulletBounces);
            fc->SaveFloat(co->bulletLifeTime);
            fc->SaveBool(co->bulletActive);
        } else {
            fc->SaveInt(0);
        }
    }

    // 3. CMeshObject state (rendering, skin, color/alpha flags, primary anim + morphing + channels + overrides + ragdoll)
    // SRC: ChromeEngine2.c:63371-63428 (FUN_10080d80), 30965-30996 (FUN_1002a150), 200776-201020 (CODEBiped)
    auto* mo = b->FindMeshObject(handle);
    fc->SaveBool(mo != nullptr);
    if (mo) {
        fc->SaveBool(mo->renderingEnabled);
        fc->SaveBool(mo->lightingEnabled);
        fc->SaveString(mo->skinName);
        fc->SaveFloat(mo->meshColor[0]);
        fc->SaveFloat(mo->meshColor[1]);
        fc->SaveFloat(mo->meshColor[2]);
        fc->SaveFloat(mo->meshColor[3]);
        fc->SaveBool(mo->colorEnabled);
        fc->SaveBool(mo->alphaEnabled);
        fc->SaveBool(mo->facingObserver);
        fc->SaveInt(mo->traceCollType);

        fc->SaveInt(mo->anim.activeSeqId);
        fc->SaveInt(mo->anim.primaryElementIndex);
        fc->SaveString(mo->anim.activeSeqName);
        fc->SaveFloat(mo->anim.currentFrame);
        fc->SaveFloat(mo->anim.freqScale);
        fc->SaveBool(mo->anim.playing);
        fc->SaveBool(mo->anim.looping);
        fc->SaveInt(mo->anim.loopsRemaining);
        fc->SaveByte(mo->anim.animType);
        fc->SaveInt(mo->anim.prevSeqId);
        fc->SaveFloat(mo->anim.morphFromFrame);
        fc->SaveFloat(mo->anim.morphAlpha);
        fc->SaveFloat(mo->anim.morphTime);
        fc->SaveBool(mo->anim.hasManualFrame);

        fc->SaveInt(static_cast<int32_t>(mo->anim.elementChannels.size()));
        for (const auto& [elemIdx, ch] : mo->anim.elementChannels) {
            fc->SaveInt(elemIdx);
            fc->SaveInt(ch.activeSeqId);
            fc->SaveInt(ch.prevSeqId);
            fc->SaveFloat(ch.currentFrame);
            fc->SaveFloat(ch.morphFromFrame);
            fc->SaveFloat(ch.morphAlpha);
            fc->SaveFloat(ch.morphTime);
            fc->SaveFloat(ch.freqScale);
            fc->SaveBool(ch.playing);
            fc->SaveBool(ch.looping);
            fc->SaveBool(ch.hasManualFrame);
            fc->SaveInt(ch.loopsRemaining);
        }

        fc->SaveInt(static_cast<int32_t>(mo->anim.elementLocalOverrides.size()));
        for (const auto& [elemIdx, mat] : mo->anim.elementLocalOverrides) {
            fc->SaveInt(elemIdx);
            for (int i = 0; i < 16; ++i) fc->SaveFloat(mat[static_cast<size_t>(i)]);
        }

        fc->SaveInt(static_cast<int32_t>(mo->anim.proceduralAnims.size()));
        for (const auto& [elemIdx, pa] : mo->anim.proceduralAnims) {
            fc->SaveInt(elemIdx);
            fc->SaveByte(pa.animType);
            fc->SaveFloat(pa.rotBlendT);
            for (int i = 0; i < 4; ++i) fc->SaveFloat(pa.qTarget[i]);
            for (int i = 0; i < 4; ++i) fc->SaveFloat(pa.qPrev[i]);
            fc->SaveBool(pa.hasProceduralRot);
        }

        fc->SaveInt(static_cast<int32_t>(mo->hiddenElements.size()));
        for (bool hidden : mo->hiddenElements) fc->SaveBool(hidden);

        fc->SaveInt(static_cast<int32_t>(mo->elementCollisionEnabled.size()));
        for (bool collEn : mo->elementCollisionEnabled) fc->SaveBool(collEn);

        const bool hasBiped = (mo->odeBiped != nullptr && mo->odeBiped->IsCreated());
        fc->SaveBool(hasBiped);
        if (hasBiped) {
            const auto snap = mo->odeBiped->CaptureSnapshot();
            fc->SaveFloat(snap.bodyMass);
            fc->SaveBool(snap.frozen);
            fc->SaveLong(static_cast<int64_t>(snap.simulatedSteps));
            fc->SaveInt(static_cast<int32_t>(snap.bones.size()));
            for (const auto& bs : snap.bones) {
                fc->SaveString(bs.boneName);
                fc->SaveInt(bs.meshElementId);
                for (int i = 0; i < 16; ++i) fc->SaveFloat(bs.worldMat[static_cast<size_t>(i)]);
                fc->SaveBool(bs.hasLiveBody);
                if (bs.hasLiveBody) {
                    fc->SaveVector(bs.pos);
                    for (int i = 0; i < 9; ++i) fc->SaveFloat(bs.rot[i]);
                    fc->SaveVector(bs.linVel);
                    fc->SaveVector(bs.angVel);
                    fc->SaveBool(bs.enabled);
                }
            }
        }
    }

    // 4. CModule state (tagged with 'MOD2', backward-compatible with 'MODT' in Load)
    // SRC: ChromeEngine2.c:13039-13125 (CLevelTimer), 108276-108370 (CODEPhysicsManager),
    //      38211-38218 (CWater), 174018-174049 (CFXManager), 157464-157750 (CFXBrokenGlassManager)
    constexpr int32_t kModuleStateTagV2 = 0x32444F4D; // 'MOD2'
    if (auto* selfMod = b->FindModule(handle)) {
        fc->SaveInt(kModuleStateTagV2);
        fc->SaveFloat(selfMod->timer.currentTimeSec);
        fc->SaveFloat(selfMod->timer.speedUp);
        fc->SaveBool(selfMod->timer.stopped);
        fc->SaveBool(selfMod->timer.forceFromGameTimer);
        fc->SaveFloat(selfMod->physicsLastUpdateTime);
        fc->SaveBool(selfMod->callMethodsFrozen);

        // CODEPhysicsManager (FUN_100e27b0)
        const bool hasOdeWorld = (selfMod->odeWorld != nullptr);
        fc->SaveBool(hasOdeWorld);
        if (hasOdeWorld) {
            const auto& cfg = selfMod->odeWorld->Config();
            fc->SaveFloat(cfg.fixedUpdateTime);
            fc->SaveVector(cfg.gravity);
            fc->SaveFloat(cfg.erp);
            fc->SaveFloat(cfg.cfm);
            fc->SaveLong(static_cast<int64_t>(selfMod->odeWorld->StepCount()));
            fc->SaveBool(cfg.enableOde);
            fc->SaveBool(cfg.enableAutoUpdate);
        }

        // CWater (FUN_100399d0)
        fc->SaveBool(selfMod->waterSystem.IsWaterEnabled());
        fc->SaveFloat(selfMod->waterSystem.GetWaterLevel());

        // CFXBrokenGlassManager (FUN_1013fe60 / FUN_10140060)
        int32_t nextGlassId = 1;
        std::vector<chrome::env::RuntimeBrokenGlassManager::RuntimeGlassSaveRecord> glassRecords;
        selfMod->brokenGlassManager.CaptureSaveState(nextGlassId, glassRecords);
        fc->SaveInt(nextGlassId);
        fc->SaveInt(static_cast<int32_t>(glassRecords.size()));
        for (const auto& rec : glassRecords) {
            int32_t meshUid = -1;
            if (auto* glassObj = b->FindObject(rec.meshObjHandle)) {
                meshUid = glassObj->uniqueId;
            }
            fc->SaveInt(rec.glassId);
            fc->SaveInt(rec.state);
            fc->SaveInt(meshUid);
            fc->SaveInt(rec.meshElementIdx);
            fc->SaveFloat(rec.elapsedBrokenSec);
            fc->SaveFloat(rec.ageSec);
            fc->SaveFloat(rec.maxFragmentSize);
            fc->SaveVector(rec.gravity);
        }
    }

    return JNI_TRUE;
}

jboolean JNICALL JniGameObjectNativeSGLoad(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:81774-81920 (CGameObject::NativeSGLoad), 56371-56525 (CControlObject::NativeSGLoad),
    //      63371-63428 (CMeshObject::NativeSGLoad), 243715-243950 (CCallMethodManager::Load)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !chunkObj) return JNI_FALSE;
    const uint32_t handle = b->ReadThisIdFromJava(thiz);
    auto* obj = b->FindObject(handle);
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!obj || !fc) return JNI_FALSE;

    // Clear exclusive keyboard owner if this object held it prior to load (FUN_10003c50:10025)
    if (b->ExclusiveKeyOwnerHandle() == handle) {
        b->SetExclusiveKeyOwnerHandle(0);
    }

    // 1. Base CGameObject state
    obj->name = fc->LoadChunkString();
    obj->activeOnModule = fc->LoadBool();
    obj->keyRequested = fc->LoadBool();
    obj->keyRequestedExclusive = fc->LoadBool();
    obj->mouseAxisRequested = fc->LoadBool();
    obj->mouseButtonRequested = fc->LoadBool();
    obj->callMethodsFrozen = fc->LoadBool();

    if (obj->keyRequestedExclusive) {
        b->SetExclusiveKeyOwnerHandle(handle);
    }

    RuntimeModule* mod = b->ResolveOwnerModule(obj);
    // Sync non-spatial GameObject presence in mod->childObjectIds per FUN_100a53d0:81841-81859
    if (mod && !b->FindControlObject(handle) && obj->handleType != RuntimeHandleType::Module) {
        auto& children = mod->childObjectIds;
        if (obj->activeOnModule) {
            if (std::find(children.begin(), children.end(), handle) == children.end()) {
                children.push_back(handle);
            }
        } else {
            children.erase(std::remove(children.begin(), children.end(), handle), children.end());
        }
    }

    // Clear both active and disabled timers for this object before loading (FUN_101d53c0)
    if (mod) {
        auto eraseForHandle = [handle](std::vector<RuntimeTimeHandlerEntry>& list) {
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [handle](const RuntimeTimeHandlerEntry& e) { return e.targetHandle == handle; }),
                       list.end());
        };
        eraseForHandle(mod->timeHandlers);
        eraseForHandle(mod->disabledTimeHandlers);
    }
    auto loadTimerList = [&](std::vector<RuntimeTimeHandlerEntry>* dstList) {
        const int32_t timerCount = fc->LoadInt();
        for (int32_t i = 0; i < timerCount && fc->GetDataToRead() > 0; ++i) {
            RuntimeTimeHandlerEntry e{};
            e.targetHandle = handle;
            e.methodName = fc->LoadChunkString();
            e.startTime = fc->LoadFloat();
            e.interval = fc->LoadFloat();
            e.maxMinusMin = fc->LoadFloat();
            e.periodic = fc->LoadBool();
            e.frozen = fc->LoadBool();
            e.useMinMax = fc->LoadBool();
            if (dstList && !e.methodName.empty()) {
                dstList->push_back(std::move(e));
            }
        }
    };
    loadTimerList(mod ? &mod->timeHandlers : nullptr);
    loadTimerList(mod ? &mod->disabledTimeHandlers : nullptr);

    // 2. CControlObject state + polymorphic CPhysics
    const bool hasCo = fc->LoadBool();
    if (hasCo) {
        auto* co = b->FindControlObject(handle);
        const uint32_t flags = static_cast<uint32_t>(fc->LoadInt());
        const bool activeOnMod = fc->LoadBool();
        const bool gridIndep = fc->LoadBool();
        const int32_t physType = fc->LoadInt();
        const bool physActive = fc->LoadBool();
        const int32_t physEnv = fc->LoadInt();
        const float mass = fc->LoadFloat();
        float speed[3], destSpeed[3], walkDestSpeed[3], fallSpeed[3], maxFallSpeed[3], jumpSpeed[3], destDir[3], destPos[3];
        fc->LoadVector(speed);
        fc->LoadVector(destSpeed);
        const float walkAccel = fc->LoadFloat();
        fc->LoadVector(walkDestSpeed);
        fc->LoadVector(fallSpeed);
        fc->LoadVector(maxFallSpeed);
        fc->LoadVector(jumpSpeed);
        const float angSpeed = fc->LoadFloat();
        const float maxAngSpeed = fc->LoadFloat();
        const float maxClimbAngle = fc->LoadFloat();
        const float maxAccel = fc->LoadFloat();
        fc->LoadVector(destDir);
        const bool hasDestDir = fc->LoadBool();
        const bool facingFlag = fc->LoadBool();
        const bool hasDestPos = fc->LoadBool();
        fc->LoadVector(destPos);
        const float destRadius = fc->LoadFloat();
        const int32_t collType = fc->LoadInt();
        const int32_t collAction = fc->LoadInt();
        const int32_t collHandler = fc->LoadInt();
        const uint32_t collFlags = static_cast<uint32_t>(fc->LoadInt());

        const int32_t physStateKind = fc->LoadInt();
        chrome::physics::RuntimeOdeGravityWalk::OdeGravityWalkSnapshot gwSnap{};
        float walkVec0[3]{}, walkVec1[3]{}, walkVec2[3]{};
        float flyVec0[3]{}, flyVec1[3]{};
        float bulletSpeed[3]{};
        int32_t bulletBounces = 0;
        float bulletLifeTime = 0.0f;
        bool bulletActive = false;

        if (physStateKind == 9) {
            gwSnap.base = LoadOdePhysicsSnapshotFromChunk(*fc);
            fc->LoadVector(gwSnap.desiredVelChrome);
            fc->LoadVector(gwSnap.velAccumulator);
            fc->LoadVector(gwSnap.fdir1);
            gwSnap.onGround = fc->LoadBool();
            gwSnap.moveBlockedBySlope = fc->LoadBool();
            gwSnap.jumpingInAir = fc->LoadBool();
            gwSnap.disabledUntilInputImpulse = fc->LoadBool();
            gwSnap.ignorePositionChange = fc->LoadBool();
            gwSnap.blockMoveTimer = fc->LoadFloat();
            gwSnap.doneUpdates = fc->LoadInt();
            gwSnap.capsuleRadiusChrome = fc->LoadFloat();
            gwSnap.capsuleHeightChrome = fc->LoadFloat();
            gwSnap.footOffsetChrome = fc->LoadFloat();
            for (int i = 0; i < 5; ++i) gwSnap.savedCollisionResponse[i] = fc->LoadInt();
            for (int i = 0; i < 2; ++i) gwSnap.stateBParams[i] = fc->LoadBool();
            for (int i = 0; i < 5; ++i) gwSnap.stateFParams[i] = fc->LoadFloat();
        } else if (physStateKind == 1) {
            fc->LoadVector(walkVec0);
            fc->LoadVector(walkVec1);
            fc->LoadVector(walkVec2);
        } else if (physStateKind == 3) {
            fc->LoadVector(flyVec0);
            fc->LoadVector(flyVec1);
        } else if (physStateKind == 5) {
            fc->LoadVector(bulletSpeed);
            bulletBounces = fc->LoadInt();
            bulletLifeTime = fc->LoadFloat();
            bulletActive = fc->LoadBool();
        }

        if (co) {
            const int32_t prevPhysType = co->physicsType;
            co->flags = flags;
            co->activeOnModule = activeOnMod;
            co->gridIndependent = gridIndep;
            co->physicsType = physType;
            co->physicsActive = physActive;
            co->physicsEnv = physEnv;
            co->mass = mass;
            std::memcpy(co->speed, speed, sizeof(speed));
            std::memcpy(co->destSpeed, destSpeed, sizeof(destSpeed));
            co->walkAccel = walkAccel;
            std::memcpy(co->walkDestSpeed, walkDestSpeed, sizeof(walkDestSpeed));
            std::memcpy(co->fallSpeed, fallSpeed, sizeof(fallSpeed));
            std::memcpy(co->maxFallSpeed, maxFallSpeed, sizeof(maxFallSpeed));
            std::memcpy(co->jumpSpeed, jumpSpeed, sizeof(jumpSpeed));
            co->angSpeed = angSpeed;
            co->maxAngSpeed = maxAngSpeed;
            co->maxClimbAngle = maxClimbAngle;
            co->maxAcceleration = maxAccel;
            std::memcpy(co->destDir, destDir, sizeof(destDir));
            co->hasDestDir = hasDestDir;
            co->facingFlag = facingFlag;
            co->hasDestinationPos = hasDestPos;
            std::memcpy(co->destinationPos, destPos, sizeof(destPos));
            co->destinationRadius = destRadius;
            // SRC: ChromeEngine2.c:55198 (FUN_10058910: unified 32-bit collFlags at +0x200)
            uint32_t mergedColl = collFlags;
            if ((mergedColl & 0x0000000Fu) == 0u && collType != 0) {
                mergedColl |= (static_cast<uint32_t>(collType) & 0x0000000Fu);
            }
            if ((mergedColl & 0x000000F0u) == 0u && collAction != 0) {
                mergedColl |= (static_cast<uint32_t>(collAction) & 0x000000F0u);
            }
            if ((mergedColl & 0x00000F00u) == 0u && collHandler != 0) {
                mergedColl |= (static_cast<uint32_t>(collHandler) & 0x00000F00u);
            }
            co->collFlags = mergedColl;
            b->SyncControlObjectCollision(*co);

            // SRC: ChromeEngine2.c:56463-56470 (CControlObject::NativeSGLoad -> SetPhysicsType vtable+0xd0),
            //      55423-55425 (FUN_10058dc0 -> FUN_100f8ab0 syncs CODEGravityWalk position)
            if (prevPhysType != physType) {
                b->SetupControlObjectOdePhysics(*co, physType);
            } else if (physType == 9) {
                if (mod && (!mod->odeWorld || !mod->odeWorld->FindGravityWalkForObject(co->handleId))) {
                    b->SetupControlObjectOdePhysics(*co, physType);
                } else if (physStateKind != 9) {
                    b->SyncControlObjectToOde(*co);
                }
            }

            if (physStateKind == 9 && mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co->handleId)) {
                    gw->SetControlObjectMass(co->mass);
                    gw->SetControlObjectPhysicsActive(co->physicsActive);
                    gw->RestoreGravityWalkSnapshot(gwSnap);
                }
            } else if (physStateKind == 1) {
                std::memcpy(co->walkDestSpeed, walkVec0, sizeof(walkVec0));
                std::memcpy(co->fallSpeed, walkVec1, sizeof(walkVec1));
                std::memcpy(co->maxFallSpeed, walkVec2, sizeof(walkVec2));
            } else if (physStateKind == 3) {
                std::memcpy(co->destSpeed, flyVec0, sizeof(flyVec0));
                std::memcpy(co->fallSpeed, flyVec1, sizeof(flyVec1));
            } else if (physStateKind == 5) {
                std::memcpy(co->speed, bulletSpeed, sizeof(bulletSpeed));
                co->bulletBounces = bulletBounces;
                co->bulletLifeTime = bulletLifeTime;
                co->bulletActive = bulletActive;
            }

            // SRC: ChromeEngine2.c:56470, 57595-57622 (FUN_10060070(this, 1): detach & stop all sounds attached to object)
            b->DetachAllSoundsForObject(handle);
        }
    }

    // 3. CMeshObject state + RuntimeOdeBiped
    const bool hasMo = fc->LoadBool();
    if (hasMo) {
        auto* mo = b->FindMeshObject(handle);
        const bool rendEnabled = fc->LoadBool();
        const bool lightEnabled = fc->LoadBool();
        const std::string skinName = fc->LoadChunkString();
        const float c0 = fc->LoadFloat();
        const float c1 = fc->LoadFloat();
        const float c2 = fc->LoadFloat();
        const float c3 = fc->LoadFloat();
        const bool colorEnabled = fc->LoadBool();
        const bool alphaEnabled = fc->LoadBool();
        const bool facingObserver = fc->LoadBool();
        const int32_t traceCollType = fc->LoadInt();

        const int32_t activeSeqId = fc->LoadInt();
        const int32_t primaryElem = fc->LoadInt();
        const std::string activeSeqName = fc->LoadChunkString();
        const float curFrame = fc->LoadFloat();
        const float freqScale = fc->LoadFloat();
        const bool playing = fc->LoadBool();
        const bool looping = fc->LoadBool();
        const int32_t loopsRem = fc->LoadInt();
        const uint8_t animType = fc->LoadByte();
        const int32_t prevSeqId = fc->LoadInt();
        const float morphFromFrame = fc->LoadFloat();
        const float morphAlpha = fc->LoadFloat();
        const float morphTime = fc->LoadFloat();
        const bool hasManualFrame = fc->LoadBool();

        if (mo) {
            // SRC: ChromeEngine2.c:63371-63428 (FUN_10080d80), 30965-30996 (FUN_1002a150),
            //      200776-200845 (FUN_1018f4f0/f560 CODEBiped teardown)
            b->DeactivateMeshOdeBiped(*mo);
            mo->elementWorldOverrides.clear();
            mo->anim.elementLocalOverrides.clear();
            mo->anim.proceduralAnims.clear();
            mo->materialOverrides.clear();
            mo->elementMaterialOverrides.clear();

            mo->renderingEnabled = rendEnabled;
            mo->lightingEnabled = lightEnabled;
            mo->skinName = skinName;
            mo->meshColor[0] = c0;
            mo->meshColor[1] = c1;
            mo->meshColor[2] = c2;
            mo->meshColor[3] = c3;
            mo->colorEnabled = colorEnabled;
            mo->alphaEnabled = alphaEnabled;
            mo->facingObserver = facingObserver;
            // SRC: ChromeEngine2.c:60417 (FUN_1007b1e0: default traceCollType = 1 _COARSE_BOX),
            //      ChromeEngine2.c:63420 (FUN_10080d80: saves +0x66C),
            //      Original/ChromeEngine2.dll:0x1007AB49-0x1007AD7B (CMeshObject::Trace switch 1..6),
            //      JavaChromeEngine/Enums/ECollTraceFlags.java:5-21 (valid enum range is 1..6; 0 is invalid)
            // Legacy pre-QA-126 saves wrote 0 for objects whose traceCollType came from .map chunk 0x000E;
            // only apply saved traceCollType when in valid 1..6 range so .map/init _HULL (5) is preserved.
            if (traceCollType >= 1 && traceCollType <= 6) {
                mo->traceCollType = traceCollType;
            }

            mo->anim.activeSeqId = activeSeqId;
            mo->anim.primaryElementIndex = primaryElem;
            mo->anim.activeSeqName = activeSeqName;
            mo->anim.currentFrame = curFrame;
            mo->anim.freqScale = freqScale;
            mo->anim.playing = playing;
            mo->anim.looping = looping;
            mo->anim.loopsRemaining = loopsRem;
            mo->anim.animType = animType;
            mo->anim.prevSeqId = prevSeqId;
            mo->anim.morphFromFrame = morphFromFrame;
            mo->anim.morphAlpha = morphAlpha;
            mo->anim.morphTime = morphTime;
            mo->anim.hasManualFrame = hasManualFrame;
            mo->anim.elementChannels.clear();
        }

        const int32_t chanCount = fc->LoadInt();
        for (int32_t i = 0; i < chanCount && fc->GetDataToRead() > 0; ++i) {
            const int32_t elemIdx = fc->LoadInt();
            RuntimeMeshAnimChannel ch{};
            ch.elementIndex = elemIdx;
            ch.activeSeqId = fc->LoadInt();
            ch.prevSeqId = fc->LoadInt();
            ch.currentFrame = fc->LoadFloat();
            ch.morphFromFrame = fc->LoadFloat();
            ch.morphAlpha = fc->LoadFloat();
            ch.morphTime = fc->LoadFloat();
            ch.freqScale = fc->LoadFloat();
            ch.playing = fc->LoadBool();
            ch.looping = fc->LoadBool();
            ch.hasManualFrame = fc->LoadBool();
            ch.loopsRemaining = fc->LoadInt();
            if (mo) {
                mo->anim.elementChannels[elemIdx] = ch;
            }
        }

        const int32_t localOvCount = fc->LoadInt();
        for (int32_t i = 0; i < localOvCount && fc->GetDataToRead() > 0; ++i) {
            const int32_t elemIdx = fc->LoadInt();
            std::array<float, 16> mat{};
            for (int m = 0; m < 16; ++m) mat[static_cast<size_t>(m)] = fc->LoadFloat();
            if (mo) {
                mo->anim.elementLocalOverrides[elemIdx] = mat;
            }
        }

        const int32_t procAnimCount = fc->LoadInt();
        for (int32_t i = 0; i < procAnimCount && fc->GetDataToRead() > 0; ++i) {
            const int32_t elemIdx = fc->LoadInt();
            RuntimeElementProceduralAnim pa{};
            pa.animType = fc->LoadByte();
            pa.rotBlendT = fc->LoadFloat();
            for (int q = 0; q < 4; ++q) pa.qTarget[q] = fc->LoadFloat();
            for (int q = 0; q < 4; ++q) pa.qPrev[q] = fc->LoadFloat();
            pa.hasProceduralRot = fc->LoadBool();
            if (mo) {
                mo->anim.proceduralAnims[elemIdx] = pa;
            }
        }

        const int32_t hiddenCount = fc->LoadInt();
        std::vector<bool> loadedHidden;
        loadedHidden.reserve(static_cast<size_t>(std::max(0, hiddenCount)));
        for (int32_t i = 0; i < hiddenCount && fc->GetDataToRead() > 0; ++i) {
            loadedHidden.push_back(fc->LoadBool());
        }

        const int32_t elemCollCount = fc->LoadInt();
        std::vector<bool> loadedElemColl;
        loadedElemColl.reserve(static_cast<size_t>(std::max(0, elemCollCount)));
        for (int32_t i = 0; i < elemCollCount && fc->GetDataToRead() > 0; ++i) {
            loadedElemColl.push_back(fc->LoadBool());
        }

        const bool hasBiped = fc->LoadBool();
        chrome::physics::RuntimeOdeBiped::OdeBipedSnapshot bipedSnap{};
        if (hasBiped) {
            bipedSnap.bodyMass = fc->LoadFloat();
            bipedSnap.frozen = fc->LoadBool();
            bipedSnap.simulatedSteps = static_cast<uint64_t>(fc->LoadLong());
            const int32_t boneCount = fc->LoadInt();
            bipedSnap.bones.reserve(static_cast<size_t>(std::max(0, boneCount)));
            for (int32_t i = 0; i < boneCount && fc->GetDataToRead() > 0; ++i) {
                chrome::physics::RuntimeOdeBiped::OdeBipedBoneSnapshot bs{};
                bs.boneName = fc->LoadChunkString();
                bs.meshElementId = fc->LoadInt();
                for (int m = 0; m < 16; ++m) bs.worldMat[static_cast<size_t>(m)] = fc->LoadFloat();
                bs.hasLiveBody = fc->LoadBool();
                if (bs.hasLiveBody) {
                    fc->LoadVector(bs.pos);
                    for (int r = 0; r < 9; ++r) bs.rot[r] = fc->LoadFloat();
                    fc->LoadVector(bs.linVel);
                    fc->LoadVector(bs.angVel);
                    bs.enabled = fc->LoadBool();
                }
                bipedSnap.bones.push_back(std::move(bs));
            }
        }

        if (mo) {
            // Re-apply skin (.skn) so materialOverrides/loadedSkins/hiddenElements match saved skinName
            // SRC: ChromeEngine2.c:63339-63368 (FUN_10080a70), 63371-63428 (FUN_10080d80)
            if (!mo->skinName.empty()) {
                b->ApplyMeshSkin(*mo, mo->skinName, false);
            } else {
                mo->loadedSkins.clear();
            }

            // Restore explicit element hidden/collision overrides saved after skin application
            // SRC: ChromeEngine2.c:28286 (FUN_10025d90), 108787 (invalidate ODE StaticObjects cache on element collision restore)
            if (!loadedHidden.empty()) {
                mo->hiddenElements = std::move(loadedHidden);
            }
            if (!loadedElemColl.empty()) {
                mo->elementCollisionEnabled = std::move(loadedElemColl);
                if (mod && mod->odeWorld) {
                    mod->odeWorld->InvalidateGeomTriCache();
                }
            }

            if (hasBiped) {
                mo->odeBiped = std::make_unique<chrome::physics::RuntimeOdeBiped>();
                mo->odeBipedMass = bipedSnap.bodyMass;
                const auto* mesh = b->GetCached3da(mo->meshAssetId);
                if (bipedSnap.frozen || !mod) {
                    mo->odeBiped->RestoreFrozenSnapshot(bipedSnap);
                } else {
                    auto* odeWorld = b->EnsureModuleOdeWorld(*mod);
                    if (odeWorld) {
                        // Collect per-bone local AABBs from .3da so RestoreLiveSnapshot reproduces exact
                        // aabbCenterCm (+0x2c8), geom extents and joint pivots without solver mismatch.
                        // SRC: ChromeEngine2.c:198826-198965 (FUN_1018af00), Data/Physics/ODEBiped.scr:200-214
                        static constexpr const char* kRagdollBones[15] = {
                            "Pelvis", "Spine1", "Head",
                            "L Upperarm", "L Forearm",
                            "R Upperarm", "R Forearm",
                            "L Thigh", "R Thigh",
                            "L Calf", "R Calf",
                            "L Hand", "R Hand", "L Foot", "R Foot"
                        };
                        std::unordered_map<std::string, std::array<float, 6>> initialBoneAabbs;
                        if (mesh) {
                            for (const char* bName : kRagdollBones) {
                                const int32_t elIdx = FindMeshBoneElementIdx(mesh, bName, -1);
                                if (elIdx >= 0 && static_cast<size_t>(elIdx) < mesh->elements.size()) {
                                    const auto& el = mesh->elements[static_cast<size_t>(elIdx)];
                                    initialBoneAabbs[bName] = {
                                        el.bbox_min[0], el.bbox_min[1], el.bbox_min[2],
                                        el.bbox_max[0], el.bbox_max[1], el.bbox_max[2]
                                    };
                                }
                            }
                        }
                        if (mo->odeBiped->RestoreLiveSnapshot(
                                *odeWorld,
                                mo->handleId,
                                b->ResolveGamePath("Data/Physics/ODEBiped.scr"),
                                bipedSnap,
                                initialBoneAabbs.empty() ? nullptr : &initialBoneAabbs)) {
                            // Resolve bone meshElementId once and register live ragdoll in activeOdeBipedHandles
                            // SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00), docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.2
                            for (const auto& bs : bipedSnap.bones) {
                                const int32_t elIdx = FindMeshBoneElementIdx(mesh, bs.boneName, bs.meshElementId);
                                if (elIdx >= 0) {
                                    mo->odeBiped->SetBoneMeshElementId(bs.boneName, elIdx);
                                }
                            }
                            if (!mo->odeBiped->IsFrozen() &&
                                std::find(mod->activeOdeBipedHandles.begin(), mod->activeOdeBipedHandles.end(), mo->handleId) ==
                                    mod->activeOdeBipedHandles.end()) {
                                mod->activeOdeBipedHandles.push_back(mo->handleId);
                            }
                        }
                    } else {
                        mo->odeBiped->RestoreFrozenSnapshot(bipedSnap);
                    }
                }
                for (const auto& bs : bipedSnap.bones) {
                    const int32_t elIdx = FindMeshBoneElementIdx(mesh, bs.boneName, bs.meshElementId);
                    if (elIdx >= 0) {
                        RuntimeMeshObject::RuntimeMeshElementOverride ov{};
                        std::memcpy(ov.worldMat, bs.worldMat.data(), sizeof(ov.worldMat));
                        ov.overrideFlag = 9u;
                        ov.dirty = false;
                        mo->elementWorldOverrides[elIdx] = ov;
                    }
                }
            }

            ++mo->anim.animRevision;
            ++mo->materialOverrideRevision;
        }
    }

    // 4. CModule state (peek 'MOD2' or legacy 'MODT' tag so older saves with CurrentState int stay intact)
    // SRC: ChromeEngine2.c:13110-13117 (FUN_10007ee0), 108276-108370 (FUN_100e2910),
    //      38211-38218 (FUN_100399d0), 174018-174049 (FUN_10169550), 157464-157750 (FUN_10140470)
    constexpr int32_t kModuleStateTagV1 = 0x544D4F44; // 'MODT'
    constexpr int32_t kModuleStateTagV2 = 0x32444F4D; // 'MOD2'
    if (auto* selfMod = b->FindModule(handle)) {
        int32_t tag = 0;
        if (fc->PeekInt(tag) && (tag == kModuleStateTagV1 || tag == kModuleStateTagV2)) {
            (void)fc->LoadInt(); // consume tag
            const float savedTime = fc->LoadFloat();
            const float savedSpeedUp = fc->LoadFloat();
            const bool savedStopped = fc->LoadBool();
            const bool savedForceFromGame = fc->LoadBool();
            const float savedPhysLastTime = fc->LoadFloat();
            selfMod->timer.currentTimeSec = savedTime;
            selfMod->timer.prevTimeSec = savedTime;
            selfMod->timer.lastGameTimeSec = b->GameState().gameTimer.currentTimeSec;
            if (!selfMod->timer.smoothingRing.empty()) {
                std::fill(selfMod->timer.smoothingRing.begin(), selfMod->timer.smoothingRing.end(), 0.0f);
            }
            selfMod->timer.smoothingIndex = 0;
            selfMod->timer.speedUp = savedSpeedUp;
            selfMod->timer.stopped = savedStopped;
            selfMod->timer.forceFromGameTimer = savedForceFromGame;
            selfMod->physicsLastUpdateTime = savedPhysLastTime;

            if (tag == kModuleStateTagV2) {
                selfMod->callMethodsFrozen = fc->LoadBool();
                selfMod->pendingCreateIds.clear();
                auto& frameEnd = b->MutableGameState().frameEndCalls;
                frameEnd.erase(std::remove_if(frameEnd.begin(), frameEnd.end(),
                                              [&](const RuntimeFrameEndCall& call) {
                                                  const auto* t = b->FindObject(call.targetHandle);
                                                  return !t || t->ownerModuleHandle == selfMod->handleId;
                                              }),
                               frameEnd.end());

                // CODEPhysicsManager (FUN_100e2910)
                const bool hasOdeWorld = fc->LoadBool();
                if (hasOdeWorld) {
                    const float fixedStep = fc->LoadFloat();
                    float grav[3]{};
                    fc->LoadVector(grav);
                    const float erp = fc->LoadFloat();
                    const float cfm = fc->LoadFloat();
                    const int64_t stepCount = fc->LoadLong();
                    (void)stepCount;
                    const bool odeEnabled = fc->LoadBool();
                    const bool autoUpdate = fc->LoadBool();
                    if (auto* odeWorld = b->EnsureModuleOdeWorld(*selfMod)) {
                        odeWorld->SetStepSize(fixedStep);
                        odeWorld->SetGravityChrome(grav);
                        odeWorld->SetErp(erp);
                        odeWorld->SetCfm(cfm);
                        odeWorld->SetOdeEnabled(odeEnabled);
                        odeWorld->SetAutoUpdate(autoUpdate);
                    }
                    selfMod->odeEnabled = odeEnabled;
                }

                // CWater (FUN_100399d0)
                const bool waterEnabled = fc->LoadBool();
                const float waterLevel = fc->LoadFloat();
                selfMod->waterSystem.EnableWater(waterEnabled);
                selfMod->waterSystem.SetWaterLevel(waterLevel);
                selfMod->waterLevel = waterLevel;

                // CFXManager::SGLoad (FUN_10169550: clear transient FX before restoring broken glass)
                if (selfMod->fxManager) {
                    selfMod->fxManager->ClearActiveInstances();
                }

                // CFXBrokenGlassManager (FUN_10140470)
                const int32_t savedNextGlassId = fc->LoadInt();
                const int32_t glassCount = fc->LoadInt();
                std::vector<chrome::env::RuntimeBrokenGlassManager::RuntimeGlassSaveRecord> glassRecords;
                glassRecords.reserve(static_cast<size_t>(std::max(0, glassCount)));
                for (int32_t i = 0; i < glassCount && fc->GetDataToRead() > 0; ++i) {
                    chrome::env::RuntimeBrokenGlassManager::RuntimeGlassSaveRecord rec{};
                    rec.glassId = fc->LoadInt();
                    rec.state = fc->LoadInt();
                    const int32_t meshUid = fc->LoadInt();
                    rec.meshElementIdx = fc->LoadInt();
                    rec.elapsedBrokenSec = fc->LoadFloat();
                    rec.ageSec = fc->LoadFloat();
                    rec.maxFragmentSize = fc->LoadFloat();
                    fc->LoadVector(rec.gravity);
                    if (meshUid >= 0) {
                        if (auto it = selfMod->mapObjectIdToHandle.find(meshUid);
                            it != selfMod->mapObjectIdToHandle.end()) {
                            rec.meshObjHandle = it->second;
                            glassRecords.push_back(rec);
                        }
                    }
                }
                selfMod->brokenGlassManager.RestoreSaveState(savedNextGlassId, glassRecords);
                if (selfMod->odeWorld) {
                    selfMod->odeWorld->InvalidateGeomTriCache();
                }
            }
        }
    }

    return JNI_TRUE;
}

// ============================================================================
// 1. CrashLogStream (1 method)
// SRC: ChromeEngine2.c:90112-90150 (FUN_100c5300)
// ============================================================================
void JNICALL JniCrashLogStreamWrite(JNIEnv* env, jobject, jbyteArray bytes, jint len) {
    // SRC: ChromeEngine2.c:90112-90150 (FUN_100c5300)
    if (!env || !bytes || len <= 0) {
        return;
    }
    const jsize arrLen = env->GetArrayLength(bytes);
    const jsize count = std::min<jsize>(arrLen, static_cast<jsize>(len));
    std::string msg(static_cast<size_t>(count), '\0');
    env->GetByteArrayRegion(bytes, 0, count, reinterpret_cast<jbyte*>(msg.data()));
    std::fwrite(msg.data(), 1, msg.size(), stderr);
    std::fflush(stderr);
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("CRASH", msg);
    }
}

// ============================================================================
// 2. Player (1 method)
// SRC: code.pak (Player.class)
// ============================================================================
jboolean JNICALL JniPlayerIsSoundPlaying(JNIEnv*, jobject, jint soundHandle) {
    // SRC: code.pak (Player.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
            if (b->AudioEngine() && inst->audioEngineVoiceId != 0) {
                const bool playing = inst->isWaveStream
                                         ? b->AudioEngine()->IsPlayingWave(inst->audioEngineVoiceId)
                                         : b->AudioEngine()->IsSound3DPlaying(inst->audioEngineVoiceId);
                return playing ? JNI_TRUE : JNI_FALSE;
            }
        }
    }
    return JNI_FALSE;
}

// ============================================================================
// 3. Actor (2 methods) + shared MakeNoise helper
// SRC: ChromeEngine2.c:89295-89355, code.pak (Actor.class, GameObject.class)
// ============================================================================
void BroadcastNoiseInActiveModule(JNIEnv* env,
                                  RuntimeJniBridge* b,
                                  uint32_t callerHandle,
                                  const float pos[3],
                                  float radius,
                                  int32_t noiseType) {
    // SRC: ChromeEngine2.c:89295-89355 (MakeNoise -> Actor.OnHearNoise callback 0x3a)
    if (!env || !b || radius <= 0.0f) {
        return;
    }
    RuntimeModule* mod = nullptr;
    if (auto* caller = b->FindObject(callerHandle)) {
        mod = b->ResolveOwnerModule(caller);
    }
    if (!mod) {
        mod = b->FindModule(b->ActiveModuleHandle());
    }
    if (!mod) {
        return;
    }

    jclass actorCls = env->FindClass("Actor");
    if (!actorCls || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return;
    }

    const float radiusSq = radius * radius;
    const std::vector<uint32_t> candidates = mod->controlObjectIds;
    for (uint32_t h : candidates) {
        if (h == callerHandle) {
            continue;
        }
        auto* co = b->FindControlObject(h);
        if (!co || co->deletedInEngine || !co->javaGlobalRef) {
            continue;
        }
        jobject jObj = static_cast<jobject>(co->javaGlobalRef);
        if (env->IsInstanceOf(jObj, actorCls) != JNI_TRUE) {
            continue;
        }
        const float dx = co->worldPos[0] - pos[0];
        const float dy = co->worldPos[1] - pos[1];
        const float dz = co->worldPos[2] - pos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq >= radiusSq) {
            continue;
        }
        const float dist = std::sqrt(distSq);

        // Caller Actor Java object (SRC: ChromeEngine2.c:89333 FUN_100a04b0(piVar2, 0x3a, piVar5[4]),
        //      JavaChromeEngine/Actor.java:137, JavaChromeGame/NewAI/Senses/HearingSense.java:10,
        //      JavaChromeGame/NewAI/AIController.java:1249: OnHearNoise(Actor Noisy, float fNoiseLevel, int nNoiseType))
        jobject callerActorRef = nullptr;
        if (auto* callerObj = b->FindObject(callerHandle); callerObj && callerObj->javaGlobalRef) {
            jobject cand = static_cast<jobject>(callerObj->javaGlobalRef);
            if (env->IsInstanceOf(cand, actorCls) == JNI_TRUE) {
                callerActorRef = cand;
            }
        }

        // Dispatch OnHearNoise on current state first, then on the Actor object itself
        auto tryDispatchOnHearNoise = [&](jobject target) -> bool {
            jclass cls = env->GetObjectClass(target);
            if (!cls) return false;
            jmethodID mid = env->GetMethodID(cls, "OnHearNoise", "(LActor;FI)V");
            if (mid) {
                env->CallVoidMethod(target, mid, callerActorRef, static_cast<jfloat>(dist), static_cast<jint>(noiseType));
                env->DeleteLocalRef(cls);
                return true;
            }
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            mid = env->GetMethodID(cls, "OnHearNoise", "(LVector;I)V");
            if (mid) {
                jobject vecObj = static_cast<jobject>(b->CreateJavaVector(pos[0], pos[1], pos[2]));
                env->CallVoidMethod(target, mid, vecObj, static_cast<jint>(noiseType));
                if (vecObj) env->DeleteLocalRef(vecObj);
                env->DeleteLocalRef(cls);
                return true;
            }
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            env->DeleteLocalRef(cls);
            return false;
        };

        bool dispatched = false;
        if (co->currentStateGlobalRef) {
            dispatched = tryDispatchOnHearNoise(static_cast<jobject>(co->currentStateGlobalRef));
        }
        if (!dispatched) {
            dispatched = tryDispatchOnHearNoise(jObj);
        }
        if (!dispatched) {
            b->InvokeHandler(h, "OnHearNoise");
        }
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException("Actor::MakeNoise->OnHearNoise");
        }
    }

    env->DeleteLocalRef(actorCls);
}

void JNICALL JniActorMakeNoise(JNIEnv* env, jobject thiz, jfloat radius, jint noiseType) {
    // SRC: ChromeEngine2.c:89295-89355, code.pak (Actor.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        float pos[3] = {0.0f, 0.0f, 0.0f};
        if (auto* co = b->FindControlObject(h)) {
            pos[0] = co->worldPos[0];
            pos[1] = co->worldPos[1];
            pos[2] = co->worldPos[2];
        }
        BroadcastNoiseInActiveModule(env, b, h, pos, radius, noiseType);
    }
}

void JNICALL JniActorMakeNoiseOnPosition(JNIEnv* env, jobject thiz, jobject vecObj, jfloat radius, jint noiseType) {
    // SRC: ChromeEngine2.c:89295-89355, code.pak (Actor.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        float pos[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(vecObj, pos);
        BroadcastNoiseInActiveModule(env, b, h, pos, radius, noiseType);
    }
}

// ============================================================================
// 4. Window (4 methods)
// SRC: code.pak (Window.class), JavaChromeEngine/MenuNew/UIWindow.java:1450-1488
// ============================================================================
void JNICALL JniWindowCallOnButton(JNIEnv*, jobject thiz, jobject btn) {
    // SRC: code.pak (Window.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnButton", "OnButton",
                                  "(LButton;)V", "()V",
                                  btn, false, 0);
    }
}

void JNICALL JniWindowCallOnButtonHighlight(JNIEnv*, jobject thiz, jobject btn) {
    // SRC: code.pak (Window.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnButtonHighlight", "OnButtonHighlight",
                                  "(LButton;)V", "()V",
                                  btn, false, 0);
    }
}

void JNICALL JniWindowCallOnButtonRB(JNIEnv*, jobject thiz, jobject btn) {
    // SRC: code.pak (Window.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnButtonRB", "OnButtonRB",
                                  "(LButton;)V", "()V",
                                  btn, false, 0);
    }
}

void JNICALL JniWindowCallOnButtonDoubleClick(JNIEnv*, jobject thiz, jobject btn) {
    // SRC: code.pak (Window.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnButtonDoubleClick", "OnButtonDoubleClick",
                                  "(LButton;)V", "()V",
                                  btn, false, 0);
    }
}

// ============================================================================
// 5. GameObject Core Singleplayer methods (RE-028 Section 4.2)
// ============================================================================
void JNICALL JniGameObjectInitObject(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:77947-77974 (FUN_1009fa30), JavaChromeEngine/GameObject.java:861-901
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (h != 0) {
            b->InitJavaObject(h);
        }
    }
}

void JNICALL JniGameObjectAcquireObjectModule(JNIEnv*, jobject thiz, jobject otherObj) {
    // SRC: JavaChromeEngine/GameObject.java:903-906 (this.AcquireObjectModule(sAcquiredObject)),
    //      ChromeEngine2.c:77886-77898 (FUN_1009f990 CGameObject::SetModule),
    //      ChromeEngine2.c:55284-55307 (FUN_10058bb0 CControlObject::SetLevel)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz && otherObj) {
        b->AcquireObjectModule(b->ReadThisIdFromJava(thiz), b->ReadThisIdFromJava(otherObj));
    }
}

void JNICALL JniGameObjectActivateOnModule(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:81340-81365 (FUN_100a4c30: CControlObject activates via +0x60 without joining CModule+0xdc)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (auto* co = b->FindControlObject(h)) {
            co->activeOnModule = true;
            b->SyncControlObjectCollision(*co);
            return;
        }
        if (auto* obj = b->FindObject(h)) {
            if (auto* mod = b->ResolveOwnerModule(obj)) {
                if (std::find(mod->childObjectIds.begin(), mod->childObjectIds.end(), h) == mod->childObjectIds.end()) {
                    mod->childObjectIds.push_back(h);
                    chrome::diag::RecordEvent(
                        "ModuleAct",
                        "ActivateOnModule h=" + std::to_string(h) + " class=" + obj->className +
                            " mod=" + mod->className);
                }
            }
        }
    }
}

void JNICALL JniGameObjectDeactivateOnModule(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:81421-81436 (FUN_100a4db0: CControlObject deactivates via +0x60; non-spatial leaves CModule+0xdc)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (auto* co = b->FindControlObject(h)) {
            co->activeOnModule = false;
            b->SyncControlObjectCollision(*co);
            if (auto* mod = b->ResolveOwnerModule(co)) {
                auto& ids = mod->childObjectIds;
                ids.erase(std::remove(ids.begin(), ids.end(), h), ids.end());
            }
            return;
        }
        if (auto* obj = b->FindObject(h)) {
            if (auto* mod = b->ResolveOwnerModule(obj)) {
                auto& ids = mod->childObjectIds;
                const size_t beforeSize = ids.size();
                ids.erase(std::remove(ids.begin(), ids.end(), h), ids.end());
                if (ids.size() != beforeSize) {
                    chrome::diag::RecordEvent(
                        "ModuleAct",
                        "DeactivateOnModule h=" + std::to_string(h) + " class=" + obj->className +
                            " mod=" + mod->className);
                }
            }
        }
    }
}

jboolean JNICALL JniGameObjectIsActiveOnModule(JNIEnv*, jobject thiz) {
    // SRC: code.pak (GameObject.class), ChromeEngine2.c:56386 (CControlObject+0x60)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (auto* co = b->FindControlObject(h)) {
            return co->activeOnModule ? JNI_TRUE : JNI_FALSE;
        }
        if (auto* obj = b->FindObject(h)) {
            if (auto* mod = b->ResolveOwnerModule(obj)) {
                return (std::find(mod->childObjectIds.begin(), mod->childObjectIds.end(), h) != mod->childObjectIds.end())
                           ? JNI_TRUE
                           : JNI_FALSE;
            }
        }
    }
    return JNI_FALSE;
}

jboolean JNICALL JniGameObjectIsCreatedDuringLoading(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:4281-4284, docs/re/RE-029-save-load-and-quicksave.md §4.3
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return obj->createdDuringLoading ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectSetPreCreateMode(JNIEnv*, jobject, jboolean mode) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->preCreateMode_ = (mode == JNI_TRUE);
    }
}

jboolean JNICALL JniGameObjectPreEvaluate(JNIEnv*, jobject) {
    // SRC: code.pak (GameObject.class)
    return JNI_TRUE;
}

jint JNICALL JniGameObjectGetHandlerID(JNIEnv* env, jobject, jstring nameStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && nameStr) {
        const std::string name = JStringToStd(env, nameStr);
        auto it = b->handlerNameToId_.find(name);
        if (it != b->handlerNameToId_.end()) {
            return it->second;
        }
        const int32_t id = b->nextHandlerId_++;
        b->handlerNameToId_[name] = id;
        b->handlerIdToName_[id] = name;
        return id;
    }
    return -1;
}

void JNICALL JniGameObjectCallHandlerById(JNIEnv*, jobject thiz, jint handlerId) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        auto it = b->handlerIdToName_.find(handlerId);
        if (it != b->handlerIdToName_.end()) {
            b->InvokeHandler(b->ReadThisIdFromJava(thiz), it->second.c_str());
        }
    }
}

void JNICALL JniGameObjectCallHandlerByName(JNIEnv* env, jobject thiz, jstring nameStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz && nameStr) {
        const std::string name = JStringToStd(env, nameStr);
        b->InvokeHandler(b->ReadThisIdFromJava(thiz), name.c_str());
    }
}

void JNICALL JniGameObjectCallHandlerWithParams(JNIEnv* env, jobject thiz, jstring nameStr, jobject paramsObj) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz && nameStr) {
        const std::string name = JStringToStd(env, nameStr);
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        b->InvokeUIWindowCallback(h, name.c_str(), name.c_str(), "(LHandlerParams;)V", "()V", paramsObj, false, 0);
    }
}

jint JNICALL JniGameObjectGetClassID(JNIEnv* env, jobject, jstring clsNameStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && clsNameStr) {
        const std::string name = JStringToStd(env, clsNameStr);
        auto it = b->classNameToId_.find(name);
        if (it != b->classNameToId_.end()) {
            return it->second;
        }
        const int32_t id = b->nextClassId_++;
        b->classNameToId_[name] = id;
        b->classIdToName_[id] = name;
        return id;
    }
    return 0;
}

jstring JNICALL JniGameObjectGetClassByGUID(JNIEnv* env, jobject, jint guid) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        auto it = b->classIdToName_.find(guid);
        if (it != b->classIdToName_.end()) {
            return env->NewStringUTF(it->second.c_str());
        }
    }
    return env ? env->NewStringUTF("") : nullptr;
}

jobjectArray JNICALL JniGameObjectGetClassesFromClass(JNIEnv* env, jobject, jstring baseClassNameStr) {
    // SRC: ChromeEngine2.c:93435-93535 (FUN_100c8810: iterates CScriptManager+0x224, collects strict subclasses via FUN_10097b80),
    //      JavaChromeGame/NewAI/AIController.java:365-402 (InitScenarios calls GetClassesFromClass("Scenario"))
    if (!env) return nullptr;
    jclass clsClass = env->FindClass("java/lang/Class");
    if (!clsClass) return nullptr;

    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !baseClassNameStr || b->RegisteredClasses().empty()) {
        jobjectArray emptyArr = env->NewObjectArray(0, clsClass, nullptr);
        env->DeleteLocalRef(clsClass);
        return emptyArr;
    }

    std::string baseName = JStringToStd(env, baseClassNameStr);
    std::replace(baseName.begin(), baseName.end(), '.', '/');
    jclass baseCls = env->FindClass(baseName.c_str());
    if (!baseCls || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        jobjectArray emptyArr = env->NewObjectArray(0, clsClass, nullptr);
        env->DeleteLocalRef(clsClass);
        return emptyArr;
    }

    // SRC: ChromeEngine2.c:93435-93535 (FUN_100c8810: iterates CScriptManager+0x224, collects strict subclasses via FUN_10097b80),
    //      JavaChromeGame/NewAI/AIController.java:396-422 (InitScenarios allocates new Scenario[Scenario._NUM_OF_SCENARIOS]
    //      immediately after GetClassesFromClass("Scenario"), requiring every returned subclass <clinit> to have run)
    jmethodID forNameMid = env->GetStaticMethodID(clsClass, "forName", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        forNameMid = nullptr;
    }

    std::vector<jclass> matched;
    for (const std::string& rawName : b->RegisteredClasses()) {
        std::string jniName = rawName;
        std::replace(jniName.begin(), jniName.end(), '.', '/');
        jclass candCls = env->FindClass(jniName.c_str());
        if (!candCls || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            continue;
        }
        if (!env->IsSameObject(candCls, baseCls) && env->IsAssignableFrom(candCls, baseCls) == JNI_TRUE) {
            // Ensure static initializers (<clinit>) run on returned subclasses (matches JDK 1.3 FindClass / CScriptManager)
            if (forNameMid) {
                std::string javaName = rawName;
                std::replace(javaName.begin(), javaName.end(), '/', '.');
                jstring jClassName = env->NewStringUTF(javaName.c_str());
                if (jClassName) {
                    jobject initCls = env->CallStaticObjectMethod(clsClass, forNameMid, jClassName);
                    env->DeleteLocalRef(jClassName);
                    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                    if (initCls) env->DeleteLocalRef(initCls);
                }
            }
            matched.push_back(candCls);
        } else {
            env->DeleteLocalRef(candCls);
        }
    }

    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(matched.size()), clsClass, nullptr);
    for (size_t i = 0; i < matched.size(); ++i) {
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), matched[i]);
        env->DeleteLocalRef(matched[i]);
    }
    env->DeleteLocalRef(baseCls);
    env->DeleteLocalRef(clsClass);
    return arr;
}

jboolean JNICALL JniGameObjectIsAssignable(JNIEnv* env, jobject thiz, jstring clsNameStr) {
    // SRC: code.pak (GameObject.class)
    if (!env || !thiz || !clsNameStr) return JNI_FALSE;
    std::string jniName = JStringToStd(env, clsNameStr);
    std::replace(jniName.begin(), jniName.end(), '.', '/');
    jclass targetCls = env->FindClass(jniName.c_str());
    if (!targetCls || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return JNI_FALSE;
    }
    const jboolean ok = env->IsInstanceOf(thiz, targetCls);
    env->DeleteLocalRef(targetCls);
    return ok;
}

jobject JNICALL JniGameObjectCreateObjectById(JNIEnv*, jobject thiz, jint classId) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        auto it = b->classIdToName_.find(classId);
        if (it != b->classIdToName_.end()) {
            std::string err;
            const uint32_t callerH = thiz ? b->ReadThisIdFromJava(thiz) : 0;
            const uint32_t h = b->CreateJavaObject(it->second, true, callerH, err);
            return static_cast<jobject>(b->GetJavaObjectRef(h));
        }
    }
    return nullptr;
}

jint JNICALL JniGameObjectGetUniqueID(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:889-896, docs/re/RE-029-save-load-and-quicksave.md §4.3
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return static_cast<jint>(obj->uniqueId);
        }
    }
    return -1;
}

jint JNICALL JniGameObjectSetUniqueID(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:889-896, docs/re/RE-029-save-load-and-quicksave.md §4.3
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            if (auto* mod = b->ResolveOwnerModule(obj)) {
                if (obj->uniqueId >= 0) {
                    if (auto it = mod->mapObjectIdToHandle.find(obj->uniqueId);
                        it != mod->mapObjectIdToHandle.end() && it->second == handle) {
                        mod->mapObjectIdToHandle.erase(it);
                    }
                }
                const int32_t newId = mod->nextObjectId++;
                obj->uniqueId = newId;
                mod->mapObjectIdToHandle[newId] = handle;
                return static_cast<jint>(newId);
            }
            const int32_t newId = b->nextUniqueObjectId_++;
            obj->uniqueId = newId;
            return static_cast<jint>(newId);
        }
    }
    return -1;
}

jboolean JNICALL JniGameObjectDoesFileExist(JNIEnv* env, jobject, jstring pathStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && pathStr) {
        const std::filesystem::path resolved = b->ResolveGamePath(JStringToStd(env, pathStr));
        std::error_code ec;
        return std::filesystem::exists(resolved, ec) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

jint JNICALL JniGameObjectFileCRC32(JNIEnv* env, jobject, jstring pathStr, jint offset, jint length) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && pathStr) {
        const std::filesystem::path resolved = b->ResolveGamePath(JStringToStd(env, pathStr));
        std::ifstream f(resolved, std::ios::binary);
        if (!f.is_open()) return 0;
        if (offset > 0) f.seekg(offset, std::ios::beg);
        uint32_t crc = 0xFFFFFFFFu;
        char buf[4096];
        int32_t remaining = (length > 0) ? length : INT32_MAX;
        while (remaining > 0 && f.good()) {
            const std::streamsize toRead = std::min<int32_t>(remaining, static_cast<int32_t>(sizeof(buf)));
            f.read(buf, toRead);
            const std::streamsize got = f.gcount();
            if (got <= 0) break;
            for (std::streamsize i = 0; i < got; ++i) {
                crc ^= static_cast<uint8_t>(buf[i]);
                for (int bit = 0; bit < 8; ++bit) {
                    crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
                }
            }
            if (length > 0) remaining -= static_cast<int32_t>(got);
        }
        return static_cast<jint>(~crc);
    }
    return 0;
}

// Rodrigues rotation formula: v_rot = v*cos(a) + (k x v)*sin(a) + k*(k . v)*(1 - cos(a))
// SRC: code.pak (GameObject.class)
void RotateVectorRodrigues(const float v[3], float angleRad, const float axis[3], float out[3]) {
    const float len = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (len < 1e-6f) {
        out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
        return;
    }
    const float kx = axis[0] / len;
    const float ky = axis[1] / len;
    const float kz = axis[2] / len;
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    const float dot = kx * v[0] + ky * v[1] + kz * v[2];
    const float cx = ky * v[2] - kz * v[1];
    const float cy = kz * v[0] - kx * v[2];
    const float cz = kx * v[1] - ky * v[0];
    out[0] = v[0] * c + cx * s + kx * dot * (1.0f - c);
    out[1] = v[1] * c + cy * s + ky * dot * (1.0f - c);
    out[2] = v[2] * c + cz * s + kz * dot * (1.0f - c);
}

jobject JNICALL JniGameObjectRotateVectorRet(JNIEnv*, jobject, jobject vObj, jfloat angle, jobject axisObj) {
    // SRC: ChromeEngine2.c:57087-57116 (FUN_1005bbe0: angle in degrees),
    //      JavaChromeGame/AI/AIAttacker.java:2316, JavaChromeGame/Vehicles/PhysicsVehicle.java:988,1261-1266
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        float axis[3] = {0.0f, 1.0f, 0.0f};
        float out[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(vObj, v);
        b->ReadJavaVector(axisObj, axis);
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        RotateVectorRodrigues(v, angle * kDegToRad, axis, out);
        return static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2]));
    }
    return nullptr;
}

void JNICALL JniGameObjectRotateVectorOut(JNIEnv*, jobject, jobject vObj, jfloat angle, jobject axisObj, jobject outObj) {
    // SRC: ChromeEngine2.c:57087-57116 (FUN_1005bbe0: angle in degrees),
    //      JavaChromeGame/AI/AIAttacker.java:2316, JavaChromeGame/Vehicles/PhysicsVehicle.java:988,1261-1266
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        float axis[3] = {0.0f, 1.0f, 0.0f};
        float out[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(vObj, v);
        b->ReadJavaVector(axisObj, axis);
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        RotateVectorRodrigues(v, angle * kDegToRad, axis, out);
        b->WriteJavaVector(outObj, out);
    }
}

jint JNICALL JniGameObjectMaterialLoad(JNIEnv* env, jobject, jstring jpath) {
    // SRC: ChromeEngine2.c:292472-292540 (FUN_10225780: CMaterialManager::Load)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? static_cast<jint>(b->MaterialLoad(detail::JStringToStdString(env, jpath))) : -1;
}

jint JNICALL JniGameObjectMaterialGetID(JNIEnv* env, jobject, jstring jname) {
    // SRC: ChromeEngine2.c:292630-292680 (FUN_10225990: CMaterialManager::GetID)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? static_cast<jint>(b->MaterialGetID(detail::JStringToStdString(env, jname))) : -1;
}

void JNICALL JniGameObjectMaterialFree(JNIEnv*, jobject, jint matId) {
    // SRC: ChromeEngine2.c:292550-292615 (FUN_102258a0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->MaterialFree(matId);
}

void JNICALL JniGameObjectMaterialFreeAll(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->MaterialFreeAll();
}

void JNICALL JniGameObjectSetObjectsVisibilityRange(JNIEnv*, jobject thiz, jfloat blend, jfloat fade) {
    // SRC: ChromeEngine2.c:63326-63335 (FUN_100807c0), 60416-60417 (0x461c4000 = 10000.0f)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        RuntimeModule* mod = b->FindModule(b->ActiveModuleHandle());
        if (!mod && thiz) {
            if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
                mod = b->ResolveOwnerModule(obj);
            }
        }
        if (mod) {
            mod->objectsVisRangeBlend = blend;
            mod->objectsVisRangeFade = fade;
        }
    }
}

jobject JNICALL JniGameObjectPointToScreen(JNIEnv*, jobject, jobject camObj, jobject worldPtObj) {
    // SRC: code.pak (GameObject.class), ChromeEngine2.c:65180 (CCamera RH Y-up),
    //      JavaChromeEngine/Camera.java:121 (screen point is (x,y,0)),
    //      JavaChromeGame/HUD/HUDBinocularsExtended.java:146-149,593-638 (PositionActive expects fZ == 0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float pt[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(worldPtObj, pt);
        auto* cam = camObj ? b->FindCamera(b->ReadThisIdFromJava(camObj)) : nullptr;
        if (!cam) {
            return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
        }
        const float dx = pt[0] - cam->pos[0];
        const float dy = pt[1] - cam->pos[1];
        const float dz = pt[2] - cam->pos[2];
        const float vx = dx * cam->right[0] + dy * cam->right[1] + dz * cam->right[2];
        const float vy = dx * cam->up[0] + dy * cam->up[1] + dz * cam->up[2];
        const float vz = -(dx * cam->forward[0] + dy * cam->forward[1] + dz * cam->forward[2]);
        if (vz <= 0.001f) {
            return static_cast<jobject>(b->CreateJavaVector(-1.0f, -1.0f, 0.0f));
        }
        const float w = static_cast<float>(std::max(1, b->GameState().screenWidth));
        const float h = static_cast<float>(std::max(1, b->GameState().screenHeight));
        // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), 65317-65339 (FUN_1009056a -> FUN_1009068f perspective FUN_102174e0),
        //      JavaChromeGame/CameraPlayer.java:2585-2590 (SetZoomDo already scales fovDeg via SetFOV before SetFarZoom;
        //      perspective projection does NOT divide tanHalf by farZoom +0x414, which is ortho/LOD only)
        // Project into 4:3 virtual UI space matching the centered 4:3 HUD rect on Hor+ 3D viewports
        constexpr float kUiReferenceAspect = 4.0f / 3.0f;
        const float fovRad = std::clamp(cam->fovDeg, 0.1f, 175.0f) * (3.14159265f / 180.0f);
        const float tanHalf = 0.75f * std::tan(fovRad * 0.5f);
        const float f = 1.0f / std::max(1e-6f, tanHalf);
        const float ndcX = (vx * (f / kUiReferenceAspect)) / vz;
        const float ndcY = (vy * f) / vz;
        const float sx = (ndcX * 0.5f + 0.5f) * w;
        const float sy = (0.5f - ndcY * 0.5f) * h;
        // Return z = 0.0f (screen-space 2D vector); non-zero depth contaminates HUDBinocularsExtended.m_vCurrWatchPoint.fZ
        // and causes horizontal oscillation in PositionActive(null) when returning to screen center.
        return static_cast<jobject>(b->CreateJavaVector(sx, sy, 0.0f));
    }
    return nullptr;
}

jobject JNICALL JniGameObjectGetOnScreenPoint(JNIEnv*, jobject, jobject camObj, jint sx, jint sy) {
    // SRC: code.pak (GameObject.class), ChromeEngine2.c:65180 (CCamera RH Y-up), 476956-476969 (FUN_102a3220)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        auto* cam = camObj ? b->FindCamera(b->ReadThisIdFromJava(camObj)) : nullptr;
        if (!cam) {
            return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, -1.0f));
        }
        const float w = static_cast<float>(std::max(1, b->GameState().screenWidth));
        const float h = static_cast<float>(std::max(1, b->GameState().screenHeight));
        // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), 65317-65339 (FUN_1009056a -> FUN_1009068f perspective FUN_102174e0),
        //      JavaChromeGame/CameraPlayer.java:2585-2590 (SetZoomDo already scales fovDeg; perspective does NOT apply farZoom)
        // Unproject from 4:3 virtual UI space matching the centered 4:3 HUD rect on Hor+ 3D viewports
        constexpr float kUiReferenceAspect = 4.0f / 3.0f;
        const float fovRad = std::clamp(cam->fovDeg, 0.1f, 175.0f) * (3.14159265f / 180.0f);
        const float tanHalf = 0.75f * std::tan(fovRad * 0.5f);
        const float ndcX = (static_cast<float>(sx) / w) * 2.0f - 1.0f;
        const float ndcY = 1.0f - (static_cast<float>(sy) / h) * 2.0f;
        const float rx = ndcX * tanHalf * kUiReferenceAspect;
        const float ry = ndcY * tanHalf;
        float dir[3] = {
            cam->right[0] * rx + cam->up[0] * ry - cam->forward[0],
            cam->right[1] * rx + cam->up[1] * ry - cam->forward[1],
            cam->right[2] * rx + cam->up[2] * ry - cam->forward[2]
        };
        const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (len > 1e-6f) {
            dir[0] /= len; dir[1] /= len; dir[2] /= len;
        }
        return static_cast<jobject>(b->CreateJavaVector(dir[0], dir[1], dir[2]));
    }
    return nullptr;
}

jobject JNICALL JniGameObjectGetObjectInExtentsOfClass(JNIEnv* env, jobject thiz, jobject minObj, jobject maxObj, jint classId) {
    // SRC: ChromeEngine2.dll:0x100B94E0-0x100B96EE (GetObjectInExtentsOfClass normalizes min/max corners & queries FUN_100096f0),
    //      ChromeEngine2.dll:0x100096F0-0x1000981A (3D world AABB overlap via FUN_100585b0 CControlObject::GetWorldAABB),
    //      JavaChromeEngine/GameObject.java:1563, JavaChromeGame/Player/Player.java:6942-7001
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float mn[3] = {0.0f, 0.0f, 0.0f};
        float mx[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(minObj, mn);
        b->ReadJavaVector(maxObj, mx);
        for (int k = 0; k < 3; ++k) {
            if (mn[k] > mx[k]) std::swap(mn[k], mx[k]);
        }
        // SRC: ChromeEngine2.dll:0x100B9508-0x100B9511 (resolves owner module via this->vtable+0x30 GetModule)
        RuntimeModule* mod = nullptr;
        if (thiz) {
            if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
                mod = b->ResolveOwnerModule(obj);
            }
        }
        if (!mod) {
            mod = b->FindModule(b->ActiveModuleHandle());
        }
        if (!mod) return nullptr;

        jclass targetCls = nullptr;
        auto it = b->classIdToName_.find(classId);
        if (it != b->classIdToName_.end()) {
            std::string jniName = it->second;
            std::replace(jniName.begin(), jniName.end(), '.', '/');
            targetCls = env->FindClass(jniName.c_str());
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        }
        if (classId != 0 && !targetCls) {
            return nullptr;
        }

        jobject found = nullptr;
        for (uint32_t h : mod->controlObjectIds) {
            auto* co = b->FindControlObject(h);
            if (!co || co->deletedInEngine || !co->activeOnModule || !co->javaGlobalRef) continue;
            float oMin[3]{}, oMax[3]{};
            b->ComputeControlObjectWorldAabb(*co, oMin, oMax);
            if (oMax[0] < mn[0] || oMax[1] < mn[1] || oMax[2] < mn[2] ||
                oMin[0] > mx[0] || oMin[1] > mx[1] || oMin[2] > mx[2]) {
                continue;
            }
            jobject jObj = static_cast<jobject>(co->javaGlobalRef);
            if (!targetCls || env->IsInstanceOf(jObj, targetCls) == JNI_TRUE) {
                found = jObj;
                break;
            }
        }
        if (targetCls) env->DeleteLocalRef(targetCls);
        return found;
    }
    return nullptr;
}

void JNICALL JniGameObjectMakeNoise(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jint noiseType) {
    // SRC: ChromeEngine2.c:89295-89355, code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(posObj, pos);
        const uint32_t callerH = thiz ? b->ReadThisIdFromJava(thiz) : 0;
        BroadcastNoiseInActiveModule(env, b, callerH, pos, radius, noiseType);
    }
}

void JNICALL JniGameObjectCallEnterHotSpot(JNIEnv*, jobject, jobject actorObj, jobject hotSpotObj) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && actorObj) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(actorObj),
                                  "OnEnterHotSpot", "OnEnterHotSpot",
                                  "(LHotSpot;)V", "()V",
                                  hotSpotObj, false, 0);
    }
}

void JNICALL JniGameObjectCallLeaveHotSpot(JNIEnv*, jobject, jobject actorObj, jobject hotSpotObj) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && actorObj) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(actorObj),
                                  "OnLeaveHotSpot", "OnLeaveHotSpot",
                                  "(LHotSpot;)V", "()V",
                                  hotSpotObj, false, 0);
    }
}

jboolean JNICALL JniGameObjectIsPlaceMoveable(JNIEnv*, jobject thiz, jobject posObj) {
    // SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860), JavaChromeEngine/GameObject.java:1838-1848
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && posObj) {
        const uint32_t objH = thiz ? b->ReadThisIdFromJava(thiz) : 0u;
        auto* co = b->FindControlObject(objH);
        auto* mod = co ? b->ResolveOwnerModule(co) : b->FindModule(b->ActiveModuleHandle());
        if (mod) {
            float pos[3] = {0.0f, 0.0f, 0.0f};
            b->ReadJavaVector(posObj, pos);
            if (mod->pathMap.IsValid()) {
                const int32_t stampSize = co ? co->stampSize : 1;
                return mod->pathMap.IsPlaceMoveable(pos[0], pos[2], stampSize) ? JNI_TRUE : JNI_FALSE;
            }
            if (mod->terrainSampler.IsValid()) {
                if (pos[0] < 0.0f || pos[2] < 0.0f ||
                    pos[0] > mod->terrainSampler.size_x || pos[2] > mod->terrainSampler.size_z) {
                    return JNI_FALSE;
                }
            }
        }
    }
    return JNI_TRUE;
}

jboolean JNICALL JniGameObjectIsPlaceMoveableFlags(JNIEnv*, jobject thiz, jobject posObj, jint stampSizeOverride) {
    // SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860), JavaChromeEngine/GameObject.java:1838-1848
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && posObj) {
        const uint32_t objH = thiz ? b->ReadThisIdFromJava(thiz) : 0u;
        auto* co = b->FindControlObject(objH);
        auto* mod = co ? b->ResolveOwnerModule(co) : b->FindModule(b->ActiveModuleHandle());
        if (mod) {
            float pos[3] = {0.0f, 0.0f, 0.0f};
            b->ReadJavaVector(posObj, pos);
            if (mod->pathMap.IsValid()) {
                const int32_t sz = (stampSizeOverride > 0) ? stampSizeOverride : (co ? co->stampSize : 1);
                return mod->pathMap.IsPlaceMoveable(pos[0], pos[2], sz) ? JNI_TRUE : JNI_FALSE;
            }
            if (mod->terrainSampler.IsValid()) {
                if (pos[0] < 0.0f || pos[2] < 0.0f ||
                    pos[0] > mod->terrainSampler.size_x || pos[2] > mod->terrainSampler.size_z) {
                    return JNI_FALSE;
                }
            }
        }
    }
    return JNI_TRUE;
}

jobjectArray JNICALL JniGameObjectFindPath(JNIEnv* env, jobject thiz, jobject startObj, jobject endObj) {
    // SRC: ChromeEngine2.c:122051-122510 (CPathFinder::FindPath), JavaChromeEngine/GameObject.java:1850-1853
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && env) {
        jclass vecCls = env->FindClass("Vector");
        if (!vecCls) return nullptr;
        float s[3] = {0.0f, 0.0f, 0.0f};
        float e[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(startObj, s);
        b->ReadJavaVector(endObj, e);

        const uint32_t objH = thiz ? b->ReadThisIdFromJava(thiz) : 0u;
        auto* co = b->FindControlObject(objH);
        auto* mod = co ? b->ResolveOwnerModule(co) : b->FindModule(b->ActiveModuleHandle());

        if (mod && mod->pathMap.IsValid()) {
            const int32_t stampSize = co ? co->stampSize : 1;
            const bool clearOwn = (co != nullptr && co->pathStampPlaced);
            std::vector<chrome::nav::PathPointXZ> pts;
            if (!mod->pathMap.FindPath(s[0], s[2], e[0], e[2], stampSize, pts, clearOwn)) {
                env->DeleteLocalRef(vecCls);
                return nullptr;
            }
            jobjectArray arr = env->NewObjectArray(static_cast<jsize>(pts.size()), vecCls, nullptr);
            for (size_t i = 0; i < pts.size(); ++i) {
                float y = s[1];
                if (mod->terrainSampler.IsValid()) {
                    y = mod->terrainSampler.SampleHeight(pts[i].x, pts[i].z);
                }
                jobject v = static_cast<jobject>(b->CreateJavaVector(pts[i].x, y, pts[i].z));
                env->SetObjectArrayElement(arr, static_cast<jsize>(i), v);
                if (v) env->DeleteLocalRef(v);
            }
            env->DeleteLocalRef(vecCls);
            return arr;
        }

        // Fallback when no .pfm pathmap is loaded on the module
        jobjectArray arr = env->NewObjectArray(2, vecCls, nullptr);
        jobject vs = static_cast<jobject>(b->CreateJavaVector(s[0], s[1], s[2]));
        jobject ve = static_cast<jobject>(b->CreateJavaVector(e[0], e[1], e[2]));
        env->SetObjectArrayElement(arr, 0, vs);
        env->SetObjectArrayElement(arr, 1, ve);
        if (vs) env->DeleteLocalRef(vs);
        if (ve) env->DeleteLocalRef(ve);
        env->DeleteLocalRef(vecCls);
        return arr;
    }
    return nullptr;
}

// ============================================================================
// Video / Controller Settings (ChromeEngine2.c:244821 FUN_101d6ba0)
// ============================================================================
struct ResolutionEntry {
    int32_t w;
    int32_t h;
};
// SRC: JavaChromeGame/Menu/ChromeVideoMenu.java:351-358 (IsModeAvailable: 800x600..1600x1200),
//      ChromeEngine2.c:244350-244384 (FUN_101d6430 EnumResolution)
constexpr std::array<ResolutionEntry, 9> kStandardResolutions = {{
    {800, 600},
    {1024, 768},
    {1152, 864},
    {1280, 720},
    {1280, 960},
    {1280, 1024},
    {1600, 900},
    {1600, 1200},
    {1920, 1080},
}};

// SRC: JavaChromeEngine/Enums/EFilteringModes.java:8-13, ChromeEngine2.c:244185-244207 (CVideoSettings Filtering)
chrome::script::FilteringMode JavaFilteringToScript(int32_t javaMode) {
    switch (javaMode) {
        case 0x01: return chrome::script::FilteringMode::NoFiltering;
        case 0x02: return chrome::script::FilteringMode::BilinearNoMipmaps;
        case 0x80: return chrome::script::FilteringMode::Bilinear;
        case 0x81: return chrome::script::FilteringMode::Trilinear;
        case 0x82: return chrome::script::FilteringMode::Anisotropic;
        case 0x83: return chrome::script::FilteringMode::AnisotropicTrilinear;
        default:   return chrome::script::FilteringMode::Trilinear;
    }
}

jstring JNICALL JniGameObjectEnumResolution(JNIEnv* env, jobject, jint index, jint) {
    // SRC: ChromeEngine2.c:244865-244885 (EnumResolution),
    //      JavaChromeGame/Menu/ChromeVideoMenu.java:328-333 (sentinel is empty string "", never null)
    if (index < 0 || static_cast<size_t>(index) >= kStandardResolutions.size()) {
        return env->NewStringUTF("");
    }
    const auto& r = kStandardResolutions[static_cast<size_t>(index)];
    const std::string s = std::to_string(r.w) + "x" + std::to_string(r.h);
    return env->NewStringUTF(s.c_str());
}

jboolean JNICALL JniGameObjectIsResolutionPresent(JNIEnv*, jobject, jint w, jint h, jint) {
    // SRC: ChromeEngine2.c:244821 (FUN_101d6ba0)
    for (const auto& r : kStandardResolutions) {
        if (r.w == w && r.h == h) return JNI_TRUE;
    }
    return (w >= 640 && h >= 480) ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniGameObjectIs16bppPresent(JNIEnv*, jobject) { return JNI_TRUE; }
jboolean JNICALL JniGameObjectIs24bppPresent(JNIEnv*, jobject) { return JNI_TRUE; }

jboolean JNICALL JniGameObjectGetFullscreen(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:244821 (FUN_101d6ba0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().windowed ? JNI_FALSE : JNI_TRUE;
    }
    return JNI_FALSE;
}
void JNICALL JniGameObjectSetFullscreen(JNIEnv*, jobject, jboolean fs) {
    // SRC: ChromeEngine2.c:244821 (FUN_101d6ba0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().windowed = (fs != JNI_TRUE);
    }
}

jint JNICALL JniGameObjectGetBPP(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) return b->GameState().screenBpp;
    return 32;
}
void JNICALL JniGameObjectSetBPP(JNIEnv*, jobject, jint bpp) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->MutableGameState().screenBpp = bpp;
}

jint JNICALL JniGameObjectGetResolutionMode(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:244480-244501 (FUN_101d6590: matches active WxH in resolution table)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        for (size_t i = 0; i < kStandardResolutions.size(); ++i) {
            if (kStandardResolutions[i].w == b->GameState().screenWidth &&
                kStandardResolutions[i].h == b->GameState().screenHeight) {
                return static_cast<jint>(i);
            }
        }
    }
    return 1;
}
void JNICALL JniGameObjectSetResolutionMode(JNIEnv*, jobject, jint index, jint) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (index >= 0 && static_cast<size_t>(index) < kStandardResolutions.size()) {
            b->MutableGameState().screenWidth = kStandardResolutions[static_cast<size_t>(index)].w;
            b->MutableGameState().screenHeight = kStandardResolutions[static_cast<size_t>(index)].h;
        }
    }
}
void JNICALL JniGameObjectSetResolution(JNIEnv*, jobject, jint w, jint h) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && w > 0 && h > 0) {
        b->MutableGameState().screenWidth = w;
        b->MutableGameState().screenHeight = h;
    }
}

jint JNICALL JniGameObjectGetGamma(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:244156-244163 (Gamma), JavaChromeGame/Menu/ChromeVideoMenu.java:90 (range 0..10)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoGamma_ : 5;
}
void JNICALL JniGameObjectSetGamma(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoGamma_ = v;
}
jint JNICALL JniGameObjectGetShadows(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoShadows_ : 1;
}
void JNICALL JniGameObjectSetShadows(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoShadows_ = v;
}
jint JNICALL JniGameObjectGetTextureQuality(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/Enums/ETextureQuality.java:11 (NORMAL = 4)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoTextureQuality_ : 4;
}
void JNICALL JniGameObjectSetTextureQuality(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoTextureQuality_ = v;
}
jint JNICALL JniGameObjectGetTextureBPP(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoTextureBpp_ : 32;
}
void JNICALL JniGameObjectSetTextureBPP(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoTextureBpp_ = v;
}
jint JNICALL JniGameObjectGetTextureFiltering(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/Enums/EFilteringModes.java:11 (TRILINEAR = 0x81)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoTextureFiltering_ : 0x81;
}
void JNICALL JniGameObjectSetTextureFiltering(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoTextureFiltering_ = v;
}
jint JNICALL JniGameObjectGetMaterialQuality(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoMaterialQuality_ : 3;
}
void JNICALL JniGameObjectSetMaterialQuality(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoMaterialQuality_ = v;
}
jint JNICALL JniGameObjectGetFXQuality(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->videoFxQuality_ : 1;
}
void JNICALL JniGameObjectSetFXQuality(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoFxQuality_ = v;
}
jboolean JNICALL JniGameObjectGetLightmapEnable(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return (b && b->videoLightmapEnable_) ? JNI_TRUE : JNI_FALSE;
}
void JNICALL JniGameObjectSetLightmapEnable(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->videoLightmapEnable_ = (v == JNI_TRUE);
}

void JNICALL JniGameObjectApplyVideoSettings(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:244821 (FUN_101d6ba0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (b->Callbacks().onSetScreenParams) {
            b->Callbacks().onSetScreenParams(b->GameState().screenWidth,
                                             b->GameState().screenHeight,
                                             b->GameState().screenBpp,
                                             b->GameState().windowed);
        }
    }
}

void JNICALL JniGameObjectSaveVideoSettings(JNIEnv* env, jobject, jstring pathStr) {
    // SRC: ChromeEngine2.c:6071 (s_data/VideoSettings.scr_102f68d4), 246000-246050 (SaveVideoSettings),
    //      JavaChromeGame/Menu/ChromeVideoMenu.java:187 (calls SaveVideoSettings("") for default path)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        chrome::script::RuntimeVideoSettings vs{};
        vs.width = b->GameState().screenWidth;
        vs.height = b->GameState().screenHeight;
        vs.bpp = b->GameState().screenBpp;
        vs.fullscreen = !b->GameState().windowed;
        vs.gamma = b->videoGamma_;
        vs.shadows = static_cast<chrome::script::ShadowMode>(b->videoShadows_);
        vs.textureQuality = static_cast<chrome::script::TextureQuality>(b->videoTextureQuality_);
        vs.texBpp = b->videoTextureBpp_;
        vs.filtering = JavaFilteringToScript(b->videoTextureFiltering_);
        vs.materialQuality = b->videoMaterialQuality_;
        vs.fxQuality = b->videoFxQuality_;
        vs.lightmaps = b->videoLightmapEnable_;
        std::string relPath = pathStr ? JStringToStd(env, pathStr) : std::string{};
        if (relPath.empty()) {
            relPath = "Data/VideoSettings.scr";
        }
        std::string err;
        chrome::script::SaveVideoSettings(b->ResolveGamePath(relPath), vs, err);
    }
}

void JNICALL JniGameObjectSaveControllerSettings(JNIEnv* env, jobject, jstring pathStr) {
    // SRC: ChromeEngine2.c:242420 (FUN_101d40a0)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && pathStr) {
        chrome::script::RuntimeControlSettings cs{};
        cs.mouse_sensitivity = b->GetControllerMouseSensitivity();
        std::string err;
        chrome::script::SaveControlSettings(b->ResolveGamePath(JStringToStd(env, pathStr)), cs, err);
    }
}

void JNICALL JniGameObjectEnableGameRendering(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->gameRenderingEnabled_ = (v == JNI_TRUE);
}
jboolean JNICALL JniGameObjectIsGameRenderingEnabled(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return (!b || b->gameRenderingEnabled_) ? JNI_TRUE : JNI_FALSE;
}
void JNICALL JniGameObjectIndependentLevelRendering(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->independentLevelRendering_ = (v == JNI_TRUE);
}
jboolean JNICALL JniGameObjectGetIndependentLevelRendering(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return (b && b->independentLevelRendering_) ? JNI_TRUE : JNI_FALSE;
}

// ============================================================================
// Time / Logs / Registry (ChromeEngine2.c:236815 FUN_101cbf20, 14450 FUN_100089e0)
// ============================================================================
jfloat JNICALL JniGameObjectGetCPUTime(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:236815 (FUN_101cbf20)
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->GetAbsoluteTime() : 0.0f;
}
jfloat JNICALL JniGameObjectGetVideoTime(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->GameState().lastRenderTime : 0.0f;
}
jfloat JNICALL JniGameObjectGetMemTime(JNIEnv*, jobject) { return 0.0f; }
jfloat JNICALL JniGameObjectGetTimeToCompense(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->GameState().gameTimer.timeToCompense : 0.0f;
}
jfloat JNICALL JniGameObjectGetLastTimeToCompense(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? b->lastTimeToCompense_ : 0.0f;
}
void JNICALL JniGameObjectStartCompensingTime(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->compensingTime_ = true;
}
void JNICALL JniGameObjectStopCompensingTime(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->compensingTime_ = false;
        b->lastTimeToCompense_ = b->GameState().gameTimer.timeToCompense;
    }
}
jboolean JNICALL JniGameObjectIsCompensingTime(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return (b && b->compensingTime_) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniGameObjectLogFile(JNIEnv* env, jobject, jstring fileStr, jstring msgStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const std::string tag = fileStr ? JStringToStd(env, fileStr) : "LOG";
        const std::string msg = msgStr ? JStringToStd(env, msgStr) : "";
        b->HandleJavaLog(tag.c_str(), msg);
    }
}

void JNICALL JniGameObjectPerformConsoleCommand(JNIEnv* env, jobject, jstring cmdStr) {
    // SRC: code.pak (GameObject.class)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && cmdStr) {
        b->HandleJavaLog("CONSOLE", JStringToStd(env, cmdStr));
    }
}

jstring JNICALL JniGameObjectRegKeyReadString(JNIEnv* env, jobject, jstring, jstring) {
    // SRC: ChromeEngine2.c:14450 (FUN_100089e0)
    return env ? env->NewStringUTF("") : nullptr;
}

// RE-032: Dynamic lights, grass & water GameObject natives
// SRC: JavaChromeEngine/GameObject.java:2881, 3138, 3200-3235, 3755, ChromeEngine2.c:39145-40160
RuntimeModule* ResolveModuleForTakeoverCaller(RuntimeJniBridge* b, jobject thiz) {
    if (!b) return nullptr;
    if (thiz != nullptr) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            if (auto* mod = b->ResolveOwnerModule(obj)) return mod;
        }
    }
    return b->FindModule(b->ActiveModuleHandle());
}

void JNICALL JniGameObjectSetDefaultLight(JNIEnv*, jobject thiz, jobject posVec, jobject colVec, jboolean isDir) {
    // SRC: ChromeEngine2.c:40033-40160 (FUN_1003bf40), JavaChromeEngine/GameObject.java:3200-3214
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForTakeoverCaller(b, thiz);
    if (!b || !mod) return;
    float p[3] = {0.0f, -1.0f, 0.0f};
    float c[3] = {1.0f, 1.0f, 1.0f};
    if (posVec) b->ReadJavaVector(posVec, p);
    if (colVec) b->ReadJavaVector(colVec, c);
    mod->lightManager.SetDefaultLight(p, c, isDir == JNI_TRUE);
}

jint JNICALL JniGameObjectAddLight(JNIEnv*, jobject thiz, jobject posVec, jobject colVec, jboolean isDir) {
    // SRC: ChromeEngine2.c:39200-39340 (FUN_1003b120/170), JavaChromeEngine/GameObject.java:3215-3225
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForTakeoverCaller(b, thiz);
    if (!b || !mod) return -1;
    float p[3] = {0.0f, 0.0f, 0.0f};
    float c[3] = {1.0f, 1.0f, 1.0f};
    if (posVec) b->ReadJavaVector(posVec, p);
    if (colVec) b->ReadJavaVector(colVec, c);
    return mod->lightManager.AddLight(p, c, isDir == JNI_TRUE);
}

void JNICALL JniGameObjectRemoveLight(JNIEnv*, jobject thiz, jint id) {
    // SRC: ChromeEngine2.c:39310 (CLightManager::RemoveLight), JavaChromeEngine/GameObject.java:3228
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForTakeoverCaller(b, thiz)) {
        mod->lightManager.RemoveLight(id);
    }
}

jint JNICALL JniGameObjectGetFacesGrass(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:2881
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForTakeoverCaller(b, thiz)) {
        return mod->grassSystem.GetFacesGrass();
    }
    return 0;
}

void JNICALL JniGameObjectSetRenderGrass(JNIEnv*, jobject thiz, jboolean en) {
    // SRC: JavaChromeEngine/GameObject.java:3138
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForTakeoverCaller(b, thiz)) {
        mod->grassSystem.SetRenderGrass(en == JNI_TRUE);
    }
}

void JNICALL JniGameObjectEnableWater(JNIEnv*, jobject thiz, jboolean en) {
    // SRC: JavaChromeEngine/GameObject.java:3755
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForTakeoverCaller(b, thiz)) {
        mod->waterSystem.EnableWater(en == JNI_TRUE);
    }
}

} // namespace

// ============================================================================
// Sprite AVI playback backed by RuntimeVideoPlayer (RE-021 / RE-028 Section 4.2)
// SRC: JavaChromeEngine/Menu/Sprite.java:427-432
// ============================================================================
bool RuntimeJniBridge::PlaySpriteAvi(uint32_t spriteHandle, const std::string& aviPath, int32_t mode) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:427, RE-021/RE-028
    StopSpriteAvi(spriteHandle);
    const std::filesystem::path resolved = ResolveGamePath(aviPath);
    auto player = std::make_shared<chrome::video::RuntimeVideoPlayer>();
    std::string err;
    if (!player->Open(resolved, audioEngine_, err)) {
        HandleJavaLog("AVI", "PlayAVI failed for '" + aviPath + "': " + err);
        InvokeHandler(spriteHandle, "OnMovieFinished");
        return false;
    }

    SpriteAviState st;
    st.player = player;
    st.width = player->Width();
    st.height = player->Height();
    st.displayMode = mode;
    st.playing = true;
    spriteAviStates_[spriteHandle] = std::move(st);
    return true;
}

void RuntimeJniBridge::StopSpriteAvi(uint32_t spriteHandle) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:432, RE-021/RE-028
    auto it = spriteAviStates_.find(spriteHandle);
    if (it != spriteAviStates_.end()) {
        if (it->second.player) {
            static_cast<chrome::video::RuntimeVideoPlayer*>(it->second.player.get())->Close();
        }
        spriteAviStates_.erase(it);
    }
}

void RuntimeJniBridge::UpdateSpriteAviPlayers(float dtSec) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:427-432, RE-021/RE-028
    if (spriteAviStates_.empty()) {
        return;
    }
    std::vector<uint32_t> finishedHandles;
    for (auto& [spriteH, st] : spriteAviStates_) {
        if (!st.playing || !st.player) {
            continue;
        }
        auto* player = static_cast<chrome::video::RuntimeVideoPlayer*>(st.player.get());
        chrome::video::RuntimeVideoFrame frame;
        bool finished = false;
        if (player->Update(static_cast<double>(dtSec), frame, finished)) {
            st.width = frame.width;
            st.height = frame.height;
            st.rgbaFrame = std::move(frame.rgba);
            ++st.frameGen;
        }
        if (finished) {
            st.playing = false;
            finishedHandles.push_back(spriteH);
        }
    }
    for (uint32_t spriteH : finishedHandles) {
        StopSpriteAvi(spriteH);
        InvokeHandler(spriteH, "OnMovieFinished");
    }
}

const RuntimeJniBridge::SpriteAviState* RuntimeJniBridge::FindSpriteAviState(uint32_t spriteHandle) const {
    auto it = spriteAviStates_.find(spriteHandle);
    return (it != spriteAviStates_.end()) ? &it->second : nullptr;
}

// ============================================================================
// Complete Registration of remaining 7 classes (157 methods) + 245 GameObject methods
// SRC: ChromeEngine2.c:242631-242668 (FUN_101d4730), RE-028
// ============================================================================
bool RuntimeJniBridge::RegisterTakeoverNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // 1. CrashLogStream (1 method)
    static const JNINativeMethod kCrashLogStreamMethods[] = {
        {const_cast<char*>("WriteToCrashLog"), const_cast<char*>("([BI)V"), reinterpret_cast<void*>(&JniCrashLogStreamWrite)},
    };
    if (!RegisterClassNativesTakeover(env, "CrashLogStream", kCrashLogStreamMethods, std::size(kCrashLogStreamMethods), outError)) {
        return false;
    }

    // 2. Player (1 method)
    static const JNINativeMethod kPlayerMethods[] = {
        {const_cast<char*>("IsSoundPlaying"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniPlayerIsSoundPlaying)},
    };
    if (!RegisterClassNativesTakeover(env, "Player", kPlayerMethods, std::size(kPlayerMethods), outError)) {
        return false;
    }

    // 3. Actor (2 methods)
    static const JNINativeMethod kActorMethods[] = {
        {const_cast<char*>("MakeNoise"), const_cast<char*>("(FI)V"), reinterpret_cast<void*>(&JniActorMakeNoise)},
        {const_cast<char*>("MakeNoiseOnPosition"), const_cast<char*>("(LVector;FI)V"), reinterpret_cast<void*>(&JniActorMakeNoiseOnPosition)},
    };
    if (!RegisterClassNativesTakeover(env, "Actor", kActorMethods, std::size(kActorMethods), outError)) {
        return false;
    }

    // 4. Window (4 methods)
    static const JNINativeMethod kWindowMethods[] = {
        {const_cast<char*>("CallOnButton"), const_cast<char*>("(LButton;)V"), reinterpret_cast<void*>(&JniWindowCallOnButton)},
        {const_cast<char*>("CallOnButtonHighlight"), const_cast<char*>("(LButton;)V"), reinterpret_cast<void*>(&JniWindowCallOnButtonHighlight)},
        {const_cast<char*>("CallOnButtonRB"), const_cast<char*>("(LButton;)V"), reinterpret_cast<void*>(&JniWindowCallOnButtonRB)},
        {const_cast<char*>("CallOnButtonDoubleClick"), const_cast<char*>("(LButton;)V"), reinterpret_cast<void*>(&JniWindowCallOnButtonDoubleClick)},
    };
    if (!RegisterClassNativesTakeover(env, "Window", kWindowMethods, std::size(kWindowMethods), outError)) {
        return false;
    }

    // 5. FileChunk (19 methods — RE-029 binary save/load stream)
    // SRC: ChromeEngine2.c:76011 (FUN_1009d580), code.pak (FileChunk.class)
    static const JNINativeMethod kFileChunkMethods[] = {
        {const_cast<char*>("_SetActive"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniFileChunkSetActive)},
        {const_cast<char*>("LoadByte"), const_cast<char*>("()B"), reinterpret_cast<void*>(&JniFileChunkLoadByte)},
        {const_cast<char*>("_SaveBool"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniFileChunkSaveBool)},
        {const_cast<char*>("_SaveInt"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFileChunkSaveInt)},
        {const_cast<char*>("_LoadVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniFileChunkLoadVector)},
        {const_cast<char*>("LockSave"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFileChunkLockSave)},
        {const_cast<char*>("_SaveByte"), const_cast<char*>("(B)V"), reinterpret_cast<void*>(&JniFileChunkSaveByte)},
        {const_cast<char*>("GetDataToRead"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniFileChunkGetDataToRead)},
        {const_cast<char*>("_LoadString"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniFileChunkLoadString)},
        {const_cast<char*>("LoadFloat"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniFileChunkLoadFloat)},
        {const_cast<char*>("LoadLong"), const_cast<char*>("()J"), reinterpret_cast<void*>(&JniFileChunkLoadLong)},
        {const_cast<char*>("_SaveVector"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniFileChunkSaveVector)},
        {const_cast<char*>("_SaveString"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFileChunkSaveString)},
        {const_cast<char*>("LoadBool"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniFileChunkLoadBool)},
        {const_cast<char*>("GetID"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniFileChunkGetID)},
        {const_cast<char*>("delete"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFileChunkDelete)},
        {const_cast<char*>("_SaveFloat"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniFileChunkSaveFloat)},
        {const_cast<char*>("LoadInt"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniFileChunkLoadInt)},
        {const_cast<char*>("_SaveLong"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&JniFileChunkSaveLong)},
    };
    if (!RegisterClassNativesTakeover(env, "FileChunk", kFileChunkMethods, std::size(kFileChunkMethods), outError)) {
        return false;
    }

    // FXTexture (5) & FX (125) are registered in jni_fx.cpp (RE-031).

    // 8. Remaining 245 GameObject native methods (RE-028 Section 4.2)
    // SRC: ChromeEngine2.c:242631-242668 (FUN_101d4730), code.pak (GameObject.class)
    static const JNINativeMethod kGameObjectTakeoverMethods[] = {
        // Core SP Lifecycle / Modules / Reflection
        {const_cast<char*>("InitObject"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectInitObject)},
        {const_cast<char*>("AcquireObjectModule"), const_cast<char*>("(LGameObject;)V"), reinterpret_cast<void*>(&JniGameObjectAcquireObjectModule)},
        {const_cast<char*>("ActivateOnModule"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectActivateOnModule)},
        {const_cast<char*>("DeactivateOnModule"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectDeactivateOnModule)},
        {const_cast<char*>("DeactivateOnModuleAlways"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectDeactivateOnModule)},
        {const_cast<char*>("IsActiveOnModule"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsActiveOnModule)},
        {const_cast<char*>("IsCreatedDuringLoading"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsCreatedDuringLoading)},
        {const_cast<char*>("SetPreCreateMode"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetPreCreateMode)},
        {const_cast<char*>("Precache"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::Precache">)},
        {const_cast<char*>("PreEvaluate"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectPreEvaluate)},
        {const_cast<char*>("CallHandler"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectCallHandlerById)},
        {const_cast<char*>("CallHandler"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectCallHandlerByName)},
        {const_cast<char*>("CallHandler"), const_cast<char*>("(Ljava/lang/String;LHandlerParams;)V"), reinterpret_cast<void*>(&JniGameObjectCallHandlerWithParams)},
        {const_cast<char*>("GetHandlerID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectGetHandlerID)},
        {const_cast<char*>("GetClassID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectGetClassID)},
        {const_cast<char*>("GetClassGUID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectGetClassID)},
        {const_cast<char*>("GetClassByGUID"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetClassByGUID)},
        {const_cast<char*>("GetClassesFromClass"), const_cast<char*>("(Ljava/lang/String;)[Ljava/lang/Class;"), reinterpret_cast<void*>(&JniGameObjectGetClassesFromClass)},
        {const_cast<char*>("IsAssignable"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniGameObjectIsAssignable)},
        {const_cast<char*>("CreateObject"), const_cast<char*>("(I)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectById)},
        {const_cast<char*>("GetUniqueID"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetUniqueID)},
        {const_cast<char*>("SetUniqueID"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectSetUniqueID)},
        {const_cast<char*>("DoesFileExist"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniGameObjectDoesFileExist)},
        {const_cast<char*>("FileCRC32"), const_cast<char*>("(Ljava/lang/String;II)I"), reinterpret_cast<void*>(&JniGameObjectFileCRC32)},

        // Core SP 3D Math / Camera / AI / HotSpot / Pathfinding
        {const_cast<char*>("RotateVector"), const_cast<char*>("(LVector;FLVector;)LVector;"), reinterpret_cast<void*>(&JniGameObjectRotateVectorRet)},
        {const_cast<char*>("RotateVector"), const_cast<char*>("(LVector;FLVector;LVector;)V"), reinterpret_cast<void*>(&JniGameObjectRotateVectorOut)},
        {const_cast<char*>("PointToScreen"), const_cast<char*>("(LCamera;LVector;)LVector;"), reinterpret_cast<void*>(&JniGameObjectPointToScreen)},
        {const_cast<char*>("GetOnScreenPoint"), const_cast<char*>("(LCamera;II)LVector;"), reinterpret_cast<void*>(&JniGameObjectGetOnScreenPoint)},
        {const_cast<char*>("GetObjectInExtentsOfClass"), const_cast<char*>("(LVector;LVector;I)LControlObject;"), reinterpret_cast<void*>(&JniGameObjectGetObjectInExtentsOfClass)},
        {const_cast<char*>("MakeNoise"), const_cast<char*>("(LVector;FI)V"), reinterpret_cast<void*>(&JniGameObjectMakeNoise)},
        {const_cast<char*>("CallEnterHotSpot"), const_cast<char*>("(LActor;LHotSpot;)V"), reinterpret_cast<void*>(&JniGameObjectCallEnterHotSpot)},
        {const_cast<char*>("CallLeaveHotSpot"), const_cast<char*>("(LActor;LHotSpot;)V"), reinterpret_cast<void*>(&JniGameObjectCallLeaveHotSpot)},
        {const_cast<char*>("IsPlaceMoveable"), const_cast<char*>("(LVector;)Z"), reinterpret_cast<void*>(&JniGameObjectIsPlaceMoveable)},
        {const_cast<char*>("IsPlaceMoveable"), const_cast<char*>("(LVector;I)Z"), reinterpret_cast<void*>(&JniGameObjectIsPlaceMoveableFlags)},
        {const_cast<char*>("FindPath"), const_cast<char*>("(LVector;LVector;)[LVector;"), reinterpret_cast<void*>(&JniGameObjectFindPath)},

        // Core SP Video / Controller Settings
        {const_cast<char*>("EnumResolution"), const_cast<char*>("(II)Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectEnumResolution)},
        {const_cast<char*>("IsResolutionPresent"), const_cast<char*>("(III)Z"), reinterpret_cast<void*>(&JniGameObjectIsResolutionPresent)},
        {const_cast<char*>("Is16bppPresent"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIs16bppPresent)},
        {const_cast<char*>("Is24bppPresent"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIs24bppPresent)},
        {const_cast<char*>("GetFullscreen"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectGetFullscreen)},
        {const_cast<char*>("SetFullscreen"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetFullscreen)},
        {const_cast<char*>("GetBPP"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetBPP)},
        {const_cast<char*>("SetBPP"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetBPP)},
        {const_cast<char*>("GetResolutionMode"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetResolutionMode)},
        {const_cast<char*>("SetResolutionMode"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniGameObjectSetResolutionMode)},
        {const_cast<char*>("SetResolution"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniGameObjectSetResolution)},
        {const_cast<char*>("GetGamma"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetGamma)},
        {const_cast<char*>("SetGamma"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetGamma)},
        {const_cast<char*>("GetShadows"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetShadows)},
        {const_cast<char*>("SetShadows"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetShadows)},
        {const_cast<char*>("GetTextureQuality"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetTextureQuality)},
        {const_cast<char*>("SetTextureQuality"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetTextureQuality)},
        {const_cast<char*>("GetTextureBPP"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetTextureBPP)},
        {const_cast<char*>("SetTextureBPP"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetTextureBPP)},
        {const_cast<char*>("GetTextureFiltering"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetTextureFiltering)},
        {const_cast<char*>("SetTextureFiltering"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetTextureFiltering)},
        {const_cast<char*>("GetMaterialQuality"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetMaterialQuality)},
        {const_cast<char*>("SetMaterialQuality"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetMaterialQuality)},
        {const_cast<char*>("GetFXQuality"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetFXQuality)},
        {const_cast<char*>("SetFXQuality"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetFXQuality)},
        {const_cast<char*>("GetLightmapEnable"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectGetLightmapEnable)},
        {const_cast<char*>("SetLightmapEnable"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetLightmapEnable)},
        {const_cast<char*>("ApplyVideoSettings"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectApplyVideoSettings)},
        {const_cast<char*>("SaveVideoSettings"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectSaveVideoSettings)},
        {const_cast<char*>("SaveControllerSettings"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectSaveControllerSettings)},
        {const_cast<char*>("EnableGameRendering"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectEnableGameRendering)},
        {const_cast<char*>("IsGameRenderingEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsGameRenderingEnabled)},
        {const_cast<char*>("IndependentLevelRendering"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectIndependentLevelRendering)},
        {const_cast<char*>("GetIndependentLevelRendering"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectGetIndependentLevelRendering)},

        // Core SP Time / Logs / Registry
        {const_cast<char*>("GetCPUTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetCPUTime)},
        {const_cast<char*>("GetVideoTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetVideoTime)},
        {const_cast<char*>("GetMemTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetMemTime)},
        {const_cast<char*>("GetTimeToCompense"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetTimeToCompense)},
        {const_cast<char*>("GetLastTimeToCompense"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetLastTimeToCompense)},
        {const_cast<char*>("StartCompensingTime"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStartCompensingTime)},
        {const_cast<char*>("StopCompensingTime"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopCompensingTime)},
        {const_cast<char*>("IsCompensingTime"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsCompensingTime)},
        {const_cast<char*>("LogFile"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLogFile)},
        {const_cast<char*>("PerformConsoleCommand"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectPerformConsoleCommand)},
        {const_cast<char*>("RegKeyReadString"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectRegKeyReadString)},

        // Safe Stubs: Net / Multiplayer / Replication / ASEQuery (RE-028 Section 4.2)
        {const_cast<char*>("ASEQuery_Initialize"), const_cast<char*>("(Z)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("ASEQuery_AddPlayer"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ASEQuery_Status"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZII)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ASEQuery_AddRule"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ASEQuery_Shutdown"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("AmIServer"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("AmIClient"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("CreateServer"), const_cast<char*>("(Ljava/lang/String;IILjava/lang/String;I)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("ShutdownServer"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("CreateClient"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("DeleteClient"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("Join"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;II)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("DisconnectFromServer"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("InitClientHost"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("SetClientConnectionData"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetClientCamera"), const_cast<char*>("(ILGameObject;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetClientMainObject"), const_cast<char*>("(ILControlObject;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetClientsBandwidth"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetNetworkBandwidth"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("GetNetworkBandwidth"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("SetReadPacketLossPercent"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetPacketLossPercent"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("GetPacketLoss"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("GetPacketLoss"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("SetAdditionalLatency"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("GetClientLatency"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetCurrentClientHostId"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetCurrentClientPosition"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniTakeoverStubNull)},
        {const_cast<char*>("GetCurrentClientDistance"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("GetConnectingStatus"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetDisconnectTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("GetLocalHostIP"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniTakeoverStubEmptyString)},
        {const_cast<char*>("IsServerResponding"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("SendClientAliveSignal"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ForceKickClient"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetServerState"), const_cast<char*>("(ILjava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("CheckServerState"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("CheckServerStateStart"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ChangeNetOwner"), const_cast<char*>("(LGameObject;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("GetNetId"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetObjectByNetId"), const_cast<char*>("(I)LGameObject;"), reinterpret_cast<void*>(&JniTakeoverStubNull)},
        {const_cast<char*>("SetNetPriority"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("Replicate"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ForceReplicate"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("NewReplicationSet"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("SetReplicationSetMinPeriod"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetReplicationSetMinPeriodUnrelevantMul"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetReplicationSetMaxPeriod"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetReplicationSetMaxPeriodUnrelevantMul"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetReplicationSetModeAlways"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetReplicationSetModeReliable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("EnableCheckRelevant"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("IsCheckRelevantEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("SetMinRelevantLevel"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("EnableIncomingReplication"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("IsIncomingReplicationEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("GetLastIncomingReplicationTime"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("FlushReplicationManagerBuffers"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ReplicationManagerMsg"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("RegisterMessager"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("UnregisterMessager"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageNew"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageNewUnreliable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessagePackByte"), const_cast<char*>("(B)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessagePackInt"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessagePackFloat"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessagePackString"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessagePackVector"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageUnPackByte"), const_cast<char*>("()B"), reinterpret_cast<void*>(&JniTakeoverStubByteZero)},
        {const_cast<char*>("MessageUnPackInt"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("MessageUnPackFloat"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("MessageUnPackString"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniTakeoverStubEmptyString)},
        {const_cast<char*>("MessageUnPackVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniTakeoverStubNull)},
        {const_cast<char*>("MessageGetId"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("MessageGetSenderId"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("MessageSkipData"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageSend"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageSend"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageSendHost"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageSendNotHost"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("MessageEnd"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessageNew"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessagePackByte"), const_cast<char*>("(B)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessagePackInt"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessagePackFloat"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessagePackString"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessageUnPackByte"), const_cast<char*>("()B"), reinterpret_cast<void*>(&JniTakeoverStubByteZero)},
        {const_cast<char*>("FreeMessageUnPackInt"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("FreeMessageUnPackFloat"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("FreeMessageUnPackString"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniTakeoverStubEmptyString)},
        {const_cast<char*>("FreeMessageGetId"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("FreeMessageGetHost"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniTakeoverStubEmptyString)},
        {const_cast<char*>("FreeMessageGetPort"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("FreeMessageSend"), const_cast<char*>("(ILjava/lang/String;I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("FreeMessageEnd"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},

        // SaveGame / FileChunk (RE-029)
        // SRC: ChromeEngine2.c:75840-75848 (FUN_1009ca60), 76044-76170 (FUN_1009d580)
        {const_cast<char*>("NativeSGLoad"), const_cast<char*>("(LFileChunk;)Z"), reinterpret_cast<void*>(&JniGameObjectNativeSGLoad)},
        {const_cast<char*>("NativeSGSave"), const_cast<char*>("(LFileChunk;)Z"), reinterpret_cast<void*>(&JniGameObjectNativeSGSave)},
        {const_cast<char*>("LoadChunk"), const_cast<char*>("(LFileChunk;)LFileChunk;"), reinterpret_cast<void*>(&JniGameObjectLoadChunk)},
        {const_cast<char*>("NewChunk"), const_cast<char*>("(ILFileChunk;)LFileChunk;"), reinterpret_cast<void*>(&JniGameObjectNewChunk)},
        {const_cast<char*>("NewFile"), const_cast<char*>("(Ljava/lang/String;)LFileChunk;"), reinterpret_cast<void*>(&JniGameObjectNewFile)},
        {const_cast<char*>("OpenFile"), const_cast<char*>("(Ljava/lang/String;)LFileChunk;"), reinterpret_cast<void*>(&JniGameObjectOpenFile)},

        // RE-037: Global Material Registry & Objects Visibility Range
        // SRC: ChromeEngine2.c:292472-292680 (FUN_10225780/8a0/990), 63326-63335 (FUN_100807c0)
        {const_cast<char*>("MaterialLoad"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectMaterialLoad)},
        {const_cast<char*>("MaterialGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectMaterialGetID)},
        {const_cast<char*>("MaterialFree"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectMaterialFree)},
        {const_cast<char*>("MaterialFreeAll"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectMaterialFreeAll)},
        {const_cast<char*>("MaterialSetTexture"), const_cast<char*>("(Ljava/lang/String;IILjava/lang/String;)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"GameObject::MaterialSetTexture">)},
        {const_cast<char*>("MaterialReplaceTextures"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::MaterialReplaceTextures">)},
        {const_cast<char*>("MaterialSetCubemap"), const_cast<char*>("(Ljava/lang/String;IILjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"GameObject::MaterialSetCubemap">)},
        {const_cast<char*>("MaterialReplaceCubemaps"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::MaterialReplaceCubemaps">)},
        {const_cast<char*>("CDAddTrack"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("CDRegisterNotificationObject"), const_cast<char*>("(LGameObject;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("CDCheckForCD"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("CDResume"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ProfileIntervalStart"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ProfileIntervalEnd"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTakeoverStubFloatZero)},
        {const_cast<char*>("ProfileNetJavaBegin"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ProfileNetJavaEnd"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ProfileRemove"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugLine"), const_cast<char*>("(Ljava/lang/String;LVector;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugLine"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;LVector;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugLineArray"), const_cast<char*>("(Ljava/lang/String;LVector;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugArrow"), const_cast<char*>("(Ljava/lang/String;LVector;Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugArrow"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;LVector;Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DefineDebugArrowArray"), const_cast<char*>("(Ljava/lang/String;LVector;Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetRenderDebugVis"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetEditorAttribute"), const_cast<char*>("(Ljava/lang/String;LGameObject;)Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("RegisterField"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ZZZZ)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("ConfigurePathFinder"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::ConfigurePathFinder">)},
        {const_cast<char*>("IsLeaning_"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsLeaning)},
        {const_cast<char*>("IsLeaning2_"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("IsLeaning3_"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("GetUsedMemSize"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("UseColorMips"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("SetDefaultLight"), const_cast<char*>("(LVector;LVector;Z)V"), reinterpret_cast<void*>(&JniGameObjectSetDefaultLight)},
        {const_cast<char*>("AddLight"), const_cast<char*>("(LVector;LVector;Z)I"), reinterpret_cast<void*>(&JniGameObjectAddLight)},
        {const_cast<char*>("RemoveLight"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectRemoveLight)},
        {const_cast<char*>("GetFacesObjects"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetFacesObjectsNoLOD"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetFacesTrees"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniTakeoverStubZero)},
        {const_cast<char*>("GetFacesGrass"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetFacesGrass)},
        {const_cast<char*>("GetTreeExtents"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::GetTreeExtents">)},
        {const_cast<char*>("GetTreePos"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::GetTreePos">)},
        {const_cast<char*>("DisableTrees"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::DisableTrees">)},
        {const_cast<char*>("SetRenderGrass"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetRenderGrass)},
        {const_cast<char*>("EnableWater"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectEnableWater)},
        {const_cast<char*>("SetObjectsVisibilityRange"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniGameObjectSetObjectsVisibilityRange)},
        {const_cast<char*>("SetMaxUpdateInterval"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::SetMaxUpdateInterval">)},
        {const_cast<char*>("SetMaxPhysicsUpdateInterval"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"GameObject::SetMaxPhysicsUpdateInterval">)},
        {const_cast<char*>("ShutdownLightmapMgr"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("InitGLRenderer"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniTakeoverStubFalse)},
        {const_cast<char*>("EnableLogSum"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("LogLoadingMeshes"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DeleteUnusedMeshes"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DumpMeshes"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DumpMemory"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
        {const_cast<char*>("DumpTextures"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniTakeoverStubVoid)},
    };
    if (!RegisterClassNativesTakeover(env, "GameObject", kGameObjectTakeoverMethods, std::size(kGameObjectTakeoverMethods), outError)) {
        return false;
    }

    AddRegisteredNativeMethodCount(
        std::size(kCrashLogStreamMethods) +
        std::size(kPlayerMethods) +
        std::size(kActorMethods) +
        std::size(kWindowMethods) +
        std::size(kFileChunkMethods) +
        std::size(kGameObjectTakeoverMethods));

    return true;
}

} // namespace chrome::jvm
