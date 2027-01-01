#include "jvm/jni_bridge.h"

#include "assets/font_decoder.h"
#include "assets/texture_decoder.h"
#include "core/diagnostics.h"

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

// SRC: JavaChromeEngine/Menu/ESpriteText.java:1-29 (RE-026)
constexpr int32_t kSpriteTextVertTop = 0x1;
constexpr int32_t kSpriteTextVertMiddle = 0x2;
constexpr int32_t kSpriteTextVertBottom = 0x4;
constexpr int32_t kSpriteTextHorizLeft = 0x10;
constexpr int32_t kSpriteTextHorizMiddle = 0x20;
constexpr int32_t kSpriteTextHorizRight = 0x40;
constexpr int32_t kSpriteTextMultiline = 0x100;

// SRC: JavaChromeEngine/Enums/EBlendingModes.java:1-31 (RE-026)
// S_BSRC_SRC_ALPHA (0x0300) | S_BDST_ONE_MINUS_SRC_ALPHA (0x6000) = 0x6300
constexpr int32_t kBlendMix = 0x6300;
constexpr int32_t kBlendAdd = 0x1100;
constexpr int32_t kBlendSaturate = 0x1300;
constexpr int32_t kBlendMul = 0x2500;

// SRC: JavaChromeEngine/Enums/EMouse.java (RE-004 / RE-026)
constexpr int32_t kMouseButtonBase = 0xF000;

constexpr float kPi = 3.14159265358979323846f;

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

jstring StdToJString(JNIEnv* env, const std::string& s) {
    if (env == nullptr) {
        return nullptr;
    }
    return env->NewStringUTF(s.c_str());
}

std::string TrimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool RegisterClassNativesUi(JNIEnv* env,
                            const char* className,
                            const JNINativeMethod* methods,
                            size_t count,
                            std::string& outError) {
    jclass cls = env->FindClass(className);
    if (cls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        outError = std::string("JNI FindClass('") + className + "') failed.";
        return false;
    }
    const jint res = env->RegisterNatives(cls, methods, static_cast<jint>(count));
    env->DeleteLocalRef(cls);
    if (res != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        outError = std::string("JNI RegisterNatives('") + className + "') failed with code " + std::to_string(res);
        return false;
    }
    return true;
}

const RuntimeSpriteTextureEntry* FindSpriteTexture(const RuntimeSprite& spr, int32_t texId) {
    if (texId <= 0) {
        return nullptr;
    }
    for (const auto& tex : spr.textures) {
        if (tex.texId == texId) {
            return &tex;
        }
    }
    return nullptr;
}

bool PointInSpriteAabb(const RuntimeSprite& spr, float x, float y) {
    // SRC: ChromeEngine2.c:118306-118390 (CSprite hit-test AABB [posX, posX+sizeX] x [posY, posY+sizeY])
    return x >= spr.pos[0] && x <= spr.pos[0] + spr.size[0] &&
           y >= spr.pos[1] && y <= spr.pos[1] + spr.size[1];
}

void ApplyBlendingToQuad(const RuntimeSprite& spr, chrome::renderer::VulkanHudQuad& q) {
    // SRC: JavaChromeEngine/Enums/EBlendingModes.java:24-27, Menu/Sprite.java:440,481,
    //      Data/materials/sprites/sprite_blend_mul_wrap.mat:31 (dest_color, zero),
    //      Data/materials/sprites/sprite_blend_add_walpha.mat:31 (src_alpha, one),
    //      Data/materials/sprites/sprite_blend_add.mat:31 (one, one)
    const std::string matLower = ToLowerAscii(spr.spriteMaterial);
    q.additive_blend = false;
    q.additive_one_one = false;
    q.multiply_blend = false;
    if (spr.blendingMode == kBlendMul ||
        matLower.find("sprite_blend_mul") != std::string::npos ||
        matLower.find("blend_mul") != std::string::npos) {
        q.multiply_blend = true;
    } else if (spr.blendingMode == kBlendSaturate ||
               matLower.find("sprite_blend_add_walpha") != std::string::npos) {
        q.additive_blend = true;
    } else if (spr.blendingMode == kBlendAdd ||
               matLower.find("sprite_blend_add") != std::string::npos ||
               matLower.find("blend_add") != std::string::npos) {
        q.additive_one_one = true;
    }
    // Otherwise kBlendMix (0x6300) — standard Alpha blend (EBlendingModes.java:24)
}

// Helper to invoke a method on a Java Sprite/GameObject with state-aware dispatch
// SRC: ChromeEngine2.c:78298 (FUN_1009ffc0), 118328-118525 (RE-026)
bool InvokeCallbackFF(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, const char* methodName, float x, float y) {
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, methodName, "(FF)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid, static_cast<jfloat>(x), static_cast<jfloat>(y));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException(methodName);
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

bool InvokeCallbackFFI(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, const char* methodName, float x, float y, int32_t flags) {
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, methodName, "(FFI)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid, static_cast<jfloat>(x), static_cast<jfloat>(y), static_cast<jint>(flags));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException(methodName);
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

bool InvokeCallbackIC(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, const char* methodName, int32_t key, uint16_t ch) {
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, methodName, "(IC)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid, static_cast<jint>(key), static_cast<jchar>(ch));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException(methodName);
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

bool InvokeCallbackII(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, const char* methodName, int32_t a, int32_t c) {
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, methodName, "(II)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid, static_cast<jint>(a), static_cast<jint>(c));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException(methodName);
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

bool InvokeCallbackOnInputKey(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, int32_t key, bool pressed, uint16_t ascii) {
    // SRC: JavaChromeEngine/GameObject.java:1479, JavaChromeGame/Menu/Intro/MovieModule.java:161 (OnInputKey(IZC)V)
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find("OnInputKey") != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, "OnInputKey", "(IZC)V");
        if (mid != nullptr && env->ExceptionCheck() != JNI_TRUE) {
            env->DeleteLocalRef(cls);
            env->CallVoidMethod(target, mid,
                                static_cast<jint>(key),
                                static_cast<jboolean>(pressed ? JNI_TRUE : JNI_FALSE),
                                static_cast<jchar>(ascii));
            if (env->ExceptionCheck() == JNI_TRUE) {
                b->RecordException("OnInputKey");
            }
            return true;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        mid = env->GetMethodID(cls, "OnInputKey", "(III)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid,
                            static_cast<jint>(key),
                            static_cast<jint>(pressed ? 1 : 0),
                            static_cast<jint>(ascii));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException("OnInputKey");
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

bool InvokeCallbackIII(JNIEnv* env, RuntimeJniBridge* b, uint32_t objHandle, const char* methodName, int32_t a, int32_t c, int32_t d) {
    auto* obj = b->FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    if (obj->ignoredHandlers.find(methodName) != obj->ignoredHandlers.end()) {
        return false;
    }
    auto tryCall = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, methodName, "(III)V");
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(target, mid, static_cast<jint>(a), static_cast<jint>(c), static_cast<jint>(d));
        if (env->ExceptionCheck() == JNI_TRUE) {
            b->RecordException(methodName);
        }
        return true;
    };
    if (obj->currentStateGlobalRef && tryCall(static_cast<jobject>(obj->currentStateGlobalRef))) {
        return true;
    }
    return tryCall(static_cast<jobject>(obj->javaGlobalRef));
}

// ============================================================================
// JNI Trampolines: Sprite (65 native methods)
// SRC: JavaChromeEngine/Menu/Sprite.java:1-483 (RE-026 section 4.1)
// ============================================================================

jboolean JNICALL JniSpriteHasTexture(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:11
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->activeTextureId > 0 ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

jboolean JNICALL JniSpriteIsVisible(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:23
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->visible ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

jboolean JNICALL JniSpriteIsActuallyVisible(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:27
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->IsSpriteActuallyVisible(b->ReadThisIdFromJava(thiz)) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteShow(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:33
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            const bool changed = !spr->visible;
            spr->visible = true;
            if (changed && (!spr->text.empty() || spr->frameMode)) {
                std::string snippet = spr->text.substr(0, 64);
                for (char& c : snippet) {
                    if (c == '\n' || c == '\r') c = ' ';
                }
                chrome::diag::RecordEvent(
                    "HudVis",
                    "Show h=" + std::to_string(spr->handleId) + " class=" + spr->className +
                        " frame=" + (spr->frameMode ? "1" : "0") + " text=\"" + snippet + "\"");
            }
        }
    }
}

void JNICALL JniSpriteCallOnFrameWhileHidden(JNIEnv*, jobject thiz, jboolean call) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:37
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->callOnFrameWhileHidden = (call == JNI_TRUE);
        }
    }
}

void JNICALL JniSpriteHide(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:43
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            const bool changed = spr->visible;
            spr->visible = false;
            if (changed && (!spr->text.empty() || spr->frameMode)) {
                std::string snippet = spr->text.substr(0, 64);
                for (char& c : snippet) {
                    if (c == '\n' || c == '\r') c = ' ';
                }
                chrome::diag::RecordEvent(
                    "HudVis",
                    "Hide h=" + std::to_string(spr->handleId) + " class=" + spr->className +
                        " frame=" + (spr->frameMode ? "1" : "0") + " text=\"" + snippet + "\"");
            }
        }
    }
}

jobject JNICALL JniSpriteGetPos(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:49
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return static_cast<jobject>(b->CreateJavaVector(spr->pos[0], spr->pos[1], spr->pos[2]));
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

void JNICALL JniSpriteSetRotation(JNIEnv*, jobject thiz, jfloat deg) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:55, ChromeEngine2.c:117992
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->rotationDeg = deg;
        }
    }
}

jfloat JNICALL JniSpriteGetRotation(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:60
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->rotationDeg;
        }
    }
    return 0.0f;
}

void JNICALL JniSpriteSetPos(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:66, ChromeEngine2.c:117746 (FUN_100fe970)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        if (b->ReadJavaVector(vecObj, v)) {
            b->SetSpritePos(b->ReadThisIdFromJava(thiz), v[0], v[1], v[2]);
        }
    }
}

void JNICALL JniSpriteSetRelativePos(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:73
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        if (b->ReadJavaVector(vecObj, v)) {
            b->SetSpriteRelativePos(b->ReadThisIdFromJava(thiz), v[0], v[1], v[2]);
        }
    }
}

void JNICALL JniSpriteSetSize(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:79
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            b->ReadJavaVector(vecObj, spr->size);
        }
    }
}

jobject JNICALL JniSpriteGetSize(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:95
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return static_cast<jobject>(b->CreateJavaVector(spr->size[0], spr->size[1], spr->size[2]));
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

void JNICALL JniSpriteAddChild(JNIEnv*, jobject thiz, jobject child) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:102, ChromeEngine2.c:117655 (FUN_100fe870)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && child) {
        b->AddSpriteChild(b->ReadThisIdFromJava(thiz), b->ReadThisIdFromJava(child));
    }
}

void JNICALL JniSpriteDetachFromParent(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:107
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DetachSpriteFromParent(b->ReadThisIdFromJava(thiz));
    }
}

jint JNICALL JniSpriteAddTexture1(JNIEnv* env, jobject thiz, jstring path) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:120, MenuNew/UITexture.java:5,64
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return b->AddSpriteTexture(*spr, JStringToStd(env, path), true, false, 0);
        }
    }
    return 0;
}

jint JNICALL JniSpriteAddTexture3(JNIEnv* env, jobject thiz, jstring path, jboolean clamp, jboolean filter) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:129, MenuNew/UITexture.java:64
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return b->AddSpriteTexture(*spr, JStringToStd(env, path), clamp == JNI_TRUE, filter == JNI_TRUE, 0);
        }
    }
    return 0;
}

jint JNICALL JniSpriteAddTexture4(JNIEnv* env, jobject thiz, jstring path, jboolean clamp, jboolean filter, jint quality) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:139, MenuNew/UITexture.java:64
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return b->AddSpriteTexture(*spr, JStringToStd(env, path), clamp == JNI_TRUE, filter == JNI_TRUE, quality);
        }
    }
    return 0;
}

jboolean JNICALL JniSpriteSetBackground(JNIEnv* env, jobject thiz, jstring path) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:146
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            const std::string raw = TrimWhitespace(JStringToStd(env, path));
            spr->backgroundPath = raw;
            const std::filesystem::path resolved = b->ResolveTexturePath(raw);
            std::error_code ec;
            if (!resolved.empty() && std::filesystem::exists(resolved, ec)) {
                chrome::assets::RuntimeTexture tex;
                std::string err;
                if (chrome::assets::LoadImageFile(resolved, tex, err)) {
                    spr->backgroundWidth = static_cast<int32_t>(tex.width);
                    spr->backgroundHeight = static_cast<int32_t>(tex.height);
                    return JNI_TRUE;
                }
            }
            return !raw.empty() ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteReleaseBackground(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:152
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->backgroundPath.clear();
            spr->backgroundWidth = 0;
            spr->backgroundHeight = 0;
            spr->backgroundMaterialBinding = 0;
        }
    }
}

void JNICALL JniSpriteSetBackgroundAlpha(JNIEnv*, jobject thiz, jfloat alpha) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:158
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->backgroundAlpha = alpha;
        }
    }
}

jfloat JNICALL JniSpriteGetBackgroundAlpha(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:163
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->backgroundAlpha;
        }
    }
    return 1.0f;
}

jint JNICALL JniSpriteGetBackgroundWidth(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:169
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->backgroundWidth;
        }
    }
    return 0;
}

jint JNICALL JniSpriteGetBackgroundHeight(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:174
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->backgroundHeight;
        }
    }
    return 0;
}

jboolean JNICALL JniSpriteSetTexture(JNIEnv*, jobject thiz, jint texId, jobject rectObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:183, MenuNew/UITexture.java:5,64,
    //      ChromeEngine2.c:118798-118824 (FUN_10100540), MenuNew/UICursor.java:141,162
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || texId <= 0) {
        return JNI_FALSE;
    }
    auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz));
    if (!spr || b->ResolveSpriteTexture(*spr, texId) == nullptr) {
        return JNI_FALSE;
    }
    spr->frameMode = false;
    if (spr->activeTextureId != texId) {
        spr->activeTextureId = texId;
        spr->maskedMaterialBinding = 0;
    }
    if (rectObj != nullptr) {
        b->ReadJavaRect(rectObj, spr->texRect);
    } else {
        spr->texRect[0] = 0.0f;
        spr->texRect[1] = 0.0f;
        spr->texRect[2] = 1.0f;
        spr->texRect[3] = 1.0f;
    }
    return JNI_TRUE;
}

void JNICALL JniSpriteSetTextureCoords(JNIEnv*, jobject thiz, jobject rectObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:190
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && rectObj) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->frameMode = false;
            b->ReadJavaRect(rectObj, spr->texRect);
        }
    }
}

jboolean JNICALL JniSpriteSetFrameTexture(JNIEnv*, jobject thiz, jint texId, jobject rectObj, jint cornerW, jint cornerH) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:199, ChromeEngine2.c:118110, 118798-118824 (FUN_10100540)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || texId <= 0) {
        return JNI_FALSE;
    }
    auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz));
    if (!spr || b->ResolveSpriteTexture(*spr, texId) == nullptr) {
        return JNI_FALSE;
    }
    spr->frameMode = true;
    if (spr->activeTextureId != texId) {
        spr->activeTextureId = texId;
        spr->maskedMaterialBinding = 0;
    }
    spr->frameCornerW = cornerW;
    spr->frameCornerH = cornerH;
    if (rectObj != nullptr) {
        b->ReadJavaRect(rectObj, spr->texRect);
    } else {
        spr->texRect[0] = 0.0f;
        spr->texRect[1] = 0.0f;
        spr->texRect[2] = 1.0f;
        spr->texRect[3] = 1.0f;
    }
    return JNI_TRUE;
}

void JNICALL JniSpriteSetFrameTextureCoords(JNIEnv*, jobject thiz, jobject rectObj, jint cornerW, jint cornerH) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:207, ChromeEngine2.c:118110
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->frameMode = true;
            spr->frameCornerW = cornerW;
            spr->frameCornerH = cornerH;
            if (rectObj != nullptr) {
                b->ReadJavaRect(rectObj, spr->texRect);
            }
        }
    }
}

void JNICALL JniSpriteSetNoTexture(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:213
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->activeTextureId = 0;
            spr->maskedMaterialBinding = 0;
            spr->frameMode = false;
        }
    }
}

void JNICALL JniSpriteReleaseTexture(JNIEnv*, jobject thiz, jint texId) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:221
    if (texId <= 0) {
        return;
    }
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            if (spr->activeTextureId == texId) {
                spr->activeTextureId = 0;
                spr->maskedMaterialBinding = 0;
                spr->frameMode = false;
            }
            if (spr->activeMaskId == texId) {
                spr->activeMaskId = 0;
                spr->maskedMaterialBinding = 0;
            }
            spr->textures.erase(
                std::remove_if(spr->textures.begin(), spr->textures.end(),
                               [texId](const RuntimeSpriteTextureEntry& e) { return e.texId == texId; }),
                spr->textures.end());
            b->ReleaseGlobalSpriteTexture(texId);
        }
    }
}

jfloat JNICALL JniSpriteGetTextureWidth(JNIEnv*, jobject thiz, jint texId) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:227, ChromeEngine2.c:118798-118824 (FUN_10100540)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            if (const auto* tex = b->ResolveSpriteTexture(*spr, texId)) {
                return static_cast<jfloat>(tex->width);
            }
        }
    }
    return 0.0f;
}

jfloat JNICALL JniSpriteGetTextureHeight(JNIEnv*, jobject thiz, jint texId) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:233, ChromeEngine2.c:118798-118824 (FUN_10100540)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            if (const auto* tex = b->ResolveSpriteTexture(*spr, texId)) {
                return static_cast<jfloat>(tex->height);
            }
        }
    }
    return 0.0f;
}

void JNICALL JniSpriteProcessKb(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:239, ChromeEngine2.c:118515
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->processKb = (v == JNI_TRUE);
        }
    }
}

jboolean JNICALL JniSpriteProcessingKb(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:244
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->processKb ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteProcessMouse(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:250, ChromeEngine2.c:118306
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->processMouse = (v == JNI_TRUE);
        }
    }
}

jboolean JNICALL JniSpriteProcessingMouse(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:255
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->processMouse ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteProcessJoy(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:261
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->processJoy = (v == JNI_TRUE);
        }
    }
}

jboolean JNICALL JniSpriteProcessingJoy(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:266
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->processJoy ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteMoveTop(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:277, ChromeEngine2.c:120896 (FUN_10108e00)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->MoveSpriteTop(b->ReadThisIdFromJava(thiz));
    }
}

jboolean JNICALL JniSpriteSetFont(JNIEnv* env, jobject thiz, jstring fontId) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:284
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && fontId) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            const std::string id = JStringToStd(env, fontId);
            spr->fontId = id;
            return b->FindLoadedFont(id) != nullptr ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

jstring JNICALL JniSpriteGetFont(JNIEnv* env, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:289
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return StdToJString(env, spr->fontId);
        }
    }
    return StdToJString(env, "");
}

void JNICALL JniSpriteSetFontScale(JNIEnv*, jobject thiz, jfloat scale) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:294
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->fontScale = (scale > 0.0f) ? scale : 1.0f;
        }
    }
}

jfloat JNICALL JniSpriteGetFontScale(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:299
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->fontScale;
        }
    }
    return 1.0f;
}

void JNICALL JniSpriteSetFontCharactersShiftV(JNIEnv*, jobject thiz, jfloat shift) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:305
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->fontCharsShiftV = shift;
        }
    }
}

void JNICALL JniSpriteDisplayText(JNIEnv* env, jobject thiz, jstring text) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:314, ChromeEngine2.c:116073-116112 (FUN_100fc7a0 expands &KEY& via FUN_101fe4f0(&DAT_1046e088)),
    //      code.pak (ActiveTriggerFrames.DisplayTriggerFrames / HintManager.ShowText pass raw &KEY& tokens to Sprite.DisplayText)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            std::string localized = b->LocalizeString(JStringToStd(env, text));
            if (localized != spr->text && !localized.empty()) {
                std::string snippet = localized.substr(0, 64);
                for (char& c : snippet) {
                    if (c == '\n' || c == '\r') c = ' ';
                }
                chrome::diag::RecordEvent(
                    "HudText",
                    "h=" + std::to_string(spr->handleId) + " class=" + spr->className +
                        " vis=" + (spr->visible ? "1" : "0") + " text=\"" + snippet + "\"");
            }
            spr->text = std::move(localized);
        }
    }
}

jobject JNICALL JniSpriteGetTextExtentStr(JNIEnv* env, jobject thiz, jstring text) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:320, ChromeEngine2.c:116073-116112 (FUN_100fc7a0)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            float w = 0.0f, h = 0.0f;
            b->MeasureSpriteText(*spr, b->LocalizeString(JStringToStd(env, text)), w, h);
            return static_cast<jobject>(b->CreateJavaVector(w, h, 0.0f));
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

jobject JNICALL JniSpriteGetTextExtentSelf(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:324
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            float w = 0.0f, h = 0.0f;
            b->MeasureSpriteText(*spr, spr->text, w, h);
            return static_cast<jobject>(b->CreateJavaVector(w, h, 0.0f));
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

void JNICALL JniSpriteChangeFontCharMapping(JNIEnv* env, jobject, jstring fontId, jchar ch, jboolean isLeft, jint deltaPx) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:330
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && fontId) {
        b->ChangeFontCharMapping(JStringToStd(env, fontId), static_cast<uint16_t>(ch), isLeft == JNI_TRUE, deltaPx);
    }
}

void JNICALL JniSpriteSetTextColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl, jfloat a) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:338
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->textColor[0] = r;
            spr->textColor[1] = g;
            spr->textColor[2] = bl;
            spr->textColor[3] = a;
        }
    }
}

void JNICALL JniSpriteSetAlpha(JNIEnv*, jobject thiz, jfloat alpha) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:344
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->alpha = alpha;
        }
    }
}

jfloat JNICALL JniSpriteGetAlpha(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:349
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return spr->alpha;
        }
    }
    return 1.0f;
}

void JNICALL JniSpriteSetTextPos(JNIEnv*, jobject thiz, jfloat x, jfloat y) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:355
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->textPos[0] = x;
            spr->textPos[1] = y;
        }
    }
}

jobject JNICALL JniSpriteGetTextPos(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:360
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return static_cast<jobject>(b->CreateJavaVector(spr->textPos[0], spr->textPos[1], 0.0f));
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

void JNICALL JniSpriteSetTextPosFlags(JNIEnv*, jobject thiz, jint flags) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:366, ESpriteText.java:1-29
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->textPosFlags = flags;
        }
    }
}

jobjectArray JNICALL JniSpriteGetTextLines(JNIEnv* env, jobject thiz, jstring text) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:373
    jclass strCls = env->FindClass("java/lang/String");
    if (!strCls) {
        return nullptr;
    }
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* spr = b ? b->FindSprite(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!b || !spr) {
        jobjectArray empty = env->NewObjectArray(0, strCls, nullptr);
        env->DeleteLocalRef(strCls);
        return empty;
    }
    const std::vector<std::string> lines = b->SplitSpriteTextLines(*spr, b->LocalizeString(JStringToStd(env, text)));
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(lines.size()), strCls, nullptr);
    for (size_t i = 0; i < lines.size(); ++i) {
        jstring js = StdToJString(env, lines[i]);
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), js);
        env->DeleteLocalRef(js);
    }
    env->DeleteLocalRef(strCls);
    return arr;
}

jintArray JNICALL JniSpriteGetTextBreakings(JNIEnv* env, jobject thiz, jstring text, jfloat lineSize) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:381
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* spr = b ? b->FindSprite(b->ReadThisIdFromJava(thiz)) : nullptr;
    if (!b || !spr) {
        return env->NewIntArray(0);
    }
    const std::vector<int32_t> breaks = b->ComputeSpriteTextBreakings(*spr, b->LocalizeString(JStringToStd(env, text)), lineSize);
    jintArray arr = env->NewIntArray(static_cast<jsize>(breaks.size()));
    if (!breaks.empty()) {
        env->SetIntArrayRegion(arr, 0, static_cast<jsize>(breaks.size()), reinterpret_cast<const jint*>(breaks.data()));
    }
    return arr;
}

jobject JNICALL JniSpriteGetMousePos(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:393, ChromeEngine2.c:120583
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            if (auto* mod = b->ResolveOwnerModule(spr)) {
                return static_cast<jobject>(b->CreateJavaVector(mod->spriteMgr.mouseX, mod->spriteMgr.mouseY, 0.0f));
            }
        }
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}

void JNICALL JniSpriteCaptureMouse(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:400, ChromeEngine2.c:120776
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t sprH = b->ReadThisIdFromJava(thiz);
        if (auto* spr = b->FindSprite(sprH)) {
            if (auto* mod = b->ResolveOwnerModule(spr)) {
                mod->spriteMgr.capturedSpriteHandle = sprH;
            }
        }
    }
}

void JNICALL JniSpriteClearCaptureMouse(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:405, ChromeEngine2.c:120776
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t sprH = b->ReadThisIdFromJava(thiz);
        if (auto* spr = b->FindSprite(sprH)) {
            if (auto* mod = b->ResolveOwnerModule(spr)) {
                if (mod->spriteMgr.capturedSpriteHandle == sprH) {
                    mod->spriteMgr.capturedSpriteHandle = 0;
                }
            }
        }
    }
}

// SRC: ChromeEngine2.c:118661-118677 (FUN_100ffe40: sprite or any ancestor matches capturedSpriteHandle)
bool IsSpriteCapturedOrDescendant(const RuntimeJniBridge& bridge, uint32_t sprH, uint32_t capturedH) {
    if (capturedH == 0) {
        return true;
    }
    uint32_t cur = sprH;
    int guard = 0;
    while (cur != 0 && guard++ < 64) {
        if (cur == capturedH) {
            return true;
        }
        const auto* spr = bridge.FindSprite(cur);
        if (!spr) {
            break;
        }
        cur = spr->parentHandle;
    }
    return false;
}

jboolean JNICALL JniSpriteCanProcessCapturedMouse(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:411, ChromeEngine2.c:118661-118677 (FUN_100ffe40)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t sprH = b->ReadThisIdFromJava(thiz);
        if (auto* spr = b->FindSprite(sprH)) {
            if (auto* mod = b->ResolveOwnerModule(spr)) {
                return IsSpriteCapturedOrDescendant(*b, sprH, mod->spriteMgr.capturedSpriteHandle)
                           ? JNI_TRUE
                           : JNI_FALSE;
            }
        }
    }
    return JNI_TRUE;
}

void JNICALL JniSpriteProcessCapturedMouseMove(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:420, ChromeEngine2.c:118320
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->processCapturedMouseMove = (v == JNI_TRUE);
        }
    }
}

void JNICALL JniSpritePlayAVI(JNIEnv* env, jobject thiz, jstring pathStr, jint mode) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:427, RE-021/RE-028
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz && pathStr) {
        b->PlaySpriteAvi(b->ReadThisIdFromJava(thiz), JStringToStd(env, pathStr), mode);
    }
}

void JNICALL JniSpriteStopAVI(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:432, RE-021/RE-028
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        b->StopSpriteAvi(b->ReadThisIdFromJava(thiz));
    }
}

void JNICALL JniSpriteSetBlendingMode(JNIEnv*, jobject thiz, jint mode) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:440, Enums/EBlendingModes.java:24-27
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->blendingMode = mode;
        }
    }
}

jint JNICALL JniSpriteAddMask(JNIEnv* env, jobject thiz, jstring path) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:461, ChromeEngine2.c:118024 (CSprite::SetupRendering)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            return b->AddSpriteTexture(*spr, JStringToStd(env, path), true, false, 0);
        }
    }
    return 0;
}

jboolean JNICALL JniSpriteSetMask(JNIEnv*, jobject thiz, jint maskId, jobject rectObj) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:465, ChromeEngine2.c:118024 (CSprite::SetupRendering)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            if (spr->activeMaskId != maskId) {
                spr->activeMaskId = maskId;
                spr->maskedMaterialBinding = 0;
            }
            if (rectObj != nullptr) {
                b->ReadJavaRect(rectObj, spr->maskRect);
            } else {
                spr->maskRect[0] = 0.0f;
                spr->maskRect[1] = 0.0f;
                spr->maskRect[2] = 1.0f;
                spr->maskRect[3] = 1.0f;
            }
            return maskId > 0 ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniSpriteMaskSetPosition(JNIEnv*, jobject thiz, jfloat x, jfloat y) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:470 (RE-026 section 4.1 [STUB])
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->maskPos[0] = x;
            spr->maskPos[1] = y;
        }
    }
}

void JNICALL JniSpriteMaskSetRotation(JNIEnv*, jobject thiz, jfloat deg) {
    // Despite the Java parameter name `rad` in Sprite.java:462, UIWindow.SetAngleNoEffect/OnEffectAngle
    // passes degrees and the original JNI handler multiplies by 0.0174532924f (DEG2RAD) before storing
    // into CSprite+0x16c (which FUN_10101aa0 converts back via * 57.295776f for MatrixRotationAxis).
    // SRC: ChromeEngine2.dll:0x100FF2A0 (MaskSetRotation: fmul [0x102A0C54]=0.0174532924f -> CSprite+0x16c),
    //      ChromeEngine2.c:119173-119175 (FUN_10101aa0), JavaChromeEngine/MenuNew/UIWindow.java:3195-3206
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->maskRotRad = deg * (kPi / 180.0f);
        }
    }
}

void JNICALL JniSpriteMaskSetScale(JNIEnv*, jobject thiz, jfloat sx, jfloat sy) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:477 (RE-026 section 4.1 [STUB])
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->maskScale[0] = sx;
            spr->maskScale[1] = sy;
        }
    }
}

void JNICALL JniSpriteSetSpriteMaterial(JNIEnv* env, jobject thiz, jstring mat) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:481, ChromeEngine2.c:118733-118748 (FUN_100fff00)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            const std::string newMat = JStringToStd(env, mat);
            if (spr->spriteMaterial != newMat) {
                spr->spriteMaterial = newMat;
                // Material addressfunc ("wrap" vs "clamp") may change sampler mode; force re-bind on next upload.
                for (auto& tex : spr->textures) {
                    tex.gpuMaterialBinding = 0;
                    tex.gpuTexHandle = 0;
                }
                if (auto* activeTex = b->ResolveSpriteTextureMutable(*spr, spr->activeTextureId)) {
                    activeTex->gpuMaterialBinding = 0;
                    activeTex->gpuTexHandle = 0;
                }
                spr->maskedMaterialBinding = 0;
            }
        }
    }
}

void JNICALL JniSpriteSetBackgroundMaterial(JNIEnv* env, jobject thiz, jstring mat) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:482
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->backgroundMaterial = JStringToStd(env, mat);
        }
    }
}

void JNICALL JniSpriteSetTextMaterial(JNIEnv* env, jobject thiz, jstring mat) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:483
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* spr = b->FindSprite(b->ReadThisIdFromJava(thiz))) {
            spr->textMaterial = JStringToStd(env, mat);
        }
    }
}

// ============================================================================
// JNI Trampolines: UIWindow (4 native dispatchers)
// SRC: JavaChromeEngine/MenuNew/UIWindow.java:1450-1488 (RE-026 section 4.2)
// ============================================================================

void JNICALL JniUIWindowCallOnUIButton(JNIEnv*, jobject thiz, jobject btnSender) {
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1450, UIButton.java:543
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnUIButton",
                                  "OnButton",
                                  "(LUIButton;)V",
                                  "(LButton;)V",
                                  btnSender,
                                  false,
                                  0);
    }
}

void JNICALL JniUIWindowCallOnUIButtonDoubleClick(JNIEnv*, jobject thiz, jobject btnSender) {
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1456, UIButton.java:536
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnUIButtonDoubleClick",
                                  "OnButtonDoubleClick",
                                  "(LUIButton;)V",
                                  "(LButton;)V",
                                  btnSender,
                                  false,
                                  0);
    }
}

void JNICALL JniUIWindowCallOnUICommand(JNIEnv*, jobject thiz, jobject sender, jint cmd) {
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1484, UIControlObject.java:586
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnUICommand",
                                  nullptr,
                                  "(LUIWindow;I)V",
                                  nullptr,
                                  sender,
                                  true,
                                  cmd);
    }
}

void JNICALL JniUIWindowCallOnUINotify(JNIEnv*, jobject thiz, jobject sender, jint ev) {
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1487, UIControlObject.java:594
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->InvokeUIWindowCallback(b->ReadThisIdFromJava(thiz),
                                  "OnUINotify",
                                  nullptr,
                                  "(LUIWindow;I)V",
                                  nullptr,
                                  sender,
                                  true,
                                  ev);
    }
}

// ============================================================================
// JNI Trampolines: GameObject 2D UI, Fonts, Input & Menu Wave Stubs
// SRC: JavaChromeEngine/GameObject.java:1368-1499, 2661-3339, 3983 (RE-026 section 4.3)
// ============================================================================

void JNICALL JniGameObjectAddSprite(JNIEnv*, jobject thiz, jobject sprite) {
    // SRC: JavaChromeEngine/GameObject.java:2661
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !sprite) {
        return;
    }
    const uint32_t callerH = b->ReadThisIdFromJava(thiz);
    const uint32_t sprH = b->ReadThisIdFromJava(sprite);
    if (auto* mod = b->ResolveOwnerModule(b->FindObject(callerH))) {
        b->AttachSpriteToModule(mod->handleId, sprH);
    }
}

void JNICALL JniGameObjectRemoveSprite(JNIEnv*, jobject thiz, jobject sprite) {
    // SRC: JavaChromeEngine/GameObject.java:2667
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !sprite) {
        return;
    }
    const uint32_t callerH = b->ReadThisIdFromJava(thiz);
    const uint32_t sprH = b->ReadThisIdFromJava(sprite);
    if (auto* mod = b->ResolveOwnerModule(b->FindObject(callerH))) {
        b->DetachSpriteFromModule(mod->handleId, sprH);
    }
}

jboolean JNICALL JniGameObjectGetRenderSpritesOnly(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:2669
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->IsRenderSpritesOnly() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectSpriteClearScreen(JNIEnv*, jobject thiz, jboolean clear) {
    // SRC: JavaChromeEngine/GameObject.java:2670, ChromeEngine2.c:121320
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->ResolveOwnerModule(b->FindObject(b->ReadThisIdFromJava(thiz)))) {
            mod->spriteMgr.spriteClearScreen = (clear == JNI_TRUE);
        }
    }
}

void JNICALL JniGameObjectSpriteClearColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    // SRC: JavaChromeEngine/GameObject.java:2673, ChromeEngine2.c:121350
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->ResolveOwnerModule(b->FindObject(b->ReadThisIdFromJava(thiz)))) {
            mod->spriteMgr.spriteClearColor[0] = r;
            mod->spriteMgr.spriteClearColor[1] = g;
            mod->spriteMgr.spriteClearColor[2] = bl;
        }
    }
}

void JNICALL JniGameObjectSetNumSpriteSurfaces(JNIEnv*, jobject, jint) {
    // SRC: JavaChromeEngine/GameObject.java:2675, ChromeEngine2.c:121390 (no-op on Vulkan 2D)
}

jboolean JNICALL JniGameObjectLoadFont(JNIEnv* env,
                                       jobject,
                                       jstring fontId,
                                       jstring ttfName,
                                       jint height,
                                       jint style,
                                       jstring charsSet,
                                       jboolean isDynamic) {
    // SRC: JavaChromeEngine/GameObject.java:2995, ChromeEngine2.c:121138 (FUN_10109260)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->LoadFont(JStringToStd(env, fontId),
                           JStringToStd(env, ttfName),
                           height,
                           style,
                           JStringToStd(env, charsSet),
                           isDynamic == JNI_TRUE)
                   ? JNI_TRUE
                   : JNI_FALSE;
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectReleaseFont(JNIEnv* env, jobject, jstring fontId) {
    // SRC: JavaChromeEngine/GameObject.java:3010, ChromeEngine2.c:121170
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && fontId) {
        b->ReleaseFont(JStringToStd(env, fontId));
    }
}

void JNICALL JniGameObjectReleaseFontTexture(JNIEnv* env, jobject, jstring fontId) {
    // SRC: JavaChromeEngine/GameObject.java:3015, ChromeEngine2.c:121210
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && fontId) {
        b->ReleaseFontTexture(JStringToStd(env, fontId));
    }
}

void JNICALL JniGameObjectReleaseFontsTextures(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:3020, ChromeEngine2.c:121250
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->ReleaseFontsTextures();
    }
}

void JNICALL JniGameObjectForceFontCharacterWidth(JNIEnv* env, jobject, jstring fontId, jint ch, jint width) {
    // SRC: JavaChromeEngine/GameObject.java:3029, ChromeEngine2.c:121300
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && fontId) {
        b->ForceFontCharacterWidth(JStringToStd(env, fontId), ch, width);
    }
}

void JNICALL JniGameObjectAddTexturePath(JNIEnv* env, jclass, jstring path) {
    // SRC: JavaChromeEngine/GameObject.java:3336
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        b->AddTexturePath(JStringToStd(env, path));
    }
}

void JNICALL JniGameObjectRemoveTexturePath(JNIEnv* env, jclass, jstring path) {
    // SRC: JavaChromeEngine/GameObject.java:3339
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && path) {
        b->RemoveTexturePath(JStringToStd(env, path));
    }
}

void JNICALL JniGameObjectSetCursorPos(JNIEnv*, jobject, jobject vecObj) {
    // SRC: JavaChromeEngine/GameObject.java:2889
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && vecObj) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        if (b->ReadJavaVector(vecObj, v)) {
            b->SetCursorPosInternal(v[0], v[1]);
        }
    }
}

jboolean JNICALL JniGameObjectIsRegisteredKeyRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1379
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return obj->keyRequested ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectRegisterKeyRequestExclusive(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1386, ChromeEngine2.c:10197, 10014-10029 (CInput+0xd4)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            const uint32_t prev = b->ExclusiveKeyOwnerHandle();
            if (prev != 0 && prev != handle) {
                if (auto* prevObj = b->FindObject(prev)) {
                    prevObj->keyRequestedExclusive = false;
                }
            }
            obj->keyRequestedExclusive = true;
            b->SetExclusiveKeyOwnerHandle(handle);
        }
    }
}

void JNICALL JniGameObjectUnregisterKeyRequestExclusive(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1391, ChromeEngine2.c:10197, 10014-10029 (FUN_10003c50 CInput+0xd4)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t handle = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(handle)) {
            obj->keyRequestedExclusive = false;
            if (b->ExclusiveKeyOwnerHandle() == handle) {
                b->SetExclusiveKeyOwnerHandle(0);
            }
        }
    }
}

jboolean JNICALL JniGameObjectIsRegisteredKeyRequestExclusive(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1397
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return obj->keyRequestedExclusive ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectRegisterMouseAxisRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1403
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            obj->mouseAxisRequested = true;
        }
    }
}

void JNICALL JniGameObjectUnregisterMouseAxisRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1408
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            obj->mouseAxisRequested = false;
        }
    }
}

jboolean JNICALL JniGameObjectIsRegisteredMouseAxisRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1430
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return obj->mouseAxisRequested ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

jboolean JNICALL JniGameObjectIsRegisteredMouseButtonRequest(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GameObject.java:1436
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            return obj->mouseButtonRequested ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniGameObjectBreakInputProcessing(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:1411, ChromeEngine2.c:120583 (DAT_10305b10 = 1)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->BreakInputProcessing();
    }
}

void JNICALL JniGameObjectCallOnInputKey(JNIEnv* env, jobject thiz, jint key, jint state, jint ascii) {
    // SRC: JavaChromeEngine/GameObject.java:1479, ChromeEngine2.c:10837
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        InvokeCallbackOnInputKey(env, b, b->ReadThisIdFromJava(thiz), key, state != 0, static_cast<uint16_t>(ascii));
    }
}

jint JNICALL JniGameObjectGetMousePosAxis(JNIEnv*, jobject thiz, jint axis) {
    // SRC: JavaChromeEngine/GameObject.java:1440
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (auto* mod = b->ResolveOwnerModule(b->FindObject(b->ReadThisIdFromJava(thiz)))) {
            if (axis == 0) return static_cast<jint>(mod->spriteMgr.mouseX);
            if (axis == 1) return static_cast<jint>(mod->spriteMgr.mouseY);
        }
    }
    return 0;
}

void JNICALL JniGameObjectSetControllerMouseSensitivity(JNIEnv*, jobject, jint sens) {
    // SRC: JavaChromeEngine/GameObject.java:2975
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->SetControllerMouseSensitivity(sens);
    }
}

jint JNICALL JniGameObjectGetControllerMouseSensitivity(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:2979
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GetControllerMouseSensitivity();
    }
    return 5; // SRC: ChromeEngine2.c:242348 (FUN_101d4040: default sensitivity 5 -> 1.0f)
}

jfloat JNICALL JniGameObjectGetControllerMouseSensitivityModifier(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:2982
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return b->GetControllerMouseSensitivityModifier();
    }
    return 1.0f;
}

jstring JNICALL JniGameObjectTextToLowerCase(JNIEnv* env, jclass, jstring input) {
    // SRC: JavaChromeEngine/GameObject.java:3983
    return StdToJString(env, ToLowerAscii(JStringToStd(env, input)));
}

jint JNICALL JniGameObjectGetJoysticksCount(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:1448 (RE-026 section 4.3 [STUB])
    CHROME_STUB("GameObject::GetJoysticksCount");
    return 0;
}

jint JNICALL JniGameObjectGetJoyPos(JNIEnv*, jobject, jint) {
    // SRC: JavaChromeEngine/GameObject.java:1454 (RE-026 section 4.3 [STUB])
    return 0;
}

void JNICALL JniGameObjectRegisterJoyStub(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:1458-1472 (RE-026 section 4.3 [STUB])
    CHROME_STUB("GameObject::RegisterJoyRequest");
}

jboolean JNICALL JniGameObjectBlockGameRendering(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/GameObject.java:3040 (RE-026 section 4.3 [STUB])
    CHROME_STUB("GameObject::BlockGameRendering");
    return JNI_TRUE;
}

void JNICALL JniGameObjectUnblockGameRendering(JNIEnv*, jclass) {
    // SRC: JavaChromeEngine/GameObject.java:3044 (RE-026 section 4.3 [STUB])
    CHROME_STUB("GameObject::UnblockGameRendering");
}

jstring JNICALL JniGameObjectGetEngineVersion(JNIEnv* env, jclass) {
    // SRC: JavaChromeEngine/GameObject.java (ChromeMainMenu.OnCreate version label, RE-026)
    return StdToJString(env, "1.2.0.0");
}

jstring JNICALL JniGameObjectGetLocaleID(JNIEnv* env, jclass) {
    // SRC: JavaChromeEngine/GameObject.java (ChromeMainMenu.OnCreate locale ID, RE-026)
    return StdToJString(env, "en");
}

} // namespace

// ============================================================================
// Registration of RE-026 Natives (Sprite, UIWindow, GameObject UI/Font/Input)
// ============================================================================

bool RuntimeJniBridge::RegisterUiAndInputNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // 1. Sprite (65 native methods)
    // SRC: JavaChromeEngine/Menu/Sprite.java:1-483 (RE-026 section 4.1)
    static const JNINativeMethod kSpriteMethods[] = {
        {const_cast<char*>("HasTexture"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteHasTexture)},
        {const_cast<char*>("IsVisible"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteIsVisible)},
        {const_cast<char*>("IsActuallyVisible"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteIsActuallyVisible)},
        {const_cast<char*>("Show"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteShow)},
        {const_cast<char*>("CallOnFrameWhileHidden"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniSpriteCallOnFrameWhileHidden)},
        {const_cast<char*>("Hide"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteHide)},
        {const_cast<char*>("GetPos"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniSpriteGetPos)},
        {const_cast<char*>("SetRotation"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteSetRotation)},
        {const_cast<char*>("GetRotation"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniSpriteGetRotation)},
        {const_cast<char*>("SetPos"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniSpriteSetPos)},
        {const_cast<char*>("SetRelativePos"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniSpriteSetRelativePos)},
        {const_cast<char*>("SetSize"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniSpriteSetSize)},
        {const_cast<char*>("GetSize"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniSpriteGetSize)},
        {const_cast<char*>("AddChild"), const_cast<char*>("(LSprite;)V"), reinterpret_cast<void*>(&JniSpriteAddChild)},
        {const_cast<char*>("DetachFromParent"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteDetachFromParent)},
        {const_cast<char*>("AddTexture"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniSpriteAddTexture1)},
        {const_cast<char*>("AddTexture"), const_cast<char*>("(Ljava/lang/String;ZZ)I"), reinterpret_cast<void*>(&JniSpriteAddTexture3)},
        {const_cast<char*>("AddTexture"), const_cast<char*>("(Ljava/lang/String;ZZI)I"), reinterpret_cast<void*>(&JniSpriteAddTexture4)},
        {const_cast<char*>("SetBackground"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniSpriteSetBackground)},
        {const_cast<char*>("ReleaseBackground"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteReleaseBackground)},
        {const_cast<char*>("SetBackgroundAlpha"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteSetBackgroundAlpha)},
        {const_cast<char*>("GetBackgroundAlpha"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniSpriteGetBackgroundAlpha)},
        {const_cast<char*>("GetBackgroundWidth"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniSpriteGetBackgroundWidth)},
        {const_cast<char*>("GetBackgroundHeight"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniSpriteGetBackgroundHeight)},
        {const_cast<char*>("SetTexture"), const_cast<char*>("(ILRect;)Z"), reinterpret_cast<void*>(&JniSpriteSetTexture)},
        {const_cast<char*>("SetTextureCoords"), const_cast<char*>("(LRect;)V"), reinterpret_cast<void*>(&JniSpriteSetTextureCoords)},
        {const_cast<char*>("SetFrameTexture"), const_cast<char*>("(ILRect;II)Z"), reinterpret_cast<void*>(&JniSpriteSetFrameTexture)},
        {const_cast<char*>("SetFrameTextureCoords"), const_cast<char*>("(LRect;II)V"), reinterpret_cast<void*>(&JniSpriteSetFrameTextureCoords)},
        {const_cast<char*>("SetNoTexture"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteSetNoTexture)},
        {const_cast<char*>("ReleaseTexture"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSpriteReleaseTexture)},
        {const_cast<char*>("GetTextureWidth"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniSpriteGetTextureWidth)},
        {const_cast<char*>("GetTextureHeight"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniSpriteGetTextureHeight)},
        {const_cast<char*>("ProcessKb"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniSpriteProcessKb)},
        {const_cast<char*>("ProcessingKb"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteProcessingKb)},
        {const_cast<char*>("ProcessMouse"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniSpriteProcessMouse)},
        {const_cast<char*>("ProcessingMouse"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteProcessingMouse)},
        {const_cast<char*>("ProcessJoy"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniSpriteProcessJoy)},
        {const_cast<char*>("ProcessingJoy"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteProcessingJoy)},
        {const_cast<char*>("MoveTop"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteMoveTop)},
        {const_cast<char*>("SetFont"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniSpriteSetFont)},
        {const_cast<char*>("GetFont"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniSpriteGetFont)},
        {const_cast<char*>("SetFontScale"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteSetFontScale)},
        {const_cast<char*>("GetFontScale"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniSpriteGetFontScale)},
        {const_cast<char*>("SetFontCharactersShiftV"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteSetFontCharactersShiftV)},
        {const_cast<char*>("DisplayText"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniSpriteDisplayText)},
        {const_cast<char*>("GetTextExtent"), const_cast<char*>("(Ljava/lang/String;)LVector;"), reinterpret_cast<void*>(&JniSpriteGetTextExtentStr)},
        {const_cast<char*>("GetTextExtent"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniSpriteGetTextExtentSelf)},
        {const_cast<char*>("ChangeFontCharMapping"), const_cast<char*>("(Ljava/lang/String;CZI)V"), reinterpret_cast<void*>(&JniSpriteChangeFontCharMapping)},
        {const_cast<char*>("SetTextColor"), const_cast<char*>("(FFFF)V"), reinterpret_cast<void*>(&JniSpriteSetTextColor)},
        {const_cast<char*>("SetAlpha"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteSetAlpha)},
        {const_cast<char*>("GetAlpha"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniSpriteGetAlpha)},
        {const_cast<char*>("SetTextPos"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniSpriteSetTextPos)},
        {const_cast<char*>("GetTextPos"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniSpriteGetTextPos)},
        {const_cast<char*>("SetTextPosFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSpriteSetTextPosFlags)},
        {const_cast<char*>("GetTextLines"), const_cast<char*>("(Ljava/lang/String;)[Ljava/lang/String;"), reinterpret_cast<void*>(&JniSpriteGetTextLines)},
        {const_cast<char*>("GetTextBreakings"), const_cast<char*>("(Ljava/lang/String;F)[I"), reinterpret_cast<void*>(&JniSpriteGetTextBreakings)},
        {const_cast<char*>("GetMousePos"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniSpriteGetMousePos)},
        {const_cast<char*>("CaptureMouse"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteCaptureMouse)},
        {const_cast<char*>("ClearCaptureMouse"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteClearCaptureMouse)},
        {const_cast<char*>("CanProcessCapturedMouse"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniSpriteCanProcessCapturedMouse)},
        {const_cast<char*>("ProcessCapturedMouseMove"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniSpriteProcessCapturedMouseMove)},
        {const_cast<char*>("PlayAVI"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniSpritePlayAVI)},
        {const_cast<char*>("StopAVI"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniSpriteStopAVI)},
        {const_cast<char*>("SetBlendingMode"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSpriteSetBlendingMode)},
        {const_cast<char*>("AddMask"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniSpriteAddMask)},
        {const_cast<char*>("SetMask"), const_cast<char*>("(ILRect;)Z"), reinterpret_cast<void*>(&JniSpriteSetMask)},
        {const_cast<char*>("MaskSetPosition"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniSpriteMaskSetPosition)},
        {const_cast<char*>("MaskSetRotation"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniSpriteMaskSetRotation)},
        {const_cast<char*>("MaskSetScale"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniSpriteMaskSetScale)},
        {const_cast<char*>("SetSpriteMaterial"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniSpriteSetSpriteMaterial)},
        {const_cast<char*>("SetBackgroundMaterial"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniSpriteSetBackgroundMaterial)},
        {const_cast<char*>("SetTextMaterial"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniSpriteSetTextMaterial)},
    };
    if (!RegisterClassNativesUi(env, "Sprite", kSpriteMethods, std::size(kSpriteMethods), outError)) {
        return false;
    }

    // 2. UIWindow (4 native dispatchers)
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1450-1488 (RE-026 section 4.2)
    if (uiWindowClassRef_ != nullptr) {
        static const JNINativeMethod kUIWindowMethods[] = {
            {const_cast<char*>("CallOnUIButton"), const_cast<char*>("(LUIButton;)V"), reinterpret_cast<void*>(&JniUIWindowCallOnUIButton)},
            {const_cast<char*>("CallOnUIButtonDoubleClick"), const_cast<char*>("(LUIButton;)V"), reinterpret_cast<void*>(&JniUIWindowCallOnUIButtonDoubleClick)},
            {const_cast<char*>("CallOnUICommand"), const_cast<char*>("(LUIWindow;I)V"), reinterpret_cast<void*>(&JniUIWindowCallOnUICommand)},
            {const_cast<char*>("CallOnUINotify"), const_cast<char*>("(LUIWindow;I)V"), reinterpret_cast<void*>(&JniUIWindowCallOnUINotify)},
        };
        if (!RegisterClassNativesUi(env, "UIWindow", kUIWindowMethods, std::size(kUIWindowMethods), outError)) {
            return false;
        }
    }

    // 3. GameObject 2D UI, Font & Input methods
    // SRC: JavaChromeEngine/GameObject.java:1368-1499, 2661-3339, 3983 (RE-026 section 4.3)
    static const JNINativeMethod kGameObjectUiInputMethods[] = {
        {const_cast<char*>("AddSprite"), const_cast<char*>("(LSprite;)V"), reinterpret_cast<void*>(&JniGameObjectAddSprite)},
        {const_cast<char*>("RemoveSprite"), const_cast<char*>("(LSprite;)V"), reinterpret_cast<void*>(&JniGameObjectRemoveSprite)},
        {const_cast<char*>("GetRenderSpritesOnly"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectGetRenderSpritesOnly)},
        {const_cast<char*>("SpriteClearScreen"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniGameObjectSpriteClearScreen)},
        {const_cast<char*>("SpriteClearColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniGameObjectSpriteClearColor)},
        {const_cast<char*>("SetNumSpriteSurfaces"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetNumSpriteSurfaces)},
        {const_cast<char*>("LoadFont"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;IILjava/lang/String;Z)Z"), reinterpret_cast<void*>(&JniGameObjectLoadFont)},
        {const_cast<char*>("ReleaseFont"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectReleaseFont)},
        {const_cast<char*>("ReleaseFontTexture"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectReleaseFontTexture)},
        {const_cast<char*>("ReleaseFontsTextures"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectReleaseFontsTextures)},
        {const_cast<char*>("ForceFontCharacterWidth"), const_cast<char*>("(Ljava/lang/String;II)V"), reinterpret_cast<void*>(&JniGameObjectForceFontCharacterWidth)},
        {const_cast<char*>("AddTexturePath"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectAddTexturePath)},
        {const_cast<char*>("RemoveTexturePath"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGameObjectRemoveTexturePath)},
        {const_cast<char*>("SetCursorPos"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniGameObjectSetCursorPos)},
        {const_cast<char*>("IsRegisteredKeyRequest"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsRegisteredKeyRequest)},
        {const_cast<char*>("RegisterKeyRequestExclusive"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterKeyRequestExclusive)},
        {const_cast<char*>("UnregisterKeyRequestExclusive"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnregisterKeyRequestExclusive)},
        {const_cast<char*>("IsRegisteredKeyRequestExclusive"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsRegisteredKeyRequestExclusive)},
        {const_cast<char*>("RegisterMouseAxisRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterMouseAxisRequest)},
        {const_cast<char*>("UnregisterMouseAxisRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnregisterMouseAxisRequest)},
        {const_cast<char*>("IsRegisteredMouseAxisRequest"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsRegisteredMouseAxisRequest)},
        {const_cast<char*>("IsRegisteredMouseButtonRequest"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectIsRegisteredMouseButtonRequest)},
        {const_cast<char*>("BreakInputProcessing"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectBreakInputProcessing)},
        {const_cast<char*>("CallOnInputKey"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(&JniGameObjectCallOnInputKey)},
        {const_cast<char*>("GetMousePos"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniGameObjectGetMousePosAxis)},
        {const_cast<char*>("SetControllerMouseSensitivity"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGameObjectSetControllerMouseSensitivity)},
        {const_cast<char*>("GetControllerMouseSensitivity"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetControllerMouseSensitivity)},
        {const_cast<char*>("GetControllerMouseSensitivityModifier"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGameObjectGetControllerMouseSensitivityModifier)},
        {const_cast<char*>("TextToLowerCase"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectTextToLowerCase)},
        {const_cast<char*>("GetJoysticksCount"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGameObjectGetJoysticksCount)},
        {const_cast<char*>("GetJoyPos"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniGameObjectGetJoyPos)},
        {const_cast<char*>("RegisterJoyAxisRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterJoyStub)},
        {const_cast<char*>("UnregisterJoyAxisRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterJoyStub)},
        {const_cast<char*>("RegisterJoyButtonRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterJoyStub)},
        {const_cast<char*>("UnregisterJoyButtonRequest"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectRegisterJoyStub)},
        {const_cast<char*>("BlockGameRendering"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGameObjectBlockGameRendering)},
        {const_cast<char*>("UnblockGameRendering"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGameObjectUnblockGameRendering)},
        {const_cast<char*>("GetEngineVersion"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetEngineVersion)},
        {const_cast<char*>("GetLocaleID"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniGameObjectGetLocaleID)},
    };
    if (!RegisterClassNativesUi(env, "GameObject", kGameObjectUiInputMethods, std::size(kGameObjectUiInputMethods), outError)) {
        return false;
    }

    return true;
}

// ============================================================================
// Rect helper
// ============================================================================

bool RuntimeJniBridge::ReadJavaRect(void* rectObj, float outRect[4]) const {
    // SRC: JavaChromeEngine/Rect (fLeft, fTop, fRight, fBottom)
    if (env_ == nullptr || rectObj == nullptr || rectLeftField_ == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(rectObj);
    outRect[0] = env->GetFloatField(obj, static_cast<jfieldID>(rectLeftField_));
    outRect[1] = env->GetFloatField(obj, static_cast<jfieldID>(rectTopField_));
    outRect[2] = env->GetFloatField(obj, static_cast<jfieldID>(rectRightField_));
    outRect[3] = env->GetFloatField(obj, static_cast<jfieldID>(rectBottomField_));
    return true;
}

// ============================================================================
// Bitmap Fonts (LoadFont -> Data/panel/*.dat)
// SRC: ChromeEngine2.c:121110-121350 (FUN_10109260), GameObject.java:2995-3029 (RE-026)
// ============================================================================

bool RuntimeJniBridge::LoadFont(const std::string& fontId,
                                const std::string& ttfName,
                                int32_t height,
                                int32_t style,
                                const std::string& /*charsSet*/,
                                bool /*isDynamic*/) {
    if (fontId.empty() || ttfName.empty()) {
        return false;
    }

    // Global CFontMgr deduplication + refcounting: if fontId is already loaded, increment
    // refCount (+0x2578) and keep the existing glyphs, char mappings, and global GPU texture (+0x2574).
    // SRC: ChromeEngine2.c:119476-119480 (FUN_10107940: FUN_10108090 -> *(pbVar3 + 0x2578) += 1)
    if (auto it = loadedFonts_.find(fontId); it != loadedFonts_.end() && it->second.loaded) {
        it->second.refCount += 1;
        return true;
    }

    const std::string cleanTtf = TrimWhitespace(ttfName);
    const bool isBold = (style != 0);

    char numBuf[32] = {};
    std::snprintf(numBuf, sizeof(numBuf), "%02d", height);
    const std::string hPad(numBuf);
    const std::string hRaw = std::to_string(height);

    // Candidate paths in Data/panel/<ttfName>_<height:02d>[b].dat
    // SRC: ChromeEngine2.c:121138 (FUN_10109260), JavaChromeGame/ChromeFonts.java:28-160
    std::vector<std::string> candidates;
    if (isBold) {
        candidates.push_back("Data/panel/" + cleanTtf + "_" + hPad + "b.dat");
        candidates.push_back("Data/panel/" + cleanTtf + "_" + hRaw + "b.dat");
    }
    candidates.push_back("Data/panel/" + cleanTtf + "_" + hPad + ".dat");
    candidates.push_back("Data/panel/" + cleanTtf + "_" + hRaw + ".dat");
    candidates.push_back("Data/panel/" + cleanTtf + ".dat");

    std::filesystem::path foundPath;
    std::error_code ec;
    for (const auto& rel : candidates) {
        const std::filesystem::path p = ResolveGamePath(rel);
        if (std::filesystem::exists(p, ec)) {
            foundPath = p;
            break;
        }
    }
    if (foundPath.empty()) {
        return false;
    }

    chrome::assets::RuntimeBitmapFont bmp;
    std::string err;
    if (!chrome::assets::LoadFntFile(foundPath, bmp, err)) {
        HandleJavaLog("WARN", "LoadFont failed for '" + fontId + "' (" + foundPath.string() + "): " + err);
        return false;
    }

    RuntimeLoadedFont loaded{};
    loaded.fontId = fontId;
    loaded.ttfName = cleanTtf;
    loaded.resolvedDatPath = foundPath.string();
    loaded.height = height;
    loaded.style = style;
    loaded.fontHeight = bmp.fontHeight;
    loaded.texWidth = bmp.textureWidth;
    loaded.texHeight = bmp.textureHeight;
    for (size_t i = 0; i < 256; ++i) {
        loaded.glyphs[i].u1 = bmp.glyphs[i].u1;
        loaded.glyphs[i].v1 = bmp.glyphs[i].v1;
        loaded.glyphs[i].u2 = bmp.glyphs[i].u2;
        loaded.glyphs[i].v2 = bmp.glyphs[i].v2;
        loaded.glyphs[i].width = static_cast<float>(bmp.glyphs[i].width);
        loaded.glyphs[i].origU1 = bmp.glyphs[i].origU1;
        loaded.glyphs[i].origU2 = bmp.glyphs[i].origU2;
    }
    loaded.refCount = 1;
    loaded.loaded = true;
    loadedFonts_[fontId] = std::move(loaded);
    return true;
}

void RuntimeJniBridge::ReleaseFont(const std::string& fontId) {
    // Decrement refCount (+0x2578) and remove font only when refCount drops below 1.
    // SRC: ChromeEngine2.c:119943-119995 (FUN_10107f10), GameObject.java:3010
    auto it = loadedFonts_.find(fontId);
    if (it == loadedFonts_.end()) {
        return;
    }
    it->second.refCount -= 1;
    if (it->second.refCount < 1) {
        loadedFonts_.erase(it);
    }
}

void RuntimeJniBridge::ReleaseFontTexture(const std::string& fontId) {
    // Releases GPU texture (+0x2574 = 0) while preserving font metadata so next render re-uploads lazily.
    // SRC: ChromeEngine2.c:120002-120046 (FUN_10107fd0), GameObject.java:3015
    if (auto it = loadedFonts_.find(fontId); it != loadedFonts_.end()) {
        it->second.gpuTexHandle = 0;
        it->second.gpuMaterialBinding = 0;
    }
}

void RuntimeJniBridge::ReleaseFontsTextures() {
    // Releases all font GPU textures (+0x2574 = 0) in global CFontMgr.
    // SRC: ChromeEngine2.c:120052-120063 (FUN_10108050), GameObject.java:3020
    for (auto& [id, f] : loadedFonts_) {
        f.gpuTexHandle = 0;
        f.gpuMaterialBinding = 0;
    }
}

void RuntimeJniBridge::ForceFontCharacterWidth(const std::string& fontId, int32_t ch, int32_t width) {
    // SRC: ChromeEngine2.c:121300, GameObject.java:3029
    if (ch < 0 || ch >= 256) {
        return;
    }
    if (auto* f = FindLoadedFontMutable(fontId)) {
        f->glyphs[static_cast<size_t>(ch)].width = static_cast<float>(width);
    }
}

void RuntimeJniBridge::ChangeFontCharMapping(const std::string& fontId, uint16_t ch, bool isLeft, int32_t deltaPx) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:330, ChromeEngine2.c:121300 (CFont::ChangeCharMapping)
    if (ch >= 256) {
        return;
    }
    auto* f = FindLoadedFontMutable(fontId);
    if (!f || f->texWidth == 0) {
        return;
    }
    auto& g = f->glyphs[static_cast<size_t>(ch)];
    if (isLeft) {
        g.mapL = deltaPx;
    } else {
        g.mapR = deltaPx;
    }
    const float invW = 1.0f / static_cast<float>(f->texWidth);
    g.u1 = g.origU1 + static_cast<float>(g.mapL) * invW;
    g.u2 = g.origU2 - static_cast<float>(g.mapR) * invW;
    const float spanPx = (g.u2 - g.u1) * static_cast<float>(f->texWidth);
    if (spanPx > 0.0f) {
        g.width = spanPx;
    }
}

const RuntimeLoadedFont* RuntimeJniBridge::FindLoadedFont(const std::string& fontId) const {
    auto it = loadedFonts_.find(fontId);
    if (it != loadedFonts_.end() && it->second.loaded) {
        return &it->second;
    }
    return nullptr;
}

RuntimeLoadedFont* RuntimeJniBridge::FindLoadedFontMutable(const std::string& fontId) {
    auto it = loadedFonts_.find(fontId);
    if (it != loadedFonts_.end() && it->second.loaded) {
        return &it->second;
    }
    return nullptr;
}

// ============================================================================
// 2D Texture Path Resolution & Sprite.AddTexture (1-based)
// SRC: JavaChromeEngine/Menu/Sprite.java:120-139, MenuNew/UITexture.java:5,64 (RE-026)
// ============================================================================

void RuntimeJniBridge::AddTexturePath(const std::string& path) {
    const std::string clean = TrimWhitespace(path);
    if (clean.empty()) {
        return;
    }
    if (std::find(textureSearchPaths_.begin(), textureSearchPaths_.end(), clean) == textureSearchPaths_.end()) {
        textureSearchPaths_.push_back(clean);
    }
}

void RuntimeJniBridge::RemoveTexturePath(const std::string& path) {
    const std::string clean = TrimWhitespace(path);
    textureSearchPaths_.erase(
        std::remove(textureSearchPaths_.begin(), textureSearchPaths_.end(), clean),
        textureSearchPaths_.end());
}

std::filesystem::path RuntimeJniBridge::ResolveTexturePath(const std::string& rawPath) const {
    // SRC: RE-026 section 3 trap #4 (trim whitespace, search AddTexturePath + defaults)
    std::string clean = TrimWhitespace(rawPath);
    if (clean.empty()) {
        return {};
    }
    std::replace(clean.begin(), clean.end(), '\\', '/');

    std::error_code ec;
    auto tryRel = [&](const std::string& rel) -> std::filesystem::path {
        const std::filesystem::path p = ResolveGamePath(rel);
        if (std::filesystem::exists(p, ec)) {
            return p;
        }
        return {};
    };

    if (auto p = tryRel(clean); !p.empty()) return p;

    for (const auto& dir : textureSearchPaths_) {
        std::string prefix = dir;
        std::replace(prefix.begin(), prefix.end(), '\\', '/');
        if (!prefix.empty() && prefix.back() != '/') {
            prefix.push_back('/');
        }
        if (auto p = tryRel(prefix + clean); !p.empty()) return p;
    }

    // SRC: RE-022 / RE-026 (Data/Interface contains ER_T_Black.png used by movie subtitles/letterbox)
    static const char* kDefaultDirs[] = {
        "Data/HUD/",
        "Data/Menu/",
        "Data/Interface/",
        "Data/Textures/",
        "Data/",
    };
    for (const char* dir : kDefaultDirs) {
        if (auto p = tryRel(std::string(dir) + clean); !p.empty()) return p;
    }
    return {};
}

int32_t RuntimeJniBridge::AddSpriteTexture(RuntimeSprite& spr,
                                           const std::string& rawPath,
                                           bool clamp,
                                           bool filter,
                                           int32_t quality) {
    // SRC: JavaChromeEngine/MenuNew/UITexture.java:5,64 (1-based ID >= 1; 0 = invalid),
    //      ChromeEngine2.c:118798-118824 (FUN_10100540 global TextureManager &DAT_104bb0a0),
    //      JavaChromeEngine/MenuNew/UICursor.java:141,162 (UICursor.AddTexture -> m_cCursorPoint.SetTexture)
    (void)spr;
    const std::string trimmed = TrimWhitespace(rawPath);
    if (trimmed.empty()) {
        return 0;
    }

    RuntimeSpriteTextureEntry entry{};
    entry.texId = nextGlobalSpriteTexId_++;
    entry.rawPath = trimmed;
    entry.clamp = clamp;
    entry.filter = filter;
    entry.quality = quality;

    const std::filesystem::path resolved = ResolveTexturePath(trimmed);
    if (!resolved.empty()) {
        entry.resolvedPath = resolved.string();
        chrome::assets::RuntimeTexture tex;
        std::string err;
        if (chrome::assets::LoadImageFile(resolved, tex, err)) {
            entry.width = tex.width;
            entry.height = tex.height;
        }
    }

    const int32_t assignedId = entry.texId;
    globalSpriteTextures_[assignedId] = std::move(entry);
    return assignedId;
}

const RuntimeSpriteTextureEntry* RuntimeJniBridge::ResolveSpriteTexture(const RuntimeSprite& spr, int32_t texId) const {
    // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 global texture handles)
    if (texId <= 0) {
        return nullptr;
    }
    if (const auto* local = FindSpriteTexture(spr, texId)) {
        return local;
    }
    auto it = globalSpriteTextures_.find(texId);
    return (it != globalSpriteTextures_.end()) ? &it->second : nullptr;
}

RuntimeSpriteTextureEntry* RuntimeJniBridge::ResolveSpriteTextureMutable(RuntimeSprite& spr, int32_t texId) {
    // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 global texture handles)
    if (texId <= 0) {
        return nullptr;
    }
    for (auto& tex : spr.textures) {
        if (tex.texId == texId) {
            return &tex;
        }
    }
    auto it = globalSpriteTextures_.find(texId);
    return (it != globalSpriteTextures_.end()) ? &it->second : nullptr;
}

void RuntimeJniBridge::ReleaseGlobalSpriteTexture(int32_t texId) {
    // SRC: ChromeEngine2.c:118798-118824, JavaChromeEngine/Menu/Sprite.java:221
    if (texId > 0) {
        globalSpriteTextures_.erase(texId);
    }
}

// ============================================================================
// Sprite Hierarchy & CSpriteManager Deferred Operations
// SRC: ChromeEngine2.c:117655-117767 (FUN_100fe870/920/970), 120896 (FUN_10108e00) (RE-026)
// ============================================================================

void RuntimeJniBridge::AttachSpriteToModule(uint32_t moduleHandle, uint32_t spriteHandle) {
    auto* mod = FindModule(moduleHandle);
    auto* spr = FindSprite(spriteHandle);
    if (!mod || !spr) {
        return;
    }
    spr->ownerModuleHandle = moduleHandle;

    if (mod->spriteMgr.inInputLoop) {
        mod->spriteMgr.pendingOps.push_back({spriteHandle, 0, false});
        return;
    }

    if (spr->parentHandle != 0) {
        DetachSpriteFromParent(spriteHandle);
    }
    auto& roots = mod->spriteMgr.rootSprites;
    if (std::find(roots.begin(), roots.end(), spriteHandle) == roots.end()) {
        roots.push_back(spriteHandle);
    }
    if (std::find(mod->spriteIds.begin(), mod->spriteIds.end(), spriteHandle) == mod->spriteIds.end()) {
        mod->spriteIds.push_back(spriteHandle);
    }
}

void RuntimeJniBridge::DetachSpriteFromModule(uint32_t moduleHandle, uint32_t spriteHandle) {
    auto* mod = FindModule(moduleHandle);
    if (!mod) {
        return;
    }
    if (mod->spriteMgr.inInputLoop) {
        mod->spriteMgr.pendingOps.push_back({spriteHandle, 0, true});
        return;
    }

    auto& roots = mod->spriteMgr.rootSprites;
    roots.erase(std::remove(roots.begin(), roots.end(), spriteHandle), roots.end());
    auto& ids = mod->spriteIds;
    ids.erase(std::remove(ids.begin(), ids.end(), spriteHandle), ids.end());
    if (mod->spriteMgr.capturedSpriteHandle == spriteHandle) {
        mod->spriteMgr.capturedSpriteHandle = 0;
    }
}

void RuntimeJniBridge::AddSpriteChild(uint32_t parentHandle, uint32_t childHandle) {
    // SRC: ChromeEngine2.c:117655 (FUN_100fe870 — insert at front unless alwaysOnTop)
    if (parentHandle == 0 || childHandle == 0 || parentHandle == childHandle) {
        return;
    }
    auto* parent = FindSprite(parentHandle);
    auto* child = FindSprite(childHandle);
    if (!parent || !child) {
        return;
    }

    if (auto* mod = ResolveOwnerModule(parent)) {
        if (mod->spriteMgr.inInputLoop) {
            mod->spriteMgr.pendingOps.push_back({childHandle, parentHandle, false});
            return;
        }
        auto& roots = mod->spriteMgr.rootSprites;
        roots.erase(std::remove(roots.begin(), roots.end(), childHandle), roots.end());
        child->ownerModuleHandle = mod->handleId;
    }

    if (child->parentHandle != 0 && child->parentHandle != parentHandle) {
        DetachSpriteFromParent(childHandle);
    }

    child->parentHandle = parentHandle;
    auto& kids = parent->children;
    kids.erase(std::remove(kids.begin(), kids.end(), childHandle), kids.end());
    if (child->alwaysOnTop) {
        kids.push_back(childHandle);
    } else {
        kids.insert(kids.begin(), childHandle);
    }
}

void RuntimeJniBridge::DetachSpriteFromParent(uint32_t spriteHandle) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:107
    auto* spr = FindSprite(spriteHandle);
    if (!spr || spr->parentHandle == 0) {
        return;
    }
    if (auto* parent = FindSprite(spr->parentHandle)) {
        auto& kids = parent->children;
        kids.erase(std::remove(kids.begin(), kids.end(), spriteHandle), kids.end());
    }
    spr->parentHandle = 0;
}

void RuntimeJniBridge::SetSpritePos(uint32_t spriteHandle, float x, float y, float z) {
    // SRC: ChromeEngine2.c:117746 (FUN_100fe970 — compute delta, move self and recursively move all children)
    auto* spr = FindSprite(spriteHandle);
    if (!spr) {
        return;
    }
    const float dx = x - spr->pos[0];
    const float dy = y - spr->pos[1];
    const float dz = z - spr->pos[2];

    std::function<void(uint32_t)> moveRecursive = [&](uint32_t h) {
        auto* s = FindSprite(h);
        if (!s) return;
        s->pos[0] += dx;
        s->pos[1] += dy;
        s->pos[2] += dz;
        for (uint32_t ch : s->children) {
            moveRecursive(ch);
        }
    };
    moveRecursive(spriteHandle);
}

void RuntimeJniBridge::SetSpriteRelativePos(uint32_t spriteHandle, float rx, float ry, float rz) {
    // SRC: JavaChromeEngine/Menu/Sprite.java:73
    auto* spr = FindSprite(spriteHandle);
    if (!spr) {
        return;
    }
    if (spr->parentHandle != 0) {
        if (auto* parent = FindSprite(spr->parentHandle)) {
            SetSpritePos(spriteHandle, parent->pos[0] + rx, parent->pos[1] + ry, parent->pos[2] + rz);
            return;
        }
    }
    SetSpritePos(spriteHandle, rx, ry, rz);
}

void RuntimeJniBridge::MoveSpriteTop(uint32_t spriteHandle) {
    // SRC: ChromeEngine2.c:120896-120960 (FUN_10108e00 — move to back of list; defer during inInputLoop)
    auto* spr = FindSprite(spriteHandle);
    if (!spr) {
        return;
    }
    auto* mod = ResolveOwnerModule(spr);
    if (mod && mod->spriteMgr.inInputLoop) {
        mod->spriteMgr.pendingMoveTop.push_back(spriteHandle);
        return;
    }

    if (spr->parentHandle != 0) {
        if (auto* parent = FindSprite(spr->parentHandle)) {
            auto& kids = parent->children;
            auto it = std::find(kids.begin(), kids.end(), spriteHandle);
            if (it != kids.end()) {
                kids.erase(it);
                kids.push_back(spriteHandle);
            }
        }
    } else if (mod) {
        auto& roots = mod->spriteMgr.rootSprites;
        auto it = std::find(roots.begin(), roots.end(), spriteHandle);
        if (it != roots.end()) {
            roots.erase(it);
            roots.push_back(spriteHandle);
        }
    }
}

bool RuntimeJniBridge::IsSpriteActuallyVisible(uint32_t spriteHandle) const {
    // SRC: JavaChromeEngine/Menu/Sprite.java:27
    uint32_t cur = spriteHandle;
    int guard = 0;
    while (cur != 0 && guard < 128) {
        const auto* spr = FindSprite(cur);
        if (!spr || !spr->visible) {
            return false;
        }
        cur = spr->parentHandle;
        ++guard;
    }
    return true;
}

void RuntimeJniBridge::FlushSpriteManagerPendingOps(RuntimeModule& mod) {
    // SRC: ChromeEngine2.c:120620 (FUN_10108950 — flush deferred Add/Remove/MoveTop after input loop)
    if (mod.spriteMgr.inInputLoop) {
        return;
    }
    const auto ops = std::move(mod.spriteMgr.pendingOps);
    mod.spriteMgr.pendingOps.clear();
    for (const auto& op : ops) {
        if (op.isRemove) {
            DetachSpriteFromModule(mod.handleId, op.spriteHandle);
        } else if (op.newParentHandle != 0) {
            AddSpriteChild(op.newParentHandle, op.spriteHandle);
        } else {
            AttachSpriteToModule(mod.handleId, op.spriteHandle);
        }
    }

    const auto moves = std::move(mod.spriteMgr.pendingMoveTop);
    mod.spriteMgr.pendingMoveTop.clear();
    for (uint32_t h : moves) {
        MoveSpriteTop(h);
    }
}

void RuntimeJniBridge::RemoveSpriteFromTrees(uint32_t spriteHandle) {
    auto* spr = FindSprite(spriteHandle);
    if (!spr) {
        return;
    }
    if (spr->parentHandle != 0) {
        DetachSpriteFromParent(spriteHandle);
    }
    for (uint32_t ch : spr->children) {
        if (auto* child = FindSprite(ch)) {
            if (child->parentHandle == spriteHandle) {
                child->parentHandle = 0;
            }
        }
    }
    spr->children.clear();
    if (auto* mod = ResolveOwnerModule(spr)) {
        auto& roots = mod->spriteMgr.rootSprites;
        roots.erase(std::remove(roots.begin(), roots.end(), spriteHandle), roots.end());
        auto& ids = mod->spriteIds;
        ids.erase(std::remove(ids.begin(), ids.end(), spriteHandle), ids.end());
    }
}

// ============================================================================
// Text Measurement & Word Wrapping
// SRC: JavaChromeEngine/Menu/Sprite.java:320,324,373,381 (RE-026)
// ============================================================================

void RuntimeJniBridge::MeasureSpriteText(const RuntimeSprite& spr,
                                         const std::string& text,
                                         float& outWidth,
                                         float& outHeight) const {
    outWidth = 0.0f;
    outHeight = 0.0f;
    const RuntimeLoadedFont* font = FindLoadedFont(spr.fontId);
    if (!font) {
        return;
    }
    const float scale = (spr.fontScale > 0.0f) ? spr.fontScale : 1.0f;
    const float lineH = static_cast<float>(font->fontHeight) * scale;
    if (text.empty()) {
        outHeight = lineH;
        return;
    }

    // Multiline text wraps to spr.size[0] before measuring extent (required by HintManager.ShowText)
    // SRC: JavaChromeGame/Hint/HintManager.java:302-322 (SetTextPosFlags(MULTILINE) + SetSize + GetTextExtent),
    //      JavaChromeEngine/Menu/Sprite.java:320,373
    if ((spr.textPosFlags & kSpriteTextMultiline) != 0 && spr.size[0] > 0.0f) {
        const std::vector<std::string> lines = SplitSpriteTextLines(spr, text);
        float maxW = 0.0f;
        for (const std::string& line : lines) {
            float lw = 0.0f;
            for (unsigned char c : line) {
                if (c != '\r') {
                    lw += font->glyphs[c].width * scale;
                }
            }
            maxW = std::max(maxW, lw);
        }
        outWidth = maxW;
        outHeight = lineH * static_cast<float>(std::max<size_t>(1u, lines.size()));
        return;
    }

    float curW = 0.0f;
    float maxW = 0.0f;
    int lineCount = 1;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            maxW = std::max(maxW, curW);
            curW = 0.0f;
            ++lineCount;
            continue;
        }
        curW += font->glyphs[c].width * scale;
    }
    outWidth = std::max(maxW, curW);
    outHeight = lineH * static_cast<float>(lineCount);
}

std::vector<int32_t> RuntimeJniBridge::ComputeSpriteTextBreakings(const RuntimeSprite& spr,
                                                                  const std::string& text,
                                                                  float maxLineWidth) const {
    // SRC: JavaChromeEngine/Menu/Sprite.java:381
    std::vector<int32_t> breaks;
    if (text.empty()) {
        return breaks;
    }
    const RuntimeLoadedFont* font = FindLoadedFont(spr.fontId);
    const float scale = (spr.fontScale > 0.0f) ? spr.fontScale : 1.0f;
    const float limitW = (maxLineWidth > 0.0f) ? maxLineWidth : spr.size[0];

    float lineW = 0.0f;
    int32_t lastSpace = -1;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            breaks.push_back(static_cast<int32_t>(i));
            lineW = 0.0f;
            lastSpace = -1;
            continue;
        }
        if (c == ' ' || c == '\t') {
            lastSpace = static_cast<int32_t>(i);
        }
        const float gw = font ? (font->glyphs[c].width * scale) : (8.0f * scale);
        lineW += gw;
        if (limitW > 0.0f && lineW > limitW + 0.5f) {
            if (lastSpace >= 0) {
                breaks.push_back(lastSpace);
                i = static_cast<size_t>(lastSpace);
                lineW = 0.0f;
                lastSpace = -1;
            } else if (i > 0) {
                breaks.push_back(static_cast<int32_t>(i));
                lineW = gw;
            }
        }
    }
    return breaks;
}

std::vector<std::string> RuntimeJniBridge::SplitSpriteTextLines(const RuntimeSprite& spr,
                                                                const std::string& text) const {
    // SRC: JavaChromeEngine/Menu/Sprite.java:373
    std::vector<std::string> lines;
    if (text.empty()) {
        return lines;
    }
    const float limitW = (spr.size[0] > 0.0f) ? spr.size[0] : 0.0f;
    const std::vector<int32_t> breaks = ComputeSpriteTextBreakings(spr, text, limitW);
    size_t start = 0;
    for (int32_t br : breaks) {
        const size_t idx = static_cast<size_t>(br);
        if (idx >= start && idx <= text.size()) {
            lines.push_back(text.substr(start, idx - start));
            start = (text[idx] == '\n' || text[idx] == ' ' || text[idx] == '\t') ? (idx + 1) : idx;
        }
    }
    if (start <= text.size()) {
        lines.push_back(text.substr(start));
    }
    return lines;
}

// ============================================================================
// Two-Track Input Routing (CInput -> GameObject + CSpriteManager -> Sprite)
// SRC: ChromeEngine2.c:10837-10912, 120583-120820, 118306-118540 (RE-026)
// ============================================================================

void RuntimeJniBridge::ClearInputState() {
    // SRC: JavaChromeEngine/GameObject.java:1414
    keyStates_.fill(false);
    mouseButtonStates_.fill(false);
    breakInputProcessing_ = false;
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modH)) {
            mod->spriteMgr.mouseButtonsFlags = 0;
        }
    }
}

bool RuntimeJniBridge::GetKeyStateInternal(int32_t code) const {
    // SRC: JavaChromeEngine/GameObject.java:1493, Enums/EKey.java, Enums/EMouse.java
    if (code >= kMouseButtonBase && code < kMouseButtonBase + static_cast<int32_t>(mouseButtonStates_.size())) {
        return mouseButtonStates_[static_cast<size_t>(code - kMouseButtonBase)];
    }
    if (code >= 0 && code < static_cast<int32_t>(keyStates_.size())) {
        return keyStates_[static_cast<size_t>(code)];
    }
    return false;
}

void RuntimeJniBridge::SetCursorPosInternal(float x, float y) {
    // SRC: JavaChromeEngine/GameObject.java:2889, ChromeEngine2.c:120583 (clamped [1.0f, screenW/H])
    const float maxW = static_cast<float>(std::max(1, gameState_.screenWidth));
    const float maxH = static_cast<float>(std::max(1, gameState_.screenHeight));
    const float cx = std::clamp(x, 1.0f, maxW);
    const float cy = std::clamp(y, 1.0f, maxH);
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modH)) {
            mod->spriteMgr.mouseX = cx;
            mod->spriteMgr.mouseY = cy;
        }
    }
}

void RuntimeJniBridge::SetControllerMouseSensitivity(int32_t sensitivity) {
    // SRC: ChromeEngine2.c:242348-242370 (FUN_101d4040/FUN_101d4080/FUN_101d4090: clamp [1..10], modifier = v*0.1f + 0.5f)
    controllerMouseSensitivity_ = std::clamp(sensitivity, 1, 10);
    const float modVal = GetControllerMouseSensitivityModifier();
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modH)) {
            mod->spriteMgr.mouseSensitivity = modVal;
        }
    }
}

void RuntimeJniBridge::DispatchInputKey(int32_t dikCode, bool pressed, uint16_t asciiChar) {
    // SRC: ChromeEngine2.c:10837 (OnInputKey), 118515-118525 (OnKeyPressed/OnKeyReleased) (RE-026)
    if (env_ == nullptr) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    if (dikCode >= 0 && dikCode < static_cast<int32_t>(keyStates_.size())) {
        keyStates_[static_cast<size_t>(dikCode)] = pressed;
    }
    breakInputProcessing_ = false;

    // Track 1: GameObject key listeners (exclusive listener takes priority; gated by owner module inputsEnabled)
    // SRC: ChromeEngine2.c:9339-9359 (FUN_10002500/FUN_10002520: inputsEnabled +0x35c)
    std::vector<uint32_t> exclusiveListeners;
    std::vector<uint32_t> normalListeners;
    for (const auto& [h, obj] : ownedObjects_) {
        if (!obj || obj->deletedInEngine) continue;
        if (obj->ownerModuleHandle != 0) {
            const auto* ownerMod = FindModule(obj->ownerModuleHandle);
            if (!ownerMod || !ownerMod->active || !ownerMod->inputsEnabled || ownerMod->deletedInEngine) {
                continue;
            }
        }
        if (obj->keyRequestedExclusive) {
            exclusiveListeners.push_back(h);
        } else if (obj->keyRequested) {
            normalListeners.push_back(h);
        }
    }

    const auto& targets = !exclusiveListeners.empty() ? exclusiveListeners : normalListeners;
    std::string listenerTrace;
    for (uint32_t h : targets) {
        if (breakInputProcessing_) break;
        if (pressed) {
            if (!listenerTrace.empty()) listenerTrace += ",";
            if (const auto* o = FindObject(h)) {
                listenerTrace += o->className + "(" + std::to_string(h) + ")";
            } else {
                listenerTrace += std::to_string(h);
            }
        }
        InvokeCallbackOnInputKey(env, this, h, dikCode, pressed, asciiChar);
    }
    if (pressed) {
        char dikBuf[32] = {};
        std::snprintf(dikBuf, sizeof(dikBuf), "dik=0x%02X", dikCode);
        chrome::diag::RecordEvent(
            "InputKey",
            std::string(dikBuf) + " excl=" + (!exclusiveListeners.empty() ? "1" : "0") +
                " break=" + (breakInputProcessing_ ? "1" : "0") +
                " listeners=[" + listenerTrace + "]");
    }

    if (breakInputProcessing_) {
        return;
    }

    // Track 2: CSpriteManager keyboard routing (top-to-bottom)
    const char* sprMethod = pressed ? "OnKeyPressed" : "OnKeyReleased";
    const auto activeMods = gameState_.activeModuleHandles;
    for (auto it = activeMods.rbegin(); it != activeMods.rend(); ++it) {
        auto* mod = FindModule(*it);
        if (!mod || !mod->active || !mod->inputsEnabled || mod->deletedInEngine) {
            continue;
        }
        mod->spriteMgr.inInputLoop = true;

        std::vector<uint32_t> kbSprites;
        std::function<void(uint32_t)> gatherKb = [&](uint32_t sprH) {
            const auto* spr = FindSprite(sprH);
            if (!spr || spr->deletedInEngine || !spr->visible) return;
            for (auto cit = spr->children.rbegin(); cit != spr->children.rend(); ++cit) {
                gatherKb(*cit);
            }
            if (spr->processKb) {
                kbSprites.push_back(sprH);
            }
        };
        for (auto rit = mod->spriteMgr.rootSprites.rbegin(); rit != mod->spriteMgr.rootSprites.rend(); ++rit) {
            gatherKb(*rit);
        }

        for (uint32_t sprH : kbSprites) {
            if (breakInputProcessing_) break;
            InvokeCallbackIC(env, this, sprH, sprMethod, dikCode, asciiChar);
        }

        if (auto* modEnd = FindModule(*it)) {
            modEnd->spriteMgr.inInputLoop = false;
            FlushSpriteManagerPendingOps(*modEnd);
        }
        if (breakInputProcessing_) break;
    }
}

bool RuntimeJniBridge::HasMouseAxisListeners() const {
    // SRC: ChromeEngine2.c:9654-9662 (FUN_100029d0 mouse axis listeners)
    for (const auto& [h, obj] : ownedObjects_) {
        if (obj && !obj->deletedInEngine && obj->mouseAxisRequested) {
            return true;
        }
    }
    return false;
}

namespace {

bool IsTransparentFullscreenContainer(const RuntimeSprite& spr, float virtW) {
    // Fullscreen transparent UI wrapper (e.g. ChromeMainMenu, ScreenBackground, ID_CHROME_LOGO)
    // whose children should be anchored individually to Left/Right/Center.
    // SRC: Data/Menu/ChromeMainMenu.scr:6-7, Data/Menu/ChromeMenuBackground.scr:22-39
    return spr.activeTextureId == 0 && spr.backgroundPath.empty() && spr.text.empty() &&
           !spr.children.empty() && spr.pos[0] <= 0.02f * virtW &&
           (spr.pos[0] + spr.size[0]) >= 0.95f * virtW;
}

chrome::renderer::HudAnchorX ResolveSpriteAnchor(const RuntimeSprite& spr,
                                                 float virtW,
                                                 chrome::renderer::HudAnchorX inheritedAnchor) {
    // SRC: Data/HUD/HUDCompass.scr:120, Data/HUD/HUDPlayer.scr:120, Data/HUD/HUDCommunicator.scr:29,
    //      Data/Menu/ChromeMainMenu.scr:24-25, Data/Menu/ChromeMenuBackground.scr:50-380,
    //      JavaChromeGame/Hint/HintManager.java:332-338, JavaChromeGame/HUD/ActiveTriggerFrames.java:58-82
    if (inheritedAnchor != chrome::renderer::HudAnchorX::Center) {
        return inheritedAnchor;
    }
    if (IsTransparentFullscreenContainer(spr, virtW)) {
        return chrome::renderer::HudAnchorX::Center;
    }
    if (spr.size[0] <= 0.0f || virtW <= 0.0f) {
        return chrome::renderer::HudAnchorX::Center;
    }
    const float nx0 = spr.pos[0] / virtW;
    const float nx1 = (spr.pos[0] + spr.size[0]) / virtW;
    if (!spr.children.empty() || spr.parentHandle != 0) {
        return chrome::renderer::ClassifyHudHorizontalAnchor(nx0, nx1);
    }
    // Top-level leaf sprite: anchor left-margin text/hint boxes (HintManager.m_cText / m_cTextBkg)
    // and right-margin right-aligned text-only notifications (HUDConsole.aSprites[i]),
    // while keeping 9-slice 3D trigger frames (ActiveTriggerFrames), CursorChrome/UICursor,
    // HitIndicators, and Crosshair centered.
    // SRC: JavaChromeGame/Hint/HintManager.java:332-338,
    //      JavaChromeGame/HUD/HUDConsole.java:24-25,50-51,62-77,139-145,
    //      JavaChromeEngine/Menu/ESpriteText.java:8,
    //      JavaChromeEngine/Menu/Cursor.java:75-86, JavaChromeEngine/MenuNew/UICursor.java:39-51
    if (!spr.frameMode && nx0 >= 0.0f && nx0 < 0.03f && nx1 > 0.08f && nx1 < 0.60f) {
        return chrome::renderer::HudAnchorX::Left;
    }
    if (!spr.frameMode && spr.activeTextureId == 0 && spr.backgroundPath.empty() &&
        (spr.textPosFlags & kSpriteTextHorizRight) != 0 &&
        nx0 > 0.40f && nx1 > 0.85f && nx1 <= 1.01f) {
        return chrome::renderer::HudAnchorX::Right;
    }
    return chrome::renderer::HudAnchorX::Center;
}

chrome::renderer::HudAnchorX ResolveSpriteAnchorFromRoot(const RuntimeJniBridge& bridge,
                                                         uint32_t sprH,
                                                         float virtW) {
    std::vector<uint32_t> chain;
    uint32_t cur = sprH;
    while (cur != 0 && chain.size() < 64u) {
        chain.push_back(cur);
        const auto* s = bridge.FindSprite(cur);
        if (!s) break;
        cur = s->parentHandle;
    }
    chrome::renderer::HudAnchorX anchor = chrome::renderer::HudAnchorX::Center;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (const auto* s = bridge.FindSprite(*it)) {
            anchor = ResolveSpriteAnchor(*s, virtW, anchor);
        }
    }
    return anchor;
}

float ApplyMouseAnchorOffsetX(float rawMx, chrome::renderer::HudAnchorX anchor, float edgeShiftVirt) {
    switch (anchor) {
        case chrome::renderer::HudAnchorX::Left:  return rawMx + edgeShiftVirt;
        case chrome::renderer::HudAnchorX::Right: return rawMx - edgeShiftVirt;
        default:                                  return rawMx;
    }
}

bool PointInSpriteAabbAnchored(const RuntimeSprite& spr,
                               float localMx,
                               float my,
                               chrome::renderer::HudAnchorX anchor,
                               float maxW,
                               float edgeShiftVirt) {
    // Full-width Center sprites (e.g. invisible Cursor covering 0..screenWidth in Cursor.java:90-93,
    // ChromeMainMenu root) span the full widescreen surface [-edgeShiftVirt .. maxW + edgeShiftVirt].
    // SRC: JavaChromeEngine/Menu/Cursor.java:90-93, 125-128
    const bool fullWidthCenter = (anchor == chrome::renderer::HudAnchorX::Center) &&
                                 (spr.pos[0] <= 1.0f) &&
                                 ((spr.pos[0] + spr.size[0]) >= maxW - 1.0f);
    const float padX = fullWidthCenter ? edgeShiftVirt : 0.0f;
    return (localMx >= spr.pos[0] - padX) && (localMx <= spr.pos[0] + spr.size[0] + padX) &&
           (my >= spr.pos[1]) && (my <= spr.pos[1] + spr.size[1]);
}

} // namespace

void RuntimeJniBridge::DispatchInputMouseMove(float absX,
                                              float absY,
                                              int32_t deltaX,
                                              int32_t deltaY,
                                              bool relativeMode) {
    // SRC: ChromeEngine2.c:10870 (OnInputMouseAxis), 9672 (FUN_100029d0), 120583-120776 (FUN_10108a40), 118320-118345 (RE-026)
    if (env_ == nullptr) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    const float maxW = static_cast<float>(std::max(1, gameState_.screenWidth));
    const float maxH = static_cast<float>(std::max(1, gameState_.screenHeight));
    const float edgeShift = uiHorizontalEdgeShift_;
    const float absMx = std::clamp(absX, 1.0f - edgeShift, maxW + edgeShift);
    const float absMy = std::clamp(absY, 1.0f, maxH);
    breakInputProcessing_ = false;

    // Track 1: GameObject mouse axis listeners (gated by owner module inputsEnabled)
    // SRC: ChromeEngine2.c:9339-9359 (FUN_10002500/FUN_10002520: inputsEnabled +0x35c)
    if (deltaX != 0 || deltaY != 0) {
        std::vector<uint32_t> axisListeners;
        for (const auto& [h, obj] : ownedObjects_) {
            if (!obj || obj->deletedInEngine || !obj->mouseAxisRequested) continue;
            if (obj->ownerModuleHandle != 0) {
                const auto* ownerMod = FindModule(obj->ownerModuleHandle);
                if (!ownerMod || !ownerMod->active || !ownerMod->inputsEnabled || ownerMod->deletedInEngine) {
                    continue;
                }
            }
            axisListeners.push_back(h);
        }
        for (uint32_t h : axisListeners) {
            if (breakInputProcessing_) break;
            // SRC: ChromeEngine2.c:9660,9672 (FUN_100029d0 negates DirectInput8 dwData: -*(int *)(iVar1 + 4)),
            //      code.pak Player.OnInputMouseAxis -> RotateHDo (fwd*cos + right*sin) & RotateVCameraOnly (fAimAngleY -= angle)
            if (deltaX != 0) InvokeCallbackII(env, this, h, "OnInputMouseAxis", 0, -deltaX);
            if (!breakInputProcessing_ && deltaY != 0) InvokeCallbackII(env, this, h, "OnInputMouseAxis", 1, -deltaY);
        }
    }

    if (breakInputProcessing_) {
        return;
    }

    // Track 2: CSpriteManager mouse hit-test & hover tracking
    const auto activeMods = gameState_.activeModuleHandles;
    for (auto it = activeMods.rbegin(); it != activeMods.rend(); ++it) {
        auto* mod = FindModule(*it);
        if (!mod || !mod->active || !mod->inputsEnabled || mod->deletedInEngine) {
            continue;
        }
        const float prevX = mod->spriteMgr.mouseX;
        const float prevY = mod->spriteMgr.mouseY;
        float mx = absMx;
        float my = absMy;
        if (relativeMode) {
            // SRC: ChromeEngine2.c:9672 (FUN_100029d0), 120708-120726 (FUN_10108a40 CSpriteManager::OnMouseMove):
            // DirectInput8 delivers relative deltas; CSpriteManager integrates mouseX/mouseY with mouseSensitivity (+0x38).
            const float sens = (mod->spriteMgr.mouseSensitivity > 0.0f) ? mod->spriteMgr.mouseSensitivity : 1.0f;
            mx = std::clamp(prevX + absX * sens, 1.0f - edgeShift, maxW + edgeShift);
            my = std::clamp(prevY + absY * sens, 1.0f, maxH);
        }
        mod->spriteMgr.mouseX = mx;
        mod->spriteMgr.mouseY = my;
        const int32_t btnFlags = static_cast<int32_t>(mod->spriteMgr.mouseButtonsFlags);
        mod->spriteMgr.inInputLoop = true;

        // SRC: ChromeEngine2.c:120690-120750 (FUN_10108a40), 118307-118352 (FUN_100ff7f0),
        //      118661-118677 (FUN_100ffe40): CSpriteManager::OnMouseMove walks all rootSprites and
        //      their children without stopping at the first hit, gating each sprite by
        //      (capturedSprite == 0 || processCapturedMouseMove || IsCapturedOrDescendant) and
        //      dispatching OnMouseEnter / OnMouseMove / OnMouseLeave from prevPos vs curPos.
        const uint32_t capH = mod->spriteMgr.capturedSpriteHandle;
        std::function<void(uint32_t, chrome::renderer::HudAnchorX)> walkMouseMove =
            [&](uint32_t sprH, chrome::renderer::HudAnchorX inheritedAnchor) {
            if (breakInputProcessing_) return;
            const auto* spr = FindSprite(sprH);
            // SRC: ChromeEngine2.c:118315-118317 (FUN_100ff7f0: gates on CSprite+0xcc processMouse, NOT +0x98 visible;
            //      required for invisible Cursor sprites in Cursor.java:90-93 that move cursorTex via OnMouseMove)
            if (!spr || spr->deletedInEngine || !spr->processMouse) return;
            const auto anchor = ResolveSpriteAnchor(*spr, maxW, inheritedAnchor);
            const float localMx = ApplyMouseAnchorOffsetX(mx, anchor, edgeShift);
            const float localPrevX = ApplyMouseAnchorOffsetX(prevX, anchor, edgeShift);
            const bool allowed = (capH == 0) || spr->processCapturedMouseMove ||
                                 IsSpriteCapturedOrDescendant(*this, sprH, capH);
            const std::vector<uint32_t> childSnapshot = spr->children;
            if (allowed) {
                const bool inCur = PointInSpriteAabbAnchored(*spr, localMx, my, anchor, maxW, edgeShift);
                const bool inPrev = PointInSpriteAabbAnchored(*spr, localPrevX, prevY, anchor, maxW, edgeShift);
                if (inCur) {
                    if (!inPrev) {
                        InvokeCallbackFF(env, this, sprH, "OnMouseEnter", localMx, my);
                    }
                    if (!breakInputProcessing_) {
                        InvokeCallbackFFI(env, this, sprH, "OnMouseMove", localMx, my, btnFlags);
                    }
                } else if (inPrev) {
                    InvokeCallbackFF(env, this, sprH, "OnMouseLeave", localMx, my);
                }
            }
            for (uint32_t childH : childSnapshot) {
                if (breakInputProcessing_) break;
                walkMouseMove(childH, anchor);
            }
        };
        const std::vector<uint32_t> rootsSnapshot = mod->spriteMgr.rootSprites;
        for (uint32_t rootH : rootsSnapshot) {
            if (breakInputProcessing_) break;
            walkMouseMove(rootH, chrome::renderer::HudAnchorX::Center);
        }

        if (auto* modEnd = FindModule(*it)) {
            modEnd->spriteMgr.inInputLoop = false;
            FlushSpriteManagerPendingOps(*modEnd);
        }
        if (breakInputProcessing_) break;
    }
}

void RuntimeJniBridge::DispatchInputMouseButton(int32_t buttonIndex, bool pressed) {
    // SRC: ChromeEngine2.c:10912 (OnInputMouseButton), 120764-120820, 118365-118442 (RE-026)
    if (env_ == nullptr || buttonIndex < 0 || buttonIndex >= static_cast<int32_t>(mouseButtonStates_.size())) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    mouseButtonStates_[static_cast<size_t>(buttonIndex)] = pressed;
    breakInputProcessing_ = false;

    const uint32_t bit = 1u << static_cast<uint32_t>(buttonIndex);
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (auto* mod = FindModule(modH)) {
            if (pressed) {
                mod->spriteMgr.mouseButtonsFlags |= bit;
            } else {
                mod->spriteMgr.mouseButtonsFlags &= ~bit;
            }
        }
    }

    // Track 1: GameObject mouse button listeners (gated by owner module inputsEnabled)
    // SRC: JavaChromeEngine/Enums/EMouse.java:8-10 (_BUTTON_1=0xF000, _BUTTON_2=0xF001, _BUTTON_3=0xF002),
    //      ChromeEngine2.c:9339-9359 (FUN_10002500/FUN_10002520: inputsEnabled +0x35c),
    //      ChromeEngine2.c:9447 (FUN_10002680), ChromeEngine2.c:9610 (DIDEVICEOBJECTDATA)
    std::vector<uint32_t> btnListeners;
    for (const auto& [h, obj] : ownedObjects_) {
        if (!obj || obj->deletedInEngine || !obj->mouseButtonRequested) continue;
        if (obj->ownerModuleHandle != 0) {
            const auto* ownerMod = FindModule(obj->ownerModuleHandle);
            if (!ownerMod || !ownerMod->active || !ownerMod->inputsEnabled || ownerMod->deletedInEngine) {
                continue;
            }
        }
        btnListeners.push_back(h);
    }
    const int32_t chromeMouseBtn = kMouseButtonBase + buttonIndex;
    const int32_t chromeMouseState = pressed ? 0x80 : 0; // SRC: ChromeEngine2.dll:0x10002DEA (dwData & 0x80)
    for (uint32_t h : btnListeners) {
        if (breakInputProcessing_) break;
        InvokeCallbackII(env, this, h, "OnInputMouseButton", chromeMouseBtn, chromeMouseState);
    }

    if (breakInputProcessing_ || (buttonIndex != 0 && buttonIndex != 1)) {
        return;
    }

    const char* insideMethod = (buttonIndex == 0)
                                   ? (pressed ? "OnLBDown" : "OnLBUp")
                                   : (pressed ? "OnRBDown" : "OnRBUp");
    const char* outsideMethod = (buttonIndex == 0)
                                    ? (pressed ? "OnLBDownOut" : "OnLBUpOut")
                                    : (pressed ? "OnRBDownOut" : "OnRBUpOut");

    // Track 2: CSpriteManager mouse button routing
    const auto activeMods = gameState_.activeModuleHandles;
    for (auto it = activeMods.rbegin(); it != activeMods.rend(); ++it) {
        auto* mod = FindModule(*it);
        if (!mod || !mod->active || !mod->inputsEnabled || mod->deletedInEngine) {
            continue;
        }
        const float maxW = static_cast<float>(std::max(1, gameState_.screenWidth));
        const float edgeShift = uiHorizontalEdgeShift_;
        const float mx = mod->spriteMgr.mouseX;
        const float my = mod->spriteMgr.mouseY;
        mod->spriteMgr.inInputLoop = true;

        if (mod->spriteMgr.capturedSpriteHandle != 0) {
            // SRC: ChromeEngine2.c:120802-120806 (FUN_10108bf0 -> FUN_100ffa50),
            //      118407-118470 (FUN_100ffa50): captured sprite and all its children receive inside or *Out
            const uint32_t capH = mod->spriteMgr.capturedSpriteHandle;
            const auto capInherited = ResolveSpriteAnchorFromRoot(*this, capH, maxW);
            std::function<void(uint32_t, chrome::renderer::HudAnchorX)> walkCapturedButton =
                [&](uint32_t sprH, chrome::renderer::HudAnchorX inheritedAnchor) {
                if (breakInputProcessing_) return;
                const auto* spr = FindSprite(sprH);
                // SRC: ChromeEngine2.c:118411, 118461-118477 (FUN_100ffa50: does NOT check +0x98 visible;
                //      if CSprite+0xcc processMouse == 0, jumps to LAB_100ffbb0 skipping callback but STILL walking children)
                if (!spr || spr->deletedInEngine) return;
                const auto anchor = ResolveSpriteAnchor(*spr, maxW, inheritedAnchor);
                const float localMx = ApplyMouseAnchorOffsetX(mx, anchor, edgeShift);
                const std::vector<uint32_t> childSnapshot = spr->children;
                if (spr->processMouse) {
                    const bool inside = PointInSpriteAabbAnchored(*spr, localMx, my, anchor, maxW, edgeShift);
                    InvokeCallbackFF(env, this, sprH, inside ? insideMethod : outsideMethod, localMx, my);
                }
                for (uint32_t childH : childSnapshot) {
                    if (breakInputProcessing_) break;
                    walkCapturedButton(childH, anchor);
                }
            };
            walkCapturedButton(capH, capInherited);
        } else {
            // Collect all processMouse sprites containing (mx, my) from top to bottom
            // SRC: ChromeEngine2.c:118362-118364 (FUN_100ff930: gates on CSprite+0xcc processMouse, NOT +0x98 visible)
            std::vector<std::pair<uint32_t, float>> hitSprites;
            std::function<void(uint32_t, chrome::renderer::HudAnchorX)> gatherHits =
                [&](uint32_t sprH, chrome::renderer::HudAnchorX inheritedAnchor) {
                const auto* spr = FindSprite(sprH);
                if (!spr || spr->deletedInEngine || !spr->processMouse) return;
                const auto anchor = ResolveSpriteAnchor(*spr, maxW, inheritedAnchor);
                const float localMx = ApplyMouseAnchorOffsetX(mx, anchor, edgeShift);
                for (auto cit = spr->children.rbegin(); cit != spr->children.rend(); ++cit) {
                    gatherHits(*cit, anchor);
                }
                if (PointInSpriteAabbAnchored(*spr, localMx, my, anchor, maxW, edgeShift)) {
                    hitSprites.emplace_back(sprH, localMx);
                }
            };
            for (auto rit = mod->spriteMgr.rootSprites.rbegin(); rit != mod->spriteMgr.rootSprites.rend(); ++rit) {
                gatherHits(*rit, chrome::renderer::HudAnchorX::Center);
            }

            for (const auto& [sprH, localMx] : hitSprites) {
                if (breakInputProcessing_) break;
                InvokeCallbackFF(env, this, sprH, insideMethod, localMx, my);
            }
        }

        if (auto* modEnd = FindModule(*it)) {
            modEnd->spriteMgr.inInputLoop = false;
            FlushSpriteManagerPendingOps(*modEnd);
        }
        if (breakInputProcessing_) break;
    }
}

void RuntimeJniBridge::DispatchInputMouseWheel(int32_t delta) {
    // SRC: ChromeEngine2.c:10870 (axis=2: Wheel), 9640-9685 (FUN_100029d0 negates DirectInput8 dwData for X/Y/Z: -*(int *)(iVar1 + 4))
    //      JavaChromeGame/Inventory/Objects/Weapons/ZoomerSniperSmooth.java:46-55
    if (env_ == nullptr || delta == 0) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    breakInputProcessing_ = false;
    std::vector<uint32_t> axisListeners;
    for (const auto& [h, obj] : ownedObjects_) {
        if (obj && !obj->deletedInEngine && obj->mouseAxisRequested) {
            axisListeners.push_back(h);
        }
    }
    for (uint32_t h : axisListeners) {
        if (breakInputProcessing_) break;
        InvokeCallbackII(env, this, h, "OnInputMouseAxis", 2, -delta);
    }
}

// ============================================================================
// UIWindow State-Aware Callback Dispatch
// SRC: JavaChromeEngine/MenuNew/UIWindow.java:1450-1488 (RE-026 section 4.2)
// ============================================================================

bool RuntimeJniBridge::InvokeUIWindowCallback(uint32_t windowHandle,
                                              const char* methodName,
                                              const char* fallbackMethodName,
                                              const char* signature,
                                              const char* fallbackSignature,
                                              void* argObj,
                                              bool hasIntArg,
                                              int32_t intArg) {
    if (env_ == nullptr || windowHandle == 0 || methodName == nullptr) {
        return false;
    }
    auto* obj = FindObject(windowHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    auto tryInvoke = [&](jobject target, const char* mName, const char* sig) -> bool {
        if (!target || !mName || !sig) return false;
        jclass cls = env->GetObjectClass(target);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, mName, sig);
        env->DeleteLocalRef(cls);
        if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        if (hasIntArg) {
            env->CallVoidMethod(target, mid, static_cast<jobject>(argObj), static_cast<jint>(intArg));
        } else {
            env->CallVoidMethod(target, mid, static_cast<jobject>(argObj));
        }
        if (env->ExceptionCheck() == JNI_TRUE) {
            RecordException(mName);
        }
        return true;
    };

    // 1. Prefer CurrentState (GameObject+0x14), then fallback to this (GameObject+0x10)
    if (obj->currentStateGlobalRef) {
        if (tryInvoke(static_cast<jobject>(obj->currentStateGlobalRef), methodName, signature)) return true;
        if (fallbackMethodName && tryInvoke(static_cast<jobject>(obj->currentStateGlobalRef), fallbackMethodName, fallbackSignature)) return true;
    }
    if (tryInvoke(static_cast<jobject>(obj->javaGlobalRef), methodName, signature)) return true;
    if (fallbackMethodName && tryInvoke(static_cast<jobject>(obj->javaGlobalRef), fallbackMethodName, fallbackSignature)) return true;
    return false;
}

// ============================================================================
// Vulkan 2D Quad Collector (CSpriteManager -> VulkanHudQuad)
// SRC: ChromeEngine2.c:120871-120892 (FUN_10108d90), 117771-118290 (FUN_100fea00) (RE-026 section 4.5)
// ============================================================================

void RuntimeJniBridge::CollectModuleSpritesToHudQuads(
    const RuntimeModule& mod,
    std::vector<chrome::renderer::VulkanHudQuad>& outQuads) const {
    if (!mod.spriteMgr.showSprites) {
        return;
    }

    const float virtW = static_cast<float>(std::max(1, gameState_.screenWidth));
    const float virtH = static_cast<float>(std::max(1, gameState_.screenHeight));

    std::function<void(uint32_t, chrome::renderer::HudAnchorX)> collectRecursive =
        [&](uint32_t sprH, chrome::renderer::HudAnchorX inheritedAnchor) {
        const auto* spr = FindSprite(sprH);
        if (!spr || spr->deletedInEngine || !spr->visible) {
            return;
        }

        const float x = spr->pos[0];
        const float y = spr->pos[1];
        const float w = spr->size[0];
        const float h = spr->size[1];

        const auto subtreeAnchor = ResolveSpriteAnchor(*spr, virtW, inheritedAnchor);
        // Full-width sprites (e.g. ID_BACKGROUND_LEFT inside ID_BACKGROUND_TOP) stay centered so
        // BuildHud2DBatches extends/covers them cleanly across the full swapchain width.
        const bool isFullWidthQuad = (x <= 1.0f && (x + w) >= virtW - 1.0f);
        const bool isFullHeightQuad = (y <= 1.0f && (y + h) >= virtH - 1.0f);
        const bool isFullscreenQuad = isFullWidthQuad && isFullHeightQuad;
        const auto anchorX = isFullWidthQuad ? chrome::renderer::HudAnchorX::Center : subtreeAnchor;

        // 1. Optional background quad (SetBackground)
        // SRC: ChromeEngine2.c:117780 (FUN_100fea00)
        if (!spr->backgroundPath.empty() && w > 0.0f && h > 0.0f) {
            chrome::renderer::VulkanHudQuad bg{};
            bg.x0 = x;
            bg.y0 = y;
            bg.x1 = x + w;
            bg.y1 = y + h;
            bg.u0 = 0.0f;
            bg.v0 = 0.0f;
            bg.u1 = 1.0f;
            bg.v1 = 1.0f;
            bg.r = 1.0f;
            bg.g = 1.0f;
            bg.b = 1.0f;
            bg.a = spr->backgroundAlpha * spr->alpha;
            bg.material_binding = spr->backgroundMaterialBinding;
            bg.anchor_x = anchorX;
            if (isFullscreenQuad && anchorX == chrome::renderer::HudAnchorX::Center) {
                // SRC: Data/Menu/ChromeMenuBackground.scr:380-393, Data/Menu/ChromeLoadingScreen.scr:21-34
                bg.fullscreen_mode = chrome::renderer::ClassifyHudFullscreenMode(
                    static_cast<float>(spr->backgroundWidth),
                    static_cast<float>(spr->backgroundHeight),
                    false);
            }
            outQuads.push_back(bg);
        }

        // 2. Main texture: 9-slice frame or single quad
        // SRC: ChromeEngine2.c:117980-118290 (CSprite::SetupRendering)
        if (spr->activeTextureId > 0 && w > 0.0f && h > 0.0f) {
            const auto* tex = ResolveSpriteTexture(*spr, spr->activeTextureId);
            const uint32_t matBinding = tex ? tex->gpuMaterialBinding : 0u;
            const float u0 = spr->texRect[0];
            const float v0 = spr->texRect[1];
            const float u1 = spr->texRect[2];
            const float v1 = spr->texRect[3];

            if (spr->frameMode && spr->frameCornerW > 0 && spr->frameCornerH > 0) {
                // 9-slice frame: 4x4 grid -> 9 quads (18 triangles)
                // SRC: ChromeEngine2.c:118110-118290
                const float texW = (tex && tex->width > 0) ? static_cast<float>(tex->width) : 256.0f;
                const float texH = (tex && tex->height > 0) ? static_cast<float>(tex->height) : 256.0f;
                const float cw = std::min(static_cast<float>(spr->frameCornerW), w * 0.5f);
                const float ch = std::min(static_cast<float>(spr->frameCornerH), h * 0.5f);
                const float du = static_cast<float>(spr->frameCornerW) / texW;
                const float dv = static_cast<float>(spr->frameCornerH) / texH;

                const float xs[4] = {x, x + cw, x + w - cw, x + w};
                const float ys[4] = {y, y + ch, y + h - ch, y + h};
                const float us[4] = {u0, u0 + du, u1 - du, u1};
                const float vs[4] = {v0, v0 + dv, v1 - dv, v1};

                for (int row = 0; row < 3; ++row) {
                    for (int col = 0; col < 3; ++col) {
                        chrome::renderer::VulkanHudQuad q{};
                        q.x0 = xs[col];
                        q.y0 = ys[row];
                        q.x1 = xs[col + 1];
                        q.y1 = ys[row + 1];
                        q.u0 = us[col];
                        q.v0 = vs[row];
                        q.u1 = us[col + 1];
                        q.v1 = vs[row + 1];
                        q.r = 1.0f;
                        q.g = 1.0f;
                        q.b = 1.0f;
                        q.a = spr->alpha;
                        q.material_binding = matBinding;
                        q.anchor_x = anchorX;
                        ApplyBlendingToQuad(*spr, q);
                        outQuads.push_back(q);
                    }
                }
            } else {
                chrome::renderer::VulkanHudQuad q{};
                q.x0 = x;
                q.y0 = y;
                q.x1 = x + w;
                q.y1 = y + h;
                q.u0 = u0;
                q.v0 = v0;
                q.u1 = u1;
                q.v1 = v1;
                q.r = 1.0f;
                q.g = 1.0f;
                q.b = 1.0f;
                q.a = spr->alpha;
                q.material_binding = matBinding;
                q.anchor_x = anchorX;
                if (spr->activeMaskId > 0 && spr->maskedMaterialBinding != 0) {
                    // SRC: ChromeEngine2.c:118024-118065 (CSprite::SetupRendering), 119151-119201 (FUN_10101aa0)
                    const auto* maskTex = ResolveSpriteTexture(*spr, spr->activeMaskId);
                    const float maskTexW = (maskTex && maskTex->width > 0) ? static_cast<float>(maskTex->width) : w;
                    const float maskTexH = (maskTex && maskTex->height > 0) ? static_cast<float>(maskTex->height) : h;
                    const float scaleX = (std::fabs(spr->maskScale[0]) > 1e-6f) ? spr->maskScale[0] : 1.0f;
                    const float scaleY = (std::fabs(spr->maskScale[1]) > 1e-6f) ? spr->maskScale[1] : 1.0f;
                    const float cosM = std::cos(spr->maskRotRad);
                    const float sinM = std::sin(spr->maskRotRad);
                    const float rawMaskUv[4][2] = {
                        {spr->maskRect[0], spr->maskRect[1]},
                        {spr->maskRect[2], spr->maskRect[1]},
                        {spr->maskRect[2], spr->maskRect[3]},
                        {spr->maskRect[0], spr->maskRect[3]},
                    };
                    q.material_binding = spr->maskedMaterialBinding;
                    q.has_mask = true;
                    for (int c = 0; c < 4; ++c) {
                        const float sx = (rawMaskUv[c][0] * (w / maskTexW) - (spr->maskPos[0] / maskTexW) - 0.5f) / scaleX;
                        const float sy = (rawMaskUv[c][1] * (h / maskTexH) - (spr->maskPos[1] / maskTexH) - 0.5f) / scaleY;
                        q.mask_uv[c][0] = sx * cosM - sy * sinM + 0.5f;
                        q.mask_uv[c][1] = sx * sinM + sy * cosM + 0.5f;
                    }
                }
                if (std::fabs(spr->rotationDeg) > 1e-4f) {
                    q.angle_rad = spr->rotationDeg * (kPi / 180.0f);
                    q.pivot_x = x + w * 0.5f;
                    q.pivot_y = y + h * 0.5f;
                }
                ApplyBlendingToQuad(*spr, q);
                const bool isBottomEdgeProgressBar =
                    spr->parentHandle == 0 && spr->children.empty() && !spr->frameMode &&
                    spr->text.empty() && !q.has_mask && std::fabs(q.angle_rad) <= 1e-4f &&
                    chrome::renderer::IsBottomEdgeProgressBarRect(x, y, w, h, virtW, virtH);
                if (isBottomEdgeProgressBar) {
                    // Bottom-edge loading progress bar (ChromeMenuModule.cProgressBar: pos=(0, H-8),
                    // size=(fPercent*W, 8)) sweeps proportionally from 0 to swapW on any aspect ratio
                    // instead of jumping between Center/Left/Center as w crosses 0.08..0.60 of virtW.
                    // SRC: JavaChromeGame/ChromeMenuModule.java:73-77,198-210,227-235,420-428,
                    //      ChromeEngine2.c:242603-242628 (FUN_101d4660: CLoadingProgress OnLoadingProgress)
                    q.anchor_x = chrome::renderer::HudAnchorX::Left;
                    q.fullscreen_mode = chrome::renderer::HudFullscreenMode::StretchFullWidth;
                } else if (isFullscreenQuad && anchorX == chrome::renderer::HudAnchorX::Center &&
                    !q.has_mask && std::fabs(q.angle_rad) <= 1e-4f &&
                    !q.additive_blend && !q.additive_one_one && !q.multiply_blend) {
                    // Classify 4:3 fullscreen artwork (e.g. ID_BLACKNESS Background_univ.png, ChromeLoadingScreen
                    // Background_loading.png) for aspect-preserving top-aligned edge-to-edge cover fill, while
                    // keeping AVI video 4:3 pillarboxed and uniform tints / 2:1 splash logos / 1:1 binoculars edge-extended.
                    // SRC: ChromeEngine2.c:238867-238930 (FUN_101cf1c0), Data/Menu/ChromeMenuBackground.scr:350-393,
                    //      Data/Menu/ChromeLoadingScreen.scr:21-34, JavaChromeGame/Menu/Intro/MovieModule.java:49-107,
                    //      JavaChromeGame/HUD/HUDCompNiunia.java:400-423, JavaChromeGame/HUD/HUDBinoculars.java:18-28
                    const auto* aviState = FindSpriteAviState(sprH);
                    const bool isAvi = (aviState != nullptr && aviState->playing);
                    const float texW = (tex && tex->width > 0) ? static_cast<float>(tex->width) : 0.0f;
                    const float texH = (tex && tex->height > 0) ? static_cast<float>(tex->height) : 0.0f;
                    const float sampledW = std::fabs(u1 - u0) * texW;
                    const float sampledH = std::fabs(v1 - v0) * texH;
                    q.fullscreen_mode = chrome::renderer::ClassifyHudFullscreenMode(sampledW, sampledH, isAvi);
                }
                outQuads.push_back(q);
            }
        }

        // 3. Text glyphs (DisplayText + ESpriteText alignment)
        // SRC: ChromeEngine2.c:117810 (CFontText), ESpriteText.java:1-29 (RE-026 section 4.5), RE-022 section 4
        if (!spr->text.empty()) {
            if (const RuntimeLoadedFont* font = FindLoadedFont(spr->fontId)) {
                const float scale = (spr->fontScale > 0.0f) ? spr->fontScale : 1.0f;
                const float lineH = static_cast<float>(font->fontHeight) * scale;
                const bool multiline = (spr->textPosFlags & kSpriteTextMultiline) != 0;
                const bool isLeftAlignedText =
                    (spr->textPosFlags & (kSpriteTextHorizMiddle | kSpriteTextHorizRight)) == 0;
                // Top-level full/near-full-width left-aligned text bars (e.g. movie subtitles created by
                // ChromeModule.OnShowSubtitle with nSubtitlesLeftMargin=10 and ESpriteText.MULTILINE)
                // anchor text to the left edge of the widescreen viewport while their background strip
                // keeps Center anchoring so BuildHud2DBatches extends it across pillarbox margins.
                // SRC: JavaChromeGame/ChromeModule.java (OnShowSubtitle: nSubtitlesLeftMargin=10, ESpriteText.MULTILINE),
                //      docs/re/RE-022-pre-mission-cutscenes-and-dialogs.md §4
                const bool isFullWidthLeftText =
                    !spr->frameMode && spr->parentHandle == 0 && spr->children.empty() &&
                    isLeftAlignedText && x >= 0.0f && x <= 0.03f * virtW && (x + w) >= 0.90f * virtW;
                const auto textAnchorX = isFullWidthLeftText ? chrome::renderer::HudAnchorX::Left : anchorX;

                std::vector<std::string> lines;
                if (multiline) {
                    lines = SplitSpriteTextLines(*spr, spr->text);
                } else {
                    lines.push_back(spr->text);
                }

                const float totalTextH = lineH * static_cast<float>(lines.size());
                float baseY = y + spr->textPos[1] + spr->fontCharsShiftV;
                if ((spr->textPosFlags & kSpriteTextVertMiddle) != 0) {
                    baseY = y + (h - totalTextH) * 0.5f + spr->textPos[1] + spr->fontCharsShiftV;
                } else if ((spr->textPosFlags & kSpriteTextVertBottom) != 0) {
                    baseY = y + (h - totalTextH) + spr->textPos[1] + spr->fontCharsShiftV;
                }
                baseY = std::floor(baseY);

                for (size_t li = 0; li < lines.size(); ++li) {
                    const std::string& line = lines[li];
                    float lineW = 0.0f;
                    for (unsigned char c : line) {
                        lineW += font->glyphs[c].width * scale;
                    }
                    float cursorX = x + spr->textPos[0];
                    if ((spr->textPosFlags & kSpriteTextHorizMiddle) != 0) {
                        cursorX = x + (w - lineW) * 0.5f + spr->textPos[0];
                    } else if ((spr->textPosFlags & kSpriteTextHorizRight) != 0) {
                        cursorX = x + (w - lineW) + spr->textPos[0];
                    }
                    cursorX = std::floor(cursorX);
                    const float lineY = baseY + static_cast<float>(li) * lineH;

                    for (unsigned char c : line) {
                        const auto& g = font->glyphs[c];
                        const float gw = g.width * scale;
                        if (gw > 0.0f && c > ' ') {
                            chrome::renderer::VulkanHudQuad gq{};
                            gq.x0 = cursorX;
                            gq.y0 = lineY;
                            gq.x1 = cursorX + gw;
                            gq.y1 = lineY + lineH;
                            gq.u0 = g.u1;
                            gq.v0 = g.v1;
                            gq.u1 = g.u2;
                            gq.v1 = g.v2;
                            gq.r = spr->textColor[0];
                            gq.g = spr->textColor[1];
                            gq.b = spr->textColor[2];
                            gq.a = spr->textColor[3] * spr->alpha;
                            gq.material_binding = font->gpuMaterialBinding;
                            gq.anchor_x = textAnchorX;
                            outQuads.push_back(gq);
                        }
                        cursorX += gw;
                    }
                }
            }
        }

        // 4. Children in list order (last child rendered on top)
        for (uint32_t childH : spr->children) {
            collectRecursive(childH, subtreeAnchor);
        }
    };

    for (uint32_t rootH : mod.spriteMgr.rootSprites) {
        collectRecursive(rootH, chrome::renderer::HudAnchorX::Center);
    }
}

void RuntimeJniBridge::CollectActiveModulesSpritesToHudQuads(
    std::vector<chrome::renderer::VulkanHudQuad>& outQuads) const {
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (const auto* mod = FindModule(modH); mod && mod->active && !mod->deletedInEngine) {
            CollectModuleSpritesToHudQuads(*mod, outQuads);
        }
    }
}

void RuntimeJniBridge::CollectActiveModulesSpritesToHudQuads(
    std::vector<chrome::renderer::VulkanHudQuad>& outQuads,
    bool renderAfterSprites) const {
    // SRC: ChromeEngine2.c:238890-238975 (FUN_101cf1c0 CGame::Render: CModule+0xd90 renderAfterSprites pass 0 / pass 1)
    for (uint32_t modH : gameState_.activeModuleHandles) {
        if (const auto* mod = FindModule(modH);
            mod && mod->active && !mod->deletedInEngine && mod->renderAfterSprites == renderAfterSprites) {
            CollectModuleSpritesToHudQuads(*mod, outQuads);
        }
    }
}

} // namespace chrome::jvm
