#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <clocale>
#include <cstdio>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace chrome::jvm {

using detail::JStringToStdString;
using detail::RegisterClassNatives;
using detail::StdStringToJString;

namespace {

// ============================================================================
// 1. Game native implementations
// SRC: JavaChromeEngine/Game.java:1-498, ChromeEngine2.c:240200 (FUN_101d0f90)
// ============================================================================

void JNICALL JniGameSetScreenParams(JNIEnv*, jobject, jint w, jint h, jint bpp, jint inWindow) {
    // SRC: ChromeEngine2.c:240457 (LAB_101ce720)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        auto& gs = b->MutableGameState();
        gs.screenWidth = w;
        gs.screenHeight = h;
        gs.screenBpp = bpp;
        gs.windowed = (inWindow != 0);
        if (b->Callbacks().onSetScreenParams) {
            b->Callbacks().onSetScreenParams(w, h, bpp, inWindow != 0);
        }
    }
}

void JNICALL JniGameSetGameName(JNIEnv* env, jobject, jstring name) {
    // SRC: ChromeEngine2.c:240497 (LAB_101ce690)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->Callbacks().onSetGameName) {
        b->Callbacks().onSetGameName(JStringToStdString(env, name));
    }
}

void JNICALL JniGameGoDedicatedServer(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:240537 (LAB_101ce730)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().dedicatedServer = true;
        if (b->Callbacks().onGoDedicatedServer) {
            b->Callbacks().onGoDedicatedServer();
        }
    }
}

jboolean JNICALL JniGameIsGameInEditor(JNIEnv*, jclass) {
    // SRC: JavaChromeEngine/Game.java (FUN_101d0f90)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->Callbacks().onIsGameInEditor) {
        return b->Callbacks().onIsGameInEditor() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniGameSetLoadingOnCreatePercentage(JNIEnv*, jclass, jfloat pct) {
    // SRC: JavaChromeEngine/Game.java (FUN_101d0f90)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableLoadingProgress().onCreatePercentage = std::clamp(pct, 0.0f, 1.0f);
    }
}

void JNICALL JniGameTimersStop(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:239906 (FUN_101d0b80 - Game.TimersStop, RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetAllActiveTimersStopped(true);
    }
}

void JNICALL JniGameTimersStart(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:239923 (FUN_101d0bb0 - Game.TimersStart, RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetAllActiveTimersStopped(false);
    }
}

void JNICALL JniGameTimersDefaultFrozen(JNIEnv*, jobject, jboolean frozen) {
    // SRC: JavaChromeEngine/Game.java (FUN_101d0f90, RE-024)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().timersDefaultFrozen = (frozen == JNI_TRUE);
    }
}

void JNICALL JniGameDisableGF3Warning(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/Game.java (FUN_101d0f90, RE-024)
    CHROME_STUB("Game::DisableGF3Warning");
}

void JNICALL JniGameSetScreenshotSlices(JNIEnv*, jobject, jint slices) {
    // SRC: JavaChromeEngine/Game.java (FUN_101d0f90, RE-024)
    CHROME_STUB("Game::SetScreenshotSlices");
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().screenshotSlices = slices;
    }
}

void JNICALL JniGameEnableConstantGrain(JNIEnv*, jclass, jfloat grain) {
    // SRC: ChromeEngine2.c:240697 (LAB_101ce910, RE-024)
    CHROME_STUB("Game::EnableConstantGrain");
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().constantGrain = grain;
    }
}

void JNICALL JniGameEnableRecordingAVI(JNIEnv*, jclass, jstring, jfloat) {
    CHROME_STUB("Game::EnableRecordingAVI");
}

void JNICALL JniGameEnableInputRecording(JNIEnv*, jclass, jstring, jfloat) {
    CHROME_STUB("Game::EnableInputRecording");
}

void JNICALL JniGameEnableInputPlaying(JNIEnv*, jclass, jstring, jfloat) {
    CHROME_STUB("Game::EnableInputPlaying");
}

void JNICALL JniGameTakeScreenshot0(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:241597-241617 (LAB_101cee20), JavaChromeEngine/Game.java:133
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (b->Callbacks().onTakeScreenshot) {
            b->Callbacks().onTakeScreenshot(std::string());
        }
    }
}

void JNICALL JniGameTakeScreenshot1(JNIEnv* env, jobject, jstring fileName) {
    // SRC: ChromeEngine2.c:241637-241657 (LAB_101cee30), JavaChromeEngine/Game.java:135
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (b->Callbacks().onTakeScreenshot) {
            b->Callbacks().onTakeScreenshot(fileName ? JStringToStdString(env, fileName) : std::string());
        }
    }
}

// ============================================================================
// 2. GameObject native implementations
// ============================================================================

jobject JNICALL JniGameObjectLoadModule(JNIEnv* env, jobject thiz, jstring mapPath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || mapPath == nullptr) {
        return nullptr;
    }
    const std::string pathStr = JStringToStdString(env, mapPath);
    const uint32_t callerHandle = b->ReadThisIdFromJava(thiz);
    std::string err;
    const uint32_t modHandle = b->LoadModuleFromMap(pathStr, callerHandle, err);
    if (modHandle == 0) {
        b->HandleJavaLog("ERROR", "LoadModule('" + pathStr + "') failed: " + err);
        return nullptr;
    }
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(modHandle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

jobject JNICALL JniGameObjectCreateObject(JNIEnv* env, jobject thiz, jstring className) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || className == nullptr) {
        return nullptr;
    }
    const std::string cls = JStringToStdString(env, className);
    const uint32_t callerHandle = b->ReadThisIdFromJava(thiz);
    std::string err;
    const uint32_t handle = b->CreateJavaObject(cls, true, callerHandle, err);
    if (handle == 0) {
        b->HandleJavaLog("ERROR", "CreateObject('" + cls + "') failed: " + err);
        return nullptr;
    }
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(handle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

jobject JNICALL JniGameObjectCreateObjectLocal(JNIEnv* env, jobject thiz, jstring className) {
    return JniGameObjectCreateObject(env, thiz, className);
}

jobject JNICALL JniGameObjectCreateObjectNoInit(JNIEnv* env, jobject thiz, jstring className) {
    // SRC: GameObject.java:867 (RE-025)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || className == nullptr) {
        return nullptr;
    }
    const std::string cls = JStringToStdString(env, className);
    const uint32_t callerHandle = b->ReadThisIdFromJava(thiz);
    std::string err;
    const uint32_t handle = b->CreateJavaObject(cls, false, callerHandle, err);
    if (handle == 0) {
        b->HandleJavaLog("ERROR", "CreateObjectNoInit('" + cls + "') failed: " + err);
        return nullptr;
    }
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(handle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

jobject JNICALL JniGameObjectCreateObjectNoInitId(JNIEnv* env, jobject thiz, jstring className, jint uniqueId) {
    // SRC: GameObject.java:879 (RE-025), docs/re/RE-029-save-load-and-quicksave.md §4.3
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || className == nullptr) {
        return nullptr;
    }
    const std::string cls = JStringToStdString(env, className);
    const uint32_t callerHandle = b->ReadThisIdFromJava(thiz);
    std::string err;
    const uint32_t handle = b->CreateJavaObject(cls, false, callerHandle, err, static_cast<int32_t>(uniqueId), false);
    if (handle == 0) {
        b->HandleJavaLog("ERROR", "CreateObjectNoInit('" + cls + "', id) failed: " + err);
        return nullptr;
    }
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(handle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}

jobject JNICALL JniGameObjectCreateObjectNetS(JNIEnv*, jobject, jstring, jint) {
    // SRC: GameObject.java:843 (RE-025)
    CHROME_STUB("GameObject::CreateObjectNet");
    return nullptr;
}

jobject JNICALL JniGameObjectCreateObjectNetI(JNIEnv*, jobject, jint, jint) {
    // SRC: GameObject.java:850 (RE-025)
    CHROME_STUB("GameObject::CreateObjectNet");
    return nullptr;
}

jobject JNICALL JniGameObjectCreateObjectNoInitNet(JNIEnv*, jobject, jstring, jint) {
    // SRC: GameObject.java:887 (RE-025)
    CHROME_STUB("GameObject::CreateObjectNoInitNet");
    return nullptr;
}

jobject JNICALL JniGameObjectGetModule(JNIEnv* env, jobject thiz) {
    // SRC: GameObject.java:1345 (RE-025)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || thiz == nullptr) {
        return nullptr;
    }
    const uint32_t handle = b->ReadThisIdFromJava(thiz);
    auto* obj = b->FindObject(handle);
    if (auto* mod = b->ResolveOwnerModule(obj); mod && mod->javaGlobalRef) {
        return env->NewLocalRef(static_cast<jobject>(mod->javaGlobalRef));
    }
    return nullptr;
}

jobject JNICALL JniGameObjectParseFile(JNIEnv* env, jclass, jstring filePath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || filePath == nullptr) {
        return nullptr;
    }
    const std::string pathStr = JStringToStdString(env, filePath);
    const uint32_t rootHandle = b->CreateParseTreeFromScript(pathStr, {});
    if (rootHandle == 0) {
        return nullptr;
    }
    return static_cast<jobject>(b->CreateJavaParseKeyword(rootHandle));
}

jobject JNICALL JniGameObjectParseFileDef(JNIEnv* env, jclass, jstring filePath, jstring defPath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || filePath == nullptr) {
        return nullptr;
    }
    const std::string pathStr = JStringToStdString(env, filePath);
    const std::string defStr = JStringToStdString(env, defPath);
    const uint32_t rootHandle = b->CreateParseTreeFromScript(pathStr, defStr);
    if (rootHandle == 0) {
        return nullptr;
    }
    return static_cast<jobject>(b->CreateJavaParseKeyword(rootHandle));
}

void JNICALL JniGameObjectForceRender(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->IncrementForceRenderCount();
        if (b->Callbacks().onForceRender) {
            b->Callbacks().onForceRender();
        }
    }
}

void JNICALL JniGameObjectSetRenderSpritesOnly(JNIEnv*, jobject thiz, jboolean spritesOnly) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const bool flag = (spritesOnly == JNI_TRUE);
        b->SetRenderSpritesOnly(flag);
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            obj->renderSpritesOnly = flag;
        }
        if (b->Callbacks().onRenderSpritesOnlyChanged) {
            b->Callbacks().onRenderSpritesOnlyChanged(flag);
        }
    }
}

void JNICALL JniGameObjectExitGame(JNIEnv*, jclass) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetExitRequested(true);
        if (b->Callbacks().onExitGame) {
            b->Callbacks().onExitGame();
        }
    }
}

void JNICALL JniGameObjectSetName(JNIEnv* env, jobject thiz, jstring name) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            obj->name = JStringToStdString(env, name);
        }
    }
}

jstring JNICALL JniGameObjectGetName(JNIEnv* env, jobject thiz) {
    // SRC: code.pak (GameObject.GetName()Ljava/lang/String;)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            return StdStringToJString(env, obj->name);
        }
    }
    return StdStringToJString(env, "");
}

jboolean JNICALL JniGameObjectGetKeyState(JNIEnv*, jobject, jint dikCode) {
    // SRC: JavaChromeEngine/GameObject.java:1493, ChromeEngine2.c:10031 (RE-026)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (b->Callbacks().onGetKeyState && b->Callbacks().onGetKeyState(dikCode)) {
            return JNI_TRUE;
        }
        return b->GetKeyStateInternal(dikCode) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectRegisterKeyRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1370, ChromeEngine2.c:75866-75925 (CInput+0xc0 ordered key focus queue)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            obj->keyRequested = true;
            auto& order = b->MutableKeyRequestOrder();
            if (std::find(order.begin(), order.end(), handle) == order.end()) {
                order.push_back(handle);
            }
        }
    }
}

void JNICALL JniGameObjectUnregisterKeyRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1375, ChromeEngine2.c:75866-75925 (CInput+0xc0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            obj->keyRequested = false;
            auto& order = b->MutableKeyRequestOrder();
            order.erase(std::remove(order.begin(), order.end(), handle), order.end());
        }
    }
}

void JNICALL JniGameObjectRegisterMouseButtonRequest(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            obj->mouseButtonRequested = true;
        }
    }
}

void JNICALL JniGameObjectUnregisterMouseButtonRequest(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            obj->mouseButtonRequested = false;
        }
    }
}

jint JNICALL JniGameObjectRegisterCallMethod(JNIEnv* env, jobject thiz, jstring methodName) {
    // SRC: ChromeEngine2.c:243557 (FUN_101d5740), GameObject.java:600 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        return static_cast<jint>(b->RegisterCallMethod(handle, JStringToStdString(env, methodName)));
    }
    return 0;
}

void JNICALL JniGameObjectCallOnFrameEnd(JNIEnv* env, jobject thiz, jstring methodName) {
    // SRC: ChromeEngine2.c:239974 (FUN_101d0c50), GameObject.java:605 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->QueueFrameEndCall(handle, JStringToStdString(env, methodName));
    }
}

void JNICALL JniGameObjectCallOnFrameEndId(JNIEnv*, jobject thiz, jint funcId) {
    // SRC: ChromeEngine2.c:240050 (FUN_101d0cf0), GameObject.java:610 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->QueueFrameEndCallById(handle, static_cast<uint32_t>(funcId));
    }
}

void JNICALL JniGameObjectCallMethodIn(JNIEnv* env, jobject thiz, jstring methodName, jfloat delay) {
    // SRC: ChromeEngine2.c:242945 (FUN_101d4d50), GameObject.java:616 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), delay, delay, 0.0f, false, false);
    }
}

void JNICALL JniGameObjectCallMethodInId(JNIEnv*, jobject thiz, jint funcId, jfloat delay) {
    // SRC: ChromeEngine2.c:242945, GameObject.java:622 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), delay, delay, 0.0f, false, false);
    }
}

void JNICALL JniGameObjectCallMethodInMinMax(JNIEnv* env, jobject thiz, jstring methodName, jfloat minT, jfloat maxT) {
    // SRC: ChromeEngine2.c:242855 (FUN_101d4be0), GameObject.java:632 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), minT, maxT, 0.0f, false, true);
    }
}

void JNICALL JniGameObjectCallMethodInMinMaxId(JNIEnv*, jobject thiz, jint funcId, jfloat minT, jfloat maxT) {
    // SRC: ChromeEngine2.c:242855, GameObject.java:642 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), minT, maxT, 0.0f, false, true);
    }
}

void JNICALL JniGameObjectCallMethodEverySF(JNIEnv* env, jobject thiz, jstring methodName, jfloat interval) {
    // SRC: ChromeEngine2.c:242945, GameObject.java:649 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), interval, interval, 0.0f, true, false);
    }
}

void JNICALL JniGameObjectCallMethodEverySFF(JNIEnv* env, jobject thiz, jstring methodName, jfloat interval, jfloat delay) {
    // SRC: ChromeEngine2.c:242945, GameObject.java:658 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), interval, interval, delay, true, false);
    }
}

void JNICALL JniGameObjectCallMethodEveryIF(JNIEnv*, jobject thiz, jint funcId, jfloat interval) {
    // SRC: ChromeEngine2.c:242945, GameObject.java:685 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), interval, interval, 0.0f, true, false);
    }
}

void JNICALL JniGameObjectCallMethodEveryIFF(JNIEnv*, jobject thiz, jint funcId, jfloat interval, jfloat delay) {
    // SRC: ChromeEngine2.c:242945, GameObject.java:695 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), interval, interval, delay, true, false);
    }
}

void JNICALL JniGameObjectCallMethodEveryMinMaxSFF(JNIEnv* env, jobject thiz, jstring methodName, jfloat minT, jfloat maxT) {
    // SRC: ChromeEngine2.c:242855, GameObject.java:668 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), minT, maxT, 0.0f, true, true);
    }
}

void JNICALL JniGameObjectCallMethodEveryMinMaxSFFF(JNIEnv* env, jobject thiz, jstring methodName, jfloat minT, jfloat maxT, jfloat delay) {
    // SRC: ChromeEngine2.c:242855, GameObject.java:677 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandler(handle, JStringToStdString(env, methodName), minT, maxT, delay, true, true);
    }
}

void JNICALL JniGameObjectCallMethodEveryMinMaxIFF(JNIEnv*, jobject thiz, jint funcId, jfloat minT, jfloat maxT) {
    // SRC: ChromeEngine2.c:242855, GameObject.java:705 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), minT, maxT, 0.0f, true, true);
    }
}

void JNICALL JniGameObjectCallMethodEveryMinMaxIFFF(JNIEnv*, jobject thiz, jint funcId, jfloat minT, jfloat maxT, jfloat delay) {
    // SRC: ChromeEngine2.c:242855, GameObject.java:716 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        b->ScheduleTimeHandlerById(handle, static_cast<uint32_t>(funcId), minT, maxT, delay, true, true);
    }
}

void JNICALL JniGameObjectDisableCallMethodS(JNIEnv* env, jobject thiz, jstring methodName) {
    // SRC: ChromeEngine2.c:242994, GameObject.java:723 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DisableCallMethod(b->ReadThisIdFromJava(thiz), JStringToStdString(env, methodName));
    }
}

void JNICALL JniGameObjectDisableCallMethodI(JNIEnv*, jobject thiz, jint funcId) {
    // SRC: ChromeEngine2.c:243503, GameObject.java:730 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        b->DisableCallMethodById(b->ReadThisIdFromJava(thiz), static_cast<uint32_t>(funcId));
    }
}

void JNICALL JniGameObjectDisableCallMethods(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:243319, GameObject.java:735 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DisableCallMethods(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniGameObjectEnableCallMethods(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:243370, GameObject.java:740 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->EnableCallMethods(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniGameObjectFreezeCallMethods(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:243451, GameObject.java:745 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FreezeCallMethods(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniGameObjectUnfreezeCallMethods(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:243475, GameObject.java:750 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->UnfreezeCallMethods(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniGameObjectFreezeCallMethodI(JNIEnv*, jobject thiz, jint funcId) {
    // SRC: ChromeEngine2.c:243497, GameObject.java:755 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        b->FreezeCallMethodById(b->ReadThisIdFromJava(thiz), static_cast<uint32_t>(funcId));
    }
}

void JNICALL JniGameObjectUnfreezeCallMethodI(JNIEnv*, jobject thiz, jint funcId) {
    // SRC: ChromeEngine2.c:243525, GameObject.java:760 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && funcId > 0) {
        b->UnfreezeCallMethodById(b->ReadThisIdFromJava(thiz), static_cast<uint32_t>(funcId));
    }
}

void JNICALL JniGameObjectLog(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("LOG", JStringToStdString(env, msg));
    }
}

void JNICALL JniGameObjectLogR(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("LOGR", JStringToStdString(env, msg));
    }
}

void JNICALL JniGameObjectLogD(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("LOGD", JStringToStdString(env, msg));
    }
}

void JNICALL JniGameObjectLogDL(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("LOGDL", JStringToStdString(env, msg));
    }
}

void JNICALL JniGameObjectLogLine(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("LOGLINE", JStringToStdString(env, msg));
    }
}

void JNICALL JniGameObjectCrashLog(JNIEnv* env, jclass, jstring msg) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->HandleJavaLog("CRASHLOG", JStringToStdString(env, msg));
    }
}

jfloat JNICALL JniGameObjectGetTime(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:12905, 13066, GameObject.java:1779 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GetObjectTime(b->ReadThisIdFromJava(thiz));
    }
    return 0.0f;
}

void JNICALL JniGameObjectSetDefaultClipping(JNIEnv*, jclass, jfloat nearClip, jfloat farClip) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetDefaultClipping(nearClip, farClip);
    }
}

void JNICALL JniGameObjectSetStateNew(JNIEnv* env, jobject thiz, jstring stateName) {
    // SRC: GameObject.java:183-294 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz != nullptr && stateName != nullptr) {
        b->SetObjectStateNew(b->ReadThisIdFromJava(thiz), JStringToStdString(env, stateName));
    }
}

void JNICALL JniGameObjectStateChanged(JNIEnv*, jobject thiz, jobject stateObj) {
    // SRC: GameObject.java:78, ChromeEngine2.c:78274 (FUN_1009ff70, RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz != nullptr) {
        b->OnObjectStateChanged(b->ReadThisIdFromJava(thiz), stateObj);
    }
}

void JNICALL JniGameObjectIgnoreHandler(JNIEnv* env, jobject thiz, jstring handlerName) {
    // SRC: GameObject.java:84 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz != nullptr && handlerName != nullptr) {
        b->IgnoreObjectHandler(b->ReadThisIdFromJava(thiz), JStringToStdString(env, handlerName));
    }
}

// GameObject sound template natives (RE-020)
jboolean JNICALL JniGameObjectSetDefaultSoundRanges(JNIEnv*, jobject, jfloat fMin, jfloat fMax) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* audio = b->AudioEngine()) {
            audio->SetDefaultSoundRanges(fMin, fMax);
            return JNI_TRUE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectLoadSoundTemplates(JNIEnv* env, jobject, jstring jIniPath) {
    if (jIniPath == nullptr) {
        return;
    }
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* audio = b->AudioEngine()) {
            const char* utf = env->GetStringUTFChars(jIniPath, nullptr);
            if (utf != nullptr) {
                std::string err;
                audio->LoadSoundTemplates(std::string_view(utf), err);
                env->ReleaseStringUTFChars(jIniPath, utf);
            }
        }
    }
}

void JNICALL JniGameObjectForceNoEAX(JNIEnv*, jclass) {
    CHROME_STUB("GameObject::ForceNoEAX");
}

jstring JNICALL JniGameObjectGetSelectedNetworkInterface(JNIEnv* env, jclass) {
    CHROME_STUB("GameObject::GetSelectedNetworkInterface");
    return env->NewStringUTF("");
}

jint JNICALL JniGameObjectProfileAdd(JNIEnv*, jobject, jstring, jstring) {
    CHROME_STUB("GameObject::ProfileAdd");
    return 1;
}

void JNICALL JniGameObjectProfileBegin(JNIEnv*, jobject, jint) {
    CHROME_STUB("GameObject::ProfileBegin");
}

jfloat JNICALL JniGameObjectProfileEnd(JNIEnv*, jobject, jint) {
    CHROME_STUB("GameObject::ProfileEnd");
    return 0.0f;
}

void JNICALL JniGameObjectClearInputQueue(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:9606-9618 (FUN_100029a0), 10795-10815 (ClearInputQueue)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->ClearInputState();
    }
}

jobjectArray BuildGameObjectArrayByClass(JNIEnv* env,
                                         jstring jClassName,
                                         bool includeSubclasses,
                                         jobject jModule) {
    // SRC: ChromeEngine2.c:88670-88975 (FUN_100bc160 GetObjectsOfClass, FUN_100bc370 GetObjectsFromClass,
    //      FUN_100bc590 GetObjectsFromClassModule), JavaChromeEngine/GameObject.java:1512-1529
    auto* b = RuntimeJniBridge::ActiveInstance();
    jclass goClass = (b && b->GameObjectClassRef())
                         ? static_cast<jclass>(b->GameObjectClassRef())
                         : env->FindClass("GameObject");
    const bool localGoClass = !(b && b->GameObjectClassRef());
    if (goClass == nullptr) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        return nullptr;
    }

    std::vector<uint32_t> handles;
    if (b && jClassName != nullptr) {
        const std::string className = JStringToStdString(env, jClassName);
        uint32_t filterModHandle = 0;
        if (jModule != nullptr) {
            filterModHandle = b->ReadThisIdFromJava(jModule);
        }
        if (jModule == nullptr || filterModHandle != 0) {
            handles = b->CollectObjectsByClass(className, includeSubclasses, filterModHandle);
        }
    }

    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(handles.size()), goClass, nullptr);
    if (arr != nullptr && b != nullptr) {
        for (size_t i = 0; i < handles.size(); ++i) {
            if (void* ref = b->GetJavaObjectRef(handles[i])) {
                env->SetObjectArrayElement(arr, static_cast<jsize>(i), static_cast<jobject>(ref));
            }
        }
    }
    if (localGoClass) {
        env->DeleteLocalRef(goClass);
    }
    return arr;
}

jobjectArray JNICALL JniGameObjectGetObjectsOfClass(JNIEnv* env, jclass, jstring name) {
    // SRC: ChromeEngine2.c:88670-88760 (FUN_100bc160), JavaChromeEngine/GameObject.java:1529
    return BuildGameObjectArrayByClass(env, name, false, nullptr);
}

jobjectArray JNICALL JniGameObjectGetObjectsFromClass(JNIEnv* env, jclass, jstring name) {
    // SRC: ChromeEngine2.c:88770-88865 (FUN_100bc370), JavaChromeEngine/GameObject.java:1512
    return BuildGameObjectArrayByClass(env, name, true, nullptr);
}

jobjectArray JNICALL JniGameObjectGetObjectsFromClassModule(JNIEnv* env, jclass, jstring name, jobject modObj) {
    // SRC: ChromeEngine2.c:88875-88975 (FUN_100bc590), JavaChromeEngine/GameObject.java:1520
    return BuildGameObjectArrayByClass(env, name, true, modObj);
}

// Movie playback natives on GameObject (RE-022 / FUN_101bef60)
namespace {
bool g_jniMoviePlaying = false;
bool g_jniMoviePaused = false;
int32_t g_jniMovieViewId = -1;
std::string g_jniActiveMovieName;
} // namespace

jboolean JNICALL JniGameObjectPlayMovie(JNIEnv* env, jclass, jstring movieName, jboolean /*bLevelLogicEnabled*/, jboolean /*bRestoreViews*/) {
    // SRC: JavaChromeEngine/GameObject.java:3414 (PlayMovie(String, boolean bLevelLogicEnabled, boolean bRestoreViews))
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || movieName == nullptr) {
        return JNI_FALSE;
    }
    const std::string name = JStringToStdString(env, movieName);
    g_jniActiveMovieName = name;
    g_jniMoviePlaying = true;
    g_jniMoviePaused = false;
    return JNI_TRUE;
}

jboolean JNICALL JniGameObjectPlayMovieNoStop(JNIEnv* env, jclass cls, jstring movieName, jboolean bLevelLogicEnabled, jboolean bRestoreViews) {
    // SRC: JavaChromeEngine/GameObject.java:3431 (PlayMovieNoStop(String, boolean bLevelLogicEnabled, boolean bRestoreViews))
    return JniGameObjectPlayMovie(env, cls, movieName, bLevelLogicEnabled, bRestoreViews);
}

void JNICALL JniGameObjectStopMovie(JNIEnv*, jclass) {
    g_jniMoviePlaying = false;
    g_jniMoviePaused = false;
    g_jniActiveMovieName.clear();
}

void JNICALL JniGameObjectStopMovieUpdateToEnd(JNIEnv*, jclass) {
    g_jniMoviePlaying = false;
    g_jniMoviePaused = false;
    g_jniActiveMovieName.clear();
}

void JNICALL JniGameObjectPauseMovie(JNIEnv*, jclass) {
    if (g_jniMoviePlaying) {
        g_jniMoviePaused = !g_jniMoviePaused;
    }
}

jboolean JNICALL JniGameObjectIsMoviePlaying(JNIEnv*, jclass) {
    return g_jniMoviePlaying ? JNI_TRUE : JNI_FALSE;
}

jfloat JNICALL JniGameObjectGetMovieLength(JNIEnv* env, jclass, jstring movieName) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || movieName == nullptr) {
        return 0.0f;
    }
    const std::string name = JStringToStdString(env, movieName);
    if (auto* mod = b->FindModule(b->ActiveModuleHandle())) {
        if (mod->levelMap) {
            if (const auto* m = chrome::level::FindMovieByName(mod->levelMap->movies, name)) {
                return m->duration;
            }
        }
    }
    return 0.0f;
}

void JNICALL JniGameObjectSetMovieView(JNIEnv*, jclass, jint viewId) {
    g_jniMovieViewId = viewId;
}

jint JNICALL JniGameObjectEvaluateExpression(JNIEnv* env, jclass, jobject scriptObj) {
    // SRC: JavaChromeEngine/Script.java:14 (Script.sContent), ChromeEngine2.c:83057 (s_sContent_102d9748)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !scriptObj) {
        return 0;
    }
    jclass scriptCls = env->GetObjectClass(scriptObj);
    if (!scriptCls) return 0;
    jfieldID exprField = env->GetFieldID(scriptCls, "sContent", "Ljava/lang/String;");
    if (!exprField) {
        env->ExceptionClear();
        exprField = env->GetFieldID(scriptCls, "sExpression", "Ljava/lang/String;");
    }
    if (!exprField) {
        env->ExceptionClear();
        exprField = env->GetFieldID(scriptCls, "sScript", "Ljava/lang/String;");
    }
    if (!exprField) {
        env->ExceptionClear();
        env->DeleteLocalRef(scriptCls);
        return 0;
    }
    auto jexpr = static_cast<jstring>(env->GetObjectField(scriptObj, exprField));
    const std::string expr = JStringToStdString(env, jexpr);
    if (jexpr) env->DeleteLocalRef(jexpr);
    env->DeleteLocalRef(scriptCls);
    return static_cast<jint>(b->MissionScript().Evaluate(expr));
}

jint JNICALL JniGameObjectGetVariableValue(JNIEnv* env, jclass, jstring varName) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !varName) return 0;
    return static_cast<jint>(b->MissionScript().GetVariable(JStringToStdString(env, varName)));
}

void JNICALL JniGameObjectSetVariableValue(JNIEnv* env, jclass, jstring varName, jint value) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !varName) return;
    b->MissionScript().SetVariable(JStringToStdString(env, varName), static_cast<int32_t>(value));
}

// Startup-critical GameObject natives (RE-024 section 4.4)
// SRC: ChromeEngine2.c:240737-241177, JavaChromeEngine/GameObject.java, Game.java:187,272-274, Module.java:295,742-863,1085
jint JNICALL JniGameObjectGetScreenWidth(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:240897
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().screenWidth;
    }
    return 1024;
}

jint JNICALL JniGameObjectGetScreenHeight(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:240937
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().screenHeight;
    }
    return 768;
}

jboolean JNICALL JniGameObjectIsDedicatedServer(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:240977
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().dedicatedServer ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

jfloat JNICALL JniGameObjectGetLastSimTime(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:241017
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().lastSimTime;
    }
    return 0.0f;
}

jfloat JNICALL JniGameObjectGetLastRenderTime(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:241057
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().lastRenderTime;
    }
    return 0.0f;
}

jfloat JNICALL JniGameObjectGetLastFrameTime(JNIEnv*, jclass) {
    // SRC: ChromeEngine2.c:241097
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GameState().lastFrameTime;
    }
    return 0.0f;
}

jfloat JNICALL JniGameObjectGetAbsoluteTime(JNIEnv*, jclass) {
    // SRC: JavaChromeEngine/Game.java:187, GameObject.java:1785 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GetAbsoluteTime();
    }
    return 0.0f;
}

void JNICALL JniGameObjectSetLowestDisplayFreq(JNIEnv*, jobject, jboolean val) {
    // SRC: JavaChromeEngine/Game.java:272
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().lowestDisplayFreq = (val == JNI_TRUE);
    }
}

void JNICALL JniGameObjectSetSafeMode(JNIEnv*, jobject, jboolean val) {
    // SRC: JavaChromeEngine/Game.java:274
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MutableGameState().safeMode = (val == JNI_TRUE);
    }
}

void JNICALL JniGameObjectSetMaxTimerUpdate(JNIEnv*, jobject, jint maxMs) {
    // SRC: JavaChromeGame/ChromeGame.java:141, GameObject.java:1790 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        auto& gs = b->MutableGameState();
        gs.maxTimerUpdate = maxMs;
        gs.gameTimer.maxUpdateMs = (maxMs > 0) ? static_cast<uint32_t>(maxMs) : 1000u;
    }
}

void JNICALL JniGameObjectSetGlobalTimerSpeedUp(JNIEnv*, jclass, jfloat speedUp) {
    // SRC: ChromeEngine2.c:239957, GameObject.java:1807 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetGlobalTimerSpeedUp(speedUp);
    }
}

void JNICALL JniGameObjectSetDefaultLightColor(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: JavaChromeEngine/Module.java:295, ChromeEngine2.c:40110 (FUN_1003c190)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj != nullptr) {
        b->ReadJavaVector(vecObj, b->MutableGameState().defaultLightColor);
        RuntimeModule* mod = nullptr;
        if (thiz != nullptr) {
            if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
                mod = b->ResolveOwnerModule(obj);
            }
        }
        if (!mod) mod = b->FindModule(b->ActiveModuleHandle());
        if (mod) {
            mod->lightManager.SetDefaultLightColor(b->GameState().defaultLightColor);
        }
    }
}

void JNICALL JniGameObjectDelete(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:91295 (FUN_100c6760), GameObject.java:169, Module.java:820, 1085 (RE-025)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz != nullptr) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (handle != 0) {
            b->DestroyJavaObject(handle);
        } else {
            b->WriteThisIdToJava(thiz, 0);
            b->WriteDeletedInEngineToJava(thiz, true);
        }
    }
}

void JNICALL JniGameObjectStartAVIRecording(JNIEnv*, jobject) { CHROME_STUB("GameObject::StartAVIRecording"); }
void JNICALL JniGameObjectStopAVIRecording(JNIEnv*, jobject) { CHROME_STUB("GameObject::StopAVIRecording"); }
void JNICALL JniGameObjectStartInputRecording(JNIEnv*, jobject, jstring) { CHROME_STUB("GameObject::StartInputRecording"); }
void JNICALL JniGameObjectStopInputRecording(JNIEnv*, jobject) { CHROME_STUB("GameObject::StopInputRecording"); }
void JNICALL JniGameObjectStartInputPlaying(JNIEnv*, jobject, jstring) { CHROME_STUB("GameObject::StartInputPlaying"); }
void JNICALL JniGameObjectStopInputPlaying(JNIEnv*, jobject) { CHROME_STUB("GameObject::StopInputPlaying"); }
jboolean JNICALL JniGameObjectCDIsInitialized(JNIEnv*, jobject) { CHROME_STUB("GameObject::CDIsInitialized"); return JNI_FALSE; }
void JNICALL JniGameObjectCDInitialize(JNIEnv*, jobject) { CHROME_STUB("GameObject::CDInitialize"); }
void JNICALL JniGameObjectCDPlayGroup(JNIEnv*, jobject, jstring) { CHROME_STUB("GameObject::CDPlayGroup"); }
void JNICALL JniGameObjectCDStop(JNIEnv*, jobject) { CHROME_STUB("GameObject::CDStop"); }
void JNICALL JniGameObjectCDPause(JNIEnv*, jobject) { CHROME_STUB("GameObject::CDPause"); }
jint JNICALL JniGameObjectGetAudioCDVolume(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java (CD audio volume, RE-025)
    CHROME_STUB("GameObject::GetAudioCDVolume");
    return 0;
}

// Startup helpers called by ChromeGame.OnPreInitialize -> ControlLoadSave / ELocale
jstring JNICALL JniGameObjectGetLocale(JNIEnv* env, jclass) {
    // SRC: ChromeEngine2.c:13454, JavaChromeEngine/Enums/ELocale.java:14
    const char* loc = std::setlocale(LC_ALL, nullptr);
    return StdStringToJString(env, loc ? std::string(loc) : std::string());
}

jchar JNICALL JniGameObjectGetKeyAscii(JNIEnv*, jclass, jint dikCode) {
    // SRC: ChromeEngine2.c:9363-9381 (FUN_10002540)
#ifdef _WIN32
    const UINT uVirtKey = MapVirtualKeyA(static_cast<UINT>(dikCode), MAPVK_VSC_TO_VK);
    BYTE keyState[256] = {};
    if (GetKeyboardState(keyState)) {
        WORD outChar = 0;
        if (ToAscii(uVirtKey, 0, keyState, &outChar, 0) == 1) {
            return static_cast<jchar>(outChar & 0xFFu);
        }
    }
#endif
    return 0;
}

jstring JNICALL JniGameObjectTextToUpperCase(JNIEnv* env, jclass, jstring input) {
    std::string s = JStringToStdString(env, input);
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return StdStringToJString(env, s);
}

// ============================================================================
// 3. ParseKeyword native implementations
// ============================================================================

jstring JNICALL JniParseKeywordGetName(JNIEnv* env, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return StdStringToJString(env, "");
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode) {
        return StdStringToJString(env, "");
    }
    return StdStringToJString(env, node->scriptNode->name);
}

jboolean JNICALL JniParseKeywordEquals(JNIEnv* env, jobject thiz, jstring other) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || other == nullptr) {
        return JNI_FALSE;
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode) {
        return JNI_FALSE;
    }
    const std::string cmp = JStringToStdString(env, other);
    return node->scriptNode->NameEquals(cmp) ? JNI_TRUE : JNI_FALSE;
}

jobject JNICALL JniParseKeywordGetChild(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return nullptr;
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->firstChild) {
        return nullptr;
    }
    return static_cast<jobject>(b->CreateJavaParseKeyword(node->firstChild->handleId));
}

jobject JNICALL JniParseKeywordGetNext(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) {
        return nullptr;
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->nextSibling) {
        return nullptr;
    }
    return static_cast<jobject>(b->CreateJavaParseKeyword(node->nextSibling->handleId));
}

jstring JNICALL JniParseKeywordGetSParam(JNIEnv* env, jobject thiz, jint index) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || index < 0) {
        return StdStringToJString(env, "");
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode || static_cast<size_t>(index) >= node->scriptNode->params.size()) {
        return StdStringToJString(env, "");
    }
    const auto& param = node->scriptNode->params[static_cast<size_t>(index)];
    if (param.type == chrome::script::ScriptParamType::String) {
        return StdStringToJString(env, param.AsString());
    }
    if (param.type == chrome::script::ScriptParamType::Int) {
        return StdStringToJString(env, std::to_string(param.AsInt()));
    }
    return StdStringToJString(env, std::to_string(param.AsFloat()));
}

jstring JNICALL JniParseKeywordGetSParamLocalized(JNIEnv* env, jobject thiz, jint index) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || index < 0) {
        return StdStringToJString(env, "");
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode || static_cast<size_t>(index) >= node->scriptNode->params.size()) {
        return StdStringToJString(env, "");
    }
    const auto& param = node->scriptNode->params[static_cast<size_t>(index)];
    if (param.type == chrome::script::ScriptParamType::String) {
        return StdStringToJString(env, b->LocalizeString(param.AsString()));
    }
    return JniParseKeywordGetSParam(env, thiz, index);
}

jint JNICALL JniParseKeywordGetIParam(JNIEnv*, jobject thiz, jint index) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || index < 0) {
        return 0;
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode || static_cast<size_t>(index) >= node->scriptNode->params.size()) {
        return 0;
    }
    const auto& param = node->scriptNode->params[static_cast<size_t>(index)];
    if (param.type == chrome::script::ScriptParamType::Int) {
        return param.AsInt();
    }
    if (param.type == chrome::script::ScriptParamType::Float) {
        return static_cast<jint>(param.AsFloat());
    }
    return 0;
}

jfloat JNICALL JniParseKeywordGetFParam(JNIEnv*, jobject thiz, jint index) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || index < 0) {
        return 0.0f;
    }
    auto* node = b->FindParseNode(b->ReadParseNodeIdFromJava(thiz));
    if (!node || !node->scriptNode || static_cast<size_t>(index) >= node->scriptNode->params.size()) {
        return 0.0f;
    }
    const auto& param = node->scriptNode->params[static_cast<size_t>(index)];
    if (param.type == chrome::script::ScriptParamType::Float) {
        return param.AsFloat();
    }
    if (param.type == chrome::script::ScriptParamType::Int) {
        return static_cast<jfloat>(param.AsInt());
    }
    return 0.0f;
}

void JNICALL JniParseKeywordDelete(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DestroyParseTree(b->ReadParseNodeIdFromJava(thiz));
    }
}


// ============================================================================
// 6. Text localization native implementations (called by ControlLoadSave in OnPreInitialize)
// SRC: JavaChromeEngine/Text.java (RE-024)
// ============================================================================

jboolean JNICALL JniTextFromFile(JNIEnv* env, jclass, jstring filePath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !filePath) return JNI_FALSE;
    std::string err;
    const std::filesystem::path resolved = b->ResolveGamePath(JStringToStdString(env, filePath));
    return b->LoadLocalizedStrings(resolved, err) ? JNI_TRUE : JNI_FALSE;
}

jstring JNICALL JniTextGet(JNIEnv* env, jclass, jstring key) {
    // SRC: JavaChromeEngine/Text.java:10-25 (direct key lookup + &KEY& token expansion)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !key) return StdStringToJString(env, "");
    return StdStringToJString(env, b->GetLocalizedText(JStringToStdString(env, key)));
}

jboolean JNICALL JniTextUnloadFromFile(JNIEnv*, jclass, jstring) {
    CHROME_STUB("Text::UnloadFromFile");
    return JNI_TRUE;
}

} // namespace

bool RuntimeJniBridge::RegisterCoreGameObjectNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    static const JNINativeMethod kGameMethods[] = {
        // SRC: JavaChromeEngine/Game.java:1-498, ChromeEngine2.c:240200 (FUN_101d0f90)
        {const_cast<char*>("SetScreenParams"), const_cast<char*>("(IIII)V"), reinterpret_cast<void*>(&JniGameSetScreenParams)},
        {const_cast<char*>("SetGameName"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameSetGameName)},
        {const_cast<char*>("GoDedicatedServer"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameGoDedicatedServer)},
        {const_cast<char*>("IsGameInEditor"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameIsGameInEditor)},
        {const_cast<char*>("SetLoadingOnCreatePercentage"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniGameSetLoadingOnCreatePercentage)},
        {const_cast<char*>("TimersStop"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameTimersStop)},
        {const_cast<char*>("TimersStart"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameTimersStart)},
        {const_cast<char*>("TimersDefaultFrozen"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameTimersDefaultFrozen)},
        {const_cast<char*>("DisableGF3Warning"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameDisableGF3Warning)},
        {const_cast<char*>("SetScreenshotSlices"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameSetScreenshotSlices)},
        {const_cast<char*>("EnableRecordingAVI"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniGameEnableRecordingAVI)},
        {const_cast<char*>("EnableInputRecording"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniGameEnableInputRecording)},
        {const_cast<char*>("EnableInputPlaying"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniGameEnableInputPlaying)},
        {const_cast<char*>("EnableConstantGrain"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniGameEnableConstantGrain)},
        {const_cast<char*>("TakeScreenshot"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameTakeScreenshot0)},
        {const_cast<char*>("TakeScreenshot"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameTakeScreenshot1)},
    };
    if (!RegisterClassNatives(env, "Game", kGameMethods, std::size(kGameMethods), outError)) {
        return false;
    }

    static const JNINativeMethod kGameObjectMethods[] = {
        {const_cast<char*>("LoadModule"), const_cast<char*>("(Ljava/lang/String;)LModule;"), reinterpret_cast<void*>(&JniGameObjectLoadModule)},
        {const_cast<char*>("CreateObject"), const_cast<char*>("(Ljava/lang/String;)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObject)},
        {const_cast<char*>("CreateObjectLocal"), const_cast<char*>("(Ljava/lang/String;)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectLocal)},
        {const_cast<char*>("CreateObjectNoInit"), const_cast<char*>("(Ljava/lang/String;)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectNoInit)},
        {const_cast<char*>("CreateObjectNoInit"), const_cast<char*>("(Ljava/lang/String;I)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectNoInitId)},
        {const_cast<char*>("CreateObjectNet"), const_cast<char*>("(Ljava/lang/String;I)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectNetS)},
        {const_cast<char*>("CreateObjectNet"), const_cast<char*>("(II)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectNetI)},
        {const_cast<char*>("CreateObjectNoInitNet"), const_cast<char*>("(Ljava/lang/String;I)LGameObject;"), reinterpret_cast<void*>(&JniGameObjectCreateObjectNoInitNet)},
        {const_cast<char*>("GetModule"), const_cast<char*>("()LModule;"), reinterpret_cast<void*>(&JniGameObjectGetModule)},
        {const_cast<char*>("ParseFile"), const_cast<char*>("(Ljava/lang/String;)LParseKeyword;"), reinterpret_cast<void*>(&JniGameObjectParseFile)},
        {const_cast<char*>("ParseFileDef"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)LParseKeyword;"), reinterpret_cast<void*>(&JniGameObjectParseFileDef)},
        {const_cast<char*>("ForceRender"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectForceRender)},
        {const_cast<char*>("SetRenderSpritesOnly"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetRenderSpritesOnly)},
        {const_cast<char*>("ExitGame"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectExitGame)},
        {const_cast<char*>("SetName"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectSetName)},
        {const_cast<char*>("GetName"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetName)},
        {const_cast<char*>("GetKeyState"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGameObjectGetKeyState)},
        {const_cast<char*>("RegisterKeyRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterKeyRequest)},
        {const_cast<char*>("UnregisterKeyRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnregisterKeyRequest)},
        {const_cast<char*>("RegisterMouseButtonRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterMouseButtonRequest)},
        {const_cast<char*>("UnregisterMouseButtonRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnregisterMouseButtonRequest)},
        {const_cast<char*>("RegisterCallMethod"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectRegisterCallMethod)},
        {const_cast<char*>("CallOnFrameEnd"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectCallOnFrameEnd)},
        {const_cast<char*>("CallOnFrameEnd"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectCallOnFrameEndId)},
        {const_cast<char*>("CallMethodIn"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodIn)},
        {const_cast<char*>("CallMethodIn"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodInId)},
        {const_cast<char*>("CallMethodInMinMax"), const_cast<char*>("(Ljava/lang/String;FF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodInMinMax)},
        {const_cast<char*>("CallMethodInMinMax"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodInMinMaxId)},
        {const_cast<char*>("CallMethodEvery"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEverySF)},
        {const_cast<char*>("CallMethodEvery"), const_cast<char*>("(Ljava/lang/String;FF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEverySFF)},
        {const_cast<char*>("CallMethodEvery"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryIF)},
        {const_cast<char*>("CallMethodEvery"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryIFF)},
        {const_cast<char*>("CallMethodEveryMinMax"), const_cast<char*>("(Ljava/lang/String;FF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryMinMaxSFF)},
        {const_cast<char*>("CallMethodEveryMinMax"), const_cast<char*>("(Ljava/lang/String;FFF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryMinMaxSFFF)},
        {const_cast<char*>("CallMethodEveryMinMax"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryMinMaxIFF)},
        {const_cast<char*>("CallMethodEveryMinMax"), const_cast<char*>("(IFFF)V"), reinterpret_cast<void*>(&JniGameObjectCallMethodEveryMinMaxIFFF)},
        {const_cast<char*>("DisableCallMethod"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectDisableCallMethodS)},
        {const_cast<char*>("DisableCallMethod"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectDisableCallMethodI)},
        {const_cast<char*>("DisableCallMethods"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectDisableCallMethods)},
        {const_cast<char*>("EnableCallMethods"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectEnableCallMethods)},
        {const_cast<char*>("FreezeCallMethods"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectFreezeCallMethods)},
        {const_cast<char*>("UnfreezeCallMethods"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnfreezeCallMethods)},
        {const_cast<char*>("FreezeCallMethod"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectFreezeCallMethodI)},
        {const_cast<char*>("UnfreezeCallMethod"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectUnfreezeCallMethodI)},
        {const_cast<char*>("Log"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLog)},
        {const_cast<char*>("LogR"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLogR)},
        {const_cast<char*>("LogD"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLogD)},
        {const_cast<char*>("LogDL"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLogDL)},
        {const_cast<char*>("LogLine"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLogLine)},
        {const_cast<char*>("CrashLog"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectCrashLog)},
        {const_cast<char*>("GetTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetTime)},
        {const_cast<char*>("SetDefaultClipping"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniGameObjectSetDefaultClipping)},
        {const_cast<char*>("SetStateNew"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectSetStateNew)},
        {const_cast<char*>("StateChanged"), const_cast<char*>("(LState;)V"), reinterpret_cast<void*>(&JniGameObjectStateChanged)},
        {const_cast<char*>("IgnoreHandler"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectIgnoreHandler)},
        {const_cast<char*>("SetDefaultSoundRanges"), const_cast<char*>("(FF)Z"), reinterpret_cast<void*>(&JniGameObjectSetDefaultSoundRanges)},
        {const_cast<char*>("LoadSoundTemplates"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectLoadSoundTemplates)},
        {const_cast<char*>("ForceNoEAX"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectForceNoEAX)},
        {const_cast<char*>("GetSelectedNetworkInterface"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetSelectedNetworkInterface)},
        {const_cast<char*>("ProfileAdd"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectProfileAdd)},
        {const_cast<char*>("ProfileBegin"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectProfileBegin)},
        {const_cast<char*>("ProfileEnd"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniGameObjectProfileEnd)},
        {const_cast<char*>("ClearInputQueue"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectClearInputQueue)},
        {const_cast<char*>("GetObjectsOfClass"), const_cast<char*>("(Ljava/lang/String;)[LGameObject;"), reinterpret_cast<void*>(&JniGameObjectGetObjectsOfClass)},
        {const_cast<char*>("GetObjectsFromClass"), const_cast<char*>("(Ljava/lang/String;)[LGameObject;"), reinterpret_cast<void*>(&JniGameObjectGetObjectsFromClass)},
        {const_cast<char*>("GetObjectsFromClassModule"), const_cast<char*>("(Ljava/lang/String;LModule;)[LGameObject;"), reinterpret_cast<void*>(&JniGameObjectGetObjectsFromClassModule)},
        {const_cast<char*>("PlayMovie"), const_cast<char*>("(Ljava/lang/String;ZZ)Z"), reinterpret_cast<void*>(&JniGameObjectPlayMovie)},
        {const_cast<char*>("PlayMovieNoStop"), const_cast<char*>("(Ljava/lang/String;ZZ)Z"), reinterpret_cast<void*>(&JniGameObjectPlayMovieNoStop)},
        {const_cast<char*>("StopMovie"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopMovie)},
        {const_cast<char*>("StopMovieUpdateToEnd"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopMovieUpdateToEnd)},
        {const_cast<char*>("PauseMovie"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectPauseMovie)},
        {const_cast<char*>("IsMoviePlaying"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsMoviePlaying)},
        {const_cast<char*>("GetMovieLength"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniGameObjectGetMovieLength)},
        {const_cast<char*>("SetMovieView"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetMovieView)},
        {const_cast<char*>("EvaluateExpression"), const_cast<char*>("(LScript;)I"), reinterpret_cast<void*>(&JniGameObjectEvaluateExpression)},
        {const_cast<char*>("GetVariableValue"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGameObjectGetVariableValue)},
        {const_cast<char*>("SetVariableValue"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniGameObjectSetVariableValue)},
        // RE-024 section 4.4 startup-critical GameObject natives
        // SRC: ChromeEngine2.c:240737-241177, JavaChromeEngine/GameObject.java
        {const_cast<char*>("GetScreenWidth"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetScreenWidth)},
        {const_cast<char*>("GetScreenHeight"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetScreenHeight)},
        {const_cast<char*>("IsDedicatedServer"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsDedicatedServer)},
        {const_cast<char*>("GetLastSimTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetLastSimTime)},
        {const_cast<char*>("GetLastRenderTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetLastRenderTime)},
        {const_cast<char*>("GetLastFrameTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetLastFrameTime)},
        {const_cast<char*>("GetAbsoluteTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetAbsoluteTime)},
        {const_cast<char*>("SetLowestDisplayFreq"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetLowestDisplayFreq)},
        {const_cast<char*>("SetSafeMode"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSetSafeMode)},
        {const_cast<char*>("SetMaxTimerUpdate"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetMaxTimerUpdate)},
        {const_cast<char*>("SetGlobalTimerSpeedUp"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniGameObjectSetGlobalTimerSpeedUp)},
        {const_cast<char*>("SetDefaultLightColor"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniGameObjectSetDefaultLightColor)},
        {const_cast<char*>("delete"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectDelete)},
        {const_cast<char*>("StartAVIRecording"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStartAVIRecording)},
        {const_cast<char*>("StopAVIRecording"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopAVIRecording)},
        {const_cast<char*>("StartInputRecording"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectStartInputRecording)},
        {const_cast<char*>("StopInputRecording"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopInputRecording)},
        {const_cast<char*>("StartInputPlaying"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectStartInputPlaying)},
        {const_cast<char*>("StopInputPlaying"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectStopInputPlaying)},
        {const_cast<char*>("CDIsInitialized"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectCDIsInitialized)},
        {const_cast<char*>("CDInitialize"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectCDInitialize)},
        {const_cast<char*>("CDPlayGroup"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectCDPlayGroup)},
        {const_cast<char*>("CDStop"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectCDStop)},
        {const_cast<char*>("CDPause"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectCDPause)},
        {const_cast<char*>("GetAudioCDVolume"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetAudioCDVolume)},
        {const_cast<char*>("GetLocale"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetLocale)},
        {const_cast<char*>("GetKeyAscii"), const_cast<char*>("(I)C"), reinterpret_cast<void*>(&JniGameObjectGetKeyAscii)},
        {const_cast<char*>("TextToUpperCase"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectTextToUpperCase)},
    };
    if (!RegisterClassNatives(env, "GameObject", kGameObjectMethods, std::size(kGameObjectMethods), outError)) {
        return false;
    }

    static const JNINativeMethod kParseKeywordMethods[] = {
        {const_cast<char*>("GetName"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniParseKeywordGetName)},
        {const_cast<char*>("Equals"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniParseKeywordEquals)},
        {const_cast<char*>("GetChild"), const_cast<char*>("()LParseKeyword;"), reinterpret_cast<void*>(&JniParseKeywordGetChild)},
        {const_cast<char*>("GetNext"), const_cast<char*>("()LParseKeyword;"), reinterpret_cast<void*>(&JniParseKeywordGetNext)},
        {const_cast<char*>("GetSParam"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniParseKeywordGetSParam)},
        {const_cast<char*>("GetSParamLocalized"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniParseKeywordGetSParamLocalized)},
        {const_cast<char*>("GetIParam"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniParseKeywordGetIParam)},
        {const_cast<char*>("GetFParam"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniParseKeywordGetFParam)},
        {const_cast<char*>("delete"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniParseKeywordDelete)},
    };
    if (!RegisterClassNatives(env, "ParseKeyword", kParseKeywordMethods, std::size(kParseKeywordMethods), outError)) {
        return false;
    }


    static const JNINativeMethod kTextMethods[] = {
        // SRC: JavaChromeEngine/Text.java (RE-024)
        {const_cast<char*>("FromFile"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniTextFromFile)},
        {const_cast<char*>("Get"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), reinterpret_cast<void*>(&JniTextGet)},
        {const_cast<char*>("UnloadFromFile"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniTextUnloadFromFile)},
    };
    if (!RegisterClassNatives(env, "Text", kTextMethods, std::size(kTextMethods), outError)) {
        return false;
    }

    return true;
}

} // namespace chrome::jvm
