#include "jvm/jni_bridge.h"

#include "assets/texture_decoder.h"
#include "core/diagnostics.h"
#include "fx/fx_manager.h"
#include "fx/fx_registry.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_set>

namespace chrome::jvm {

using detail::JStringToStdString;

namespace {

// Resolves a field up the Java class hierarchy and reads its numeric value as float.
// SRC: ChromeEngine2.c:165180-165350 (FUN_101497a0 / FUN_100a0630)
bool ReadJavaFieldFloat(JNIEnv* env, jobject obj, const std::string& fieldName, float& outVal) {
    if (!env || !obj || fieldName.empty()) return false;
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;

    bool found = false;
    jclass cur = cls;
    while (cur) {
        if (jfieldID fid = env->GetFieldID(cur, fieldName.c_str(), "F")) {
            outVal = env->GetFloatField(obj, fid);
            found = true;
            break;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();

        if (jfieldID fid = env->GetFieldID(cur, fieldName.c_str(), "D")) {
            outVal = static_cast<float>(env->GetDoubleField(obj, fid));
            found = true;
            break;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();

        if (jfieldID fid = env->GetFieldID(cur, fieldName.c_str(), "I")) {
            outVal = static_cast<float>(env->GetIntField(obj, fid));
            found = true;
            break;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();

        if (jfieldID fid = env->GetFieldID(cur, fieldName.c_str(), "Z")) {
            outVal = (env->GetBooleanField(obj, fid) == JNI_TRUE) ? 1.0f : 0.0f;
            found = true;
            break;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();

        jclass superCls = env->GetSuperclass(cur);
        if (cur != cls) env->DeleteLocalRef(cur);
        cur = superCls;
    }
    if (cur && cur != cls) env->DeleteLocalRef(cur);
    env->DeleteLocalRef(cls);
    return found;
}

bool ReadJavaFieldString(JNIEnv* env, jobject obj, const std::string& fieldName, std::string& outStr) {
    if (!env || !obj || fieldName.empty()) return false;
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;

    bool found = false;
    jclass cur = cls;
    while (cur) {
        if (jfieldID fid = env->GetFieldID(cur, fieldName.c_str(), "Ljava/lang/String;")) {
            jobject strObj = env->GetObjectField(obj, fid);
            if (strObj) {
                outStr = JStringToStdString(env, static_cast<jstring>(strObj));
                env->DeleteLocalRef(strObj);
                found = true;
            }
            break;
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();

        jclass superCls = env->GetSuperclass(cur);
        if (cur != cls) env->DeleteLocalRef(cur);
        cur = superCls;
    }
    if (cur && cur != cls) env->DeleteLocalRef(cur);
    env->DeleteLocalRef(cls);
    return found;
}

chrome::fx::FxDynFieldResolver MakeDynResolver(JNIEnv* env, jobject targetObj) {
    chrome::fx::FxDynFieldResolver r{};
    if (env && targetObj) {
        r.readFloat = [env, targetObj](const std::string& field, float& outVal) {
            return ReadJavaFieldFloat(env, targetObj, field, outVal);
        };
        r.readString = [env, targetObj](const std::string& field, std::string& outStr) {
            return ReadJavaFieldString(env, targetObj, field, outStr);
        };
    }
    return r;
}

bool RegisterClassNativesFx(JNIEnv* env,
                            const char* className,
                            const JNINativeMethod* methods,
                            size_t count,
                            std::string& outError) {
    jclass cls = env->FindClass(className);
    if (!cls) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        outError = std::string("RegisterNatives(FX) FindClass failed for ") + className;
        return false;
    }
    const jint rc = env->RegisterNatives(cls, methods, static_cast<jint>(count));
    env->DeleteLocalRef(cls);
    if (rc != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        outError = std::string("RegisterNatives(FX) failed for ") + className;
        return false;
    }
    return true;
}

// ============================================================================
// FXTexture (5 native methods)
// SRC: JavaChromeEngine/FXTexture.java:1-38, ChromeEngine2.c:187822 (FUN_1017c240)
// ============================================================================

void JNICALL JniFxTexTexture(JNIEnv* env, jobject, jstring name) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().BeginTexture(JStringToStdString(env, name));
    }
}

void JNICALL JniFxTexFile(JNIEnv* env, jobject, jstring path) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().SetTextureFile(JStringToStdString(env, path), false);
    }
}

void JNICALL JniFxTexFileHQ(JNIEnv* env, jobject, jstring path) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().SetTextureFile(JStringToStdString(env, path), true);
    }
}

void JNICALL JniFxTexRect(JNIEnv*, jobject, jint minX, jint minY, jint maxX, jint maxY) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().AddTextureRect(minX, minY, maxX, maxY);
    }
}

void JNICALL JniFxTexMultiRect(JNIEnv*, jobject,
                               jint minX, jint minY,
                               jint max1X, jint max1Y,
                               jint max2X, jint max2Y) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().AddTextureMultiRect(minX, minY, max1X, max1Y, max2X, max2Y);
    }
}

// ============================================================================
// FX (125 native methods)
// SRC: JavaChromeEngine/FX.java:1-435, ChromeEngine2.c:165980-166100, 187901
// ============================================================================

void JNICALL JniFxSequence(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginSequence(JStringToStdString(env, s));
}
void JNICALL JniFxTexture(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTexture(JStringToStdString(env, s));
}
void JNICALL JniFxExpl(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginExpl();
}
void JNICALL JniFxTrace(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginTrace(JStringToStdString(env, s), chrome::fx::FxTraceKind::Plain);
}
void JNICALL JniFxTraceClipped(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginTrace(JStringToStdString(env, s), chrome::fx::FxTraceKind::Clipped);
}
void JNICALL JniFxTraceProjected(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginTrace(JStringToStdString(env, s), chrome::fx::FxTraceKind::Projected);
}
void JNICALL JniFxBlind(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginBlind(JStringToStdString(env, s));
}
void JNICALL JniFxLight(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginLight();
}
void JNICALL JniFxDrawPriority(JNIEnv*, jobject, jint p) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDrawPriority(p);
}
void JNICALL JniFxSymCoords(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetSymCoords(v);
}
void JNICALL JniFxSymCoordsDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetSymCoordsDyn(JStringToStdString(env, s));
}
void JNICALL JniFxTowardsToCamera(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTowardsToCamera(v);
}
void JNICALL JniFxTowardsToCameraDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTowardsToCameraDyn(JStringToStdString(env, s));
}
void JNICALL JniFxPosition(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectPosition(chrome::fx::FxChannelMode::StaticOrAnim);
}
void JNICALL JniFxOffset(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectOffset();
}
void JNICALL JniFxRandomPosition(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectPosition(chrome::fx::FxChannelMode::Random);
}
void JNICALL JniFxRandomAnimPosition(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectPosition(chrome::fx::FxChannelMode::RandomAnim);
}
void JNICALL JniFxRotation(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectRotation(chrome::fx::FxChannelMode::StaticOrAnim);
}
void JNICALL JniFxRandomRotation(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectRotation(chrome::fx::FxChannelMode::Random);
}
void JNICALL JniFxRandomAnimRotation(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectRotation(chrome::fx::FxChannelMode::RandomAnim);
}
void JNICALL JniFxRandomRotationFactor(JNIEnv*, jobject, jdouble mn, jdouble mx) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRandomRotationFactor(mn, mx);
}
void JNICALL JniFxSize(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectSize(chrome::fx::FxChannelMode::StaticOrAnim);
}
void JNICALL JniFxRandomSize(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectSize(chrome::fx::FxChannelMode::Random);
}
void JNICALL JniFxRandomAnimSize(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectSize(chrome::fx::FxChannelMode::RandomAnim);
}
void JNICALL JniFxAlpha(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectAlpha(chrome::fx::FxChannelMode::StaticOrAnim);
}
void JNICALL JniFxRandomAlpha(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectAlpha(chrome::fx::FxChannelMode::Random);
}
void JNICALL JniFxRandomAnimAlpha(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectAlpha(chrome::fx::FxChannelMode::RandomAnim);
}
void JNICALL JniFxV1(JNIEnv*, jobject, jdouble x) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValue1(x);
}
void JNICALL JniFxVDyn1(JNIEnv* env, jobject, jstring x) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValueDyn1(JStringToStdString(env, x));
}
void JNICALL JniFxV2(JNIEnv*, jobject, jdouble x, jdouble y) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValue2(x, y);
}
void JNICALL JniFxVDyn2(JNIEnv* env, jobject, jstring x, jstring y) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValueDyn2(JStringToStdString(env, x), JStringToStdString(env, y));
}
void JNICALL JniFxV3(JNIEnv*, jobject, jdouble x, jdouble y, jdouble z) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValue3(x, y, z);
}
void JNICALL JniFxVDyn3(JNIEnv* env, jobject, jstring x, jstring y, jstring z) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValueDyn3(JStringToStdString(env, x), JStringToStdString(env, y), JStringToStdString(env, z));
}
void JNICALL JniFxV4(JNIEnv*, jobject, jdouble x, jdouble y, jdouble z, jdouble w) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValue4(x, y, z, w);
}
void JNICALL JniFxVDyn4(JNIEnv* env, jobject, jstring x, jstring y, jstring z, jstring w) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().PushValueDyn4(JStringToStdString(env, x), JStringToStdString(env, y), JStringToStdString(env, z), JStringToStdString(env, w));
}
void JNICALL JniFxDelay(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().AddDelay(d);
}
void JNICALL JniFxDuration(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDuration(d);
}
void JNICALL JniFxDurationDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDurationDyn(JStringToStdString(env, s));
}
void JNICALL JniFxSeqDuration(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetSeqDuration(d);
}
void JNICALL JniFxSeqDurationDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetSeqDurationDyn(JStringToStdString(env, s));
}
void JNICALL JniFxRepeat(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRepeat(d);
}
void JNICALL JniFxRepeatDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRepeatDyn(JStringToStdString(env, s));
}
void JNICALL JniFxTextureRepeat(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTextureRepeat(d);
}
void JNICALL JniFxLightRange(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetLightRange(d);
}
void JNICALL JniFxLightRangeDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetLightRangeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxLightColor(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectLightColor();
}
void JNICALL JniFxBlindColor(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectBlindColor();
}
void JNICALL JniFxBlindRenderLast(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetBlindRenderLast(n);
}
void JNICALL JniFxBlindBlendType(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetBlindBlendType(n);
}
void JNICALL JniFxNoFog(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetNoFog();
}
void JNICALL JniFxBlendMode(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetBlendMode(n);
}
void JNICALL JniFxBlendModeDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetBlendModeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxExecTrace(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().AddExecuteFXTrace(JStringToStdString(env, s), false);
}
void JNICALL JniFxExecTraceDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().AddExecuteFXTrace(JStringToStdString(env, s), true);
}
void JNICALL JniFxExecSeq(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().AddExecuteFX(JStringToStdString(env, s), false);
}
void JNICALL JniFxExecSeqDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().AddExecuteFX(JStringToStdString(env, s), true);
}
void JNICALL JniFxRain(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginRain(JStringToStdString(env, s));
}
void JNICALL JniFxRainType(JNIEnv*, jobject, jint m) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainType(m);
}
void JNICALL JniFxCapacity(JNIEnv*, jobject, jint c) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetCapacity(c);
}
void JNICALL JniFxCapacityDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetCapacityDyn(JStringToStdString(env, s));
}
void JNICALL JniFxDensity(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDensity(d);
}
void JNICALL JniFxDensityDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDensityDyn(JStringToStdString(env, s));
}
void JNICALL JniFxDirection(JNIEnv*, jobject, jobject vecObj) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float v[3] = {0.0f, -1.0f, 0.0f};
        b->ReadJavaVector(vecObj, v);
        b->FxRegistry().SetDirection(v[0], v[1], v[2]);
    }
}
void JNICALL JniFxDirectionDyn(JNIEnv* env, jobject, jstring fx, jstring fy, jstring fz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().SetDirectionDyn(JStringToStdString(env, fx), JStringToStdString(env, fy), JStringToStdString(env, fz));
    }
}
void JNICALL JniFxRainMinVelocity(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainMinVelocity(d);
}
void JNICALL JniFxRainMinVelocityDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainMinVelocityDyn(JStringToStdString(env, s));
}
void JNICALL JniFxRainMaxVelocity(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainMaxVelocity(d);
}
void JNICALL JniFxRainMaxVelocityDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainMaxVelocityDyn(JStringToStdString(env, s));
}
void JNICALL JniFxDirVariationAngle(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDirVariationAngle(d);
}
void JNICALL JniFxDirVariationAngleDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDirVariationAngleDyn(JStringToStdString(env, s));
}
void JNICALL JniFxRainTurbSpeed(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainTurbulencySpeed(d);
}
void JNICALL JniFxRainTurbSpeedDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainTurbulencySpeedDyn(JStringToStdString(env, s));
}
void JNICALL JniFxRainTurbAmp(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainTurbulencyAmplitude(d);
}
void JNICALL JniFxRainTurbAmpDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainTurbulencyAmplitudeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxRainCubeSize(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainCubeSize(d);
}
void JNICALL JniFxRainCubeSizeDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetRainCubeSizeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleSystem(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginParticleSystem(JStringToStdString(env, s));
}
void JNICALL JniFxEmiterSize(JNIEnv*, jobject, jdouble cx, jdouble cy) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterSize(cx, cy);
}
void JNICALL JniFxEmiterSizeDyn(JNIEnv* env, jobject, jstring cx, jstring cy) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterSizeDyn(JStringToStdString(env, cx), JStringToStdString(env, cy));
}
void JNICALL JniFxEmiterLifeTime(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterLifeTime(d);
}
void JNICALL JniFxEmiterLifeTimeDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterLifeTimeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxEmiterParticleCount(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterParticleCount(n);
}
void JNICALL JniFxEmiterParticleCountDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterParticleCountDyn(JStringToStdString(env, s));
}
void JNICALL JniFxEmiterContinuous(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterContinuous(n);
}
void JNICALL JniFxEmiterContinuousDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetEmiterContinuousDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleLifeTime(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleLifeTime(d);
}
void JNICALL JniFxParticleLifeTimeDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleLifeTimeDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleDirVariation(JNIEnv*, jobject, jdouble ax, jdouble ay) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleDirVariation(ax, ay);
}
void JNICALL JniFxParticleDirVariationDyn(JNIEnv* env, jobject, jstring ax, jstring ay) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleDirVariationDyn(JStringToStdString(env, ax), JStringToStdString(env, ay));
}
void JNICALL JniFxParticleMass(JNIEnv*, jobject, jdouble m) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleMass(m);
}
void JNICALL JniFxParticleMassDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleMassDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleVelocity(JNIEnv*, jobject, jdouble v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleVelocity(v);
}
void JNICALL JniFxParticleVelocityDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleVelocityDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleRandomVelocity(JNIEnv*, jobject, jdouble mn, jdouble mx) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleRandomVelocity(mn, mx);
}
void JNICALL JniFxParticleForce(JNIEnv*, jobject, jobject vecObj) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float v[3] = {0.0f, 0.0f, 0.0f};
        b->ReadJavaVector(vecObj, v);
        b->FxRegistry().SetParticleForce(v[0], v[1], v[2]);
    }
}
void JNICALL JniFxParticleForceDyn(JNIEnv* env, jobject, jstring fx, jstring fy, jstring fz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->FxRegistry().SetParticleForceDyn(JStringToStdString(env, fx), JStringToStdString(env, fy), JStringToStdString(env, fz));
    }
}
void JNICALL JniFxParticle(JNIEnv*, jobject, jint type) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginParticle(type);
}
void JNICALL JniFxParticleTrace(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrace(JStringToStdString(env, s), false);
}
void JNICALL JniFxParticleTraceDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrace(JStringToStdString(env, s), true);
}
void JNICALL JniFxParticleTraceLink(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTraceLinkToObject(n);
}
void JNICALL JniFxParticleTail(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginParticleTail();
}
void JNICALL JniFxTailRepeat(JNIEnv*, jobject, jdouble d) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTailRepeat(d);
}
void JNICALL JniFxTailRepeatDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetTailRepeatDyn(JStringToStdString(env, s));
}
void JNICALL JniFxParticleTrailLength(JNIEnv*, jobject, jint len) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrailLength(len);
}
void JNICALL JniFxParticleTrailWidth(JNIEnv*, jobject, jfloat w) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrailWidth(w);
}
void JNICALL JniFxParticleTrailTexture(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrailTexture(JStringToStdString(env, s));
}
void JNICALL JniFxParticleTrailBlendMode(JNIEnv*, jobject, jint m) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrailBlendMode(m);
}
void JNICALL JniFxParticleTrailLengthenSpeed(JNIEnv*, jobject, jfloat s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTrailLengthenSpeed(s);
}
void JNICALL JniFxParticleTraceEvery(JNIEnv*, jobject, jint e) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleTraceEvery(e);
}
void JNICALL JniFxParticleReflTraceEvery(JNIEnv*, jobject, jint e) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleReflectionTraceEvery(e);
}
void JNICALL JniFxParticleReflSpeedAtten(JNIEnv*, jobject, jfloat a) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetParticleReflectionSpeedAttenuation(a);
}
void JNICALL JniFxMesh(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginMesh();
}
void JNICALL JniFxMeshFile(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetMeshFile(JStringToStdString(env, s), false);
}
void JNICALL JniFxMeshFileDyn(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetMeshFile(JStringToStdString(env, s), true);
}
void JNICALL JniFxMeshPieces(JNIEnv*, jobject, jobject vecObj) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        float v[3] = {1.0f, 1.0f, 1.0f};
        b->ReadJavaVector(vecObj, v);
        b->FxRegistry().SetMeshPieces(v[0], v[1], v[2]);
    }
}
void JNICALL JniFxScale(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SelectScale();
}
void JNICALL JniFxMeshPart(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetMeshPart(JStringToStdString(env, s));
}
void JNICALL JniFxDepthTestDisable(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetDepthTestDisable();
}
void JNICALL JniFxLensFlare(JNIEnv* env, jobject, jstring s) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().BeginLensFlare(JStringToStdString(env, s));
}
void JNICALL JniFxFlareNoRaytrace(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareNoRaytrace();
}
void JNICALL JniFxFlareLensCount(JNIEnv*, jobject, jint n) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareLensCount(n);
}
void JNICALL JniFxFlareFade(JNIEnv*, jobject, jdouble fi, jdouble fo) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareFade(fi, fo);
}
void JNICALL JniFxFlareRange(JNIEnv*, jobject, jdouble r, jdouble ar) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareRange(r, ar);
}
void JNICALL JniFxFlareLensSize(JNIEnv*, jobject, jdouble sz, jdouble add) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareLensSize(sz, add);
}
void JNICALL JniFxFlareFirstLen(JNIEnv* env, jobject, jstring s, jfloat sz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->FxRegistry().SetFlareFirstLen(JStringToStdString(env, s), sz);
}

// ============================================================================
// GameObject FX Execution, Trace, LensFlare, Blind, Rain & TerrainTrace (77 methods)
// SRC: ChromeEngine2.c:173008-173296, 174085-175220, 181523, 185970-186280
// ============================================================================

jint ExecuteFxCommon(JNIEnv* env, jobject self, jobject coObj, jint elemIdx, jstring elemNameStr,
                     jstring fxNameStr, jobject posObj, jobject normObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    auto* mgr = b->ResolveFxManagerForCaller(coObj ? coObj : self);
    if (!mgr) return -1;

    float pos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    float norm[3] = {0.0f, 1.0f, 0.0f};
    const bool hasNorm = (normObj != nullptr && b->ReadJavaVector(normObj, norm));
    const uint32_t attachH = coObj ? b->ReadThisIdFromJava(coObj) : 0u;
    const std::string elemName = elemNameStr ? JStringToStdString(env, elemNameStr) : std::string();
    const auto dyn = MakeDynResolver(env, coObj ? coObj : self);

    return mgr->ExecuteFX(JStringToStdString(env, fxNameStr), pos, hasNorm ? norm : nullptr,
                          attachH, elemIdx, elemName, &dyn);
}

jint JNICALL JniGoExecuteFX_SV(JNIEnv* env, jobject self, jstring n, jobject p) {
    return ExecuteFxCommon(env, self, nullptr, -1, nullptr, n, p, nullptr);
}
jint JNICALL JniGoExecuteFX_CSV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p) {
    return ExecuteFxCommon(env, self, co, -1, nullptr, n, p, nullptr);
}
jint JNICALL JniGoExecuteFX_CISV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p) {
    return ExecuteFxCommon(env, self, co, ei, nullptr, n, p, nullptr);
}
jint JNICALL JniGoExecuteFX_CSSV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p) {
    return ExecuteFxCommon(env, self, co, -1, en, n, p, nullptr);
}
jint JNICALL JniGoExecuteFX_SVV(JNIEnv* env, jobject self, jstring n, jobject p, jobject norm) {
    return ExecuteFxCommon(env, self, nullptr, -1, nullptr, n, p, norm);
}
jint JNICALL JniGoExecuteFX_CSVV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p, jobject norm) {
    return ExecuteFxCommon(env, self, co, -1, nullptr, n, p, norm);
}
jint JNICALL JniGoExecuteFX_CISVV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p, jobject norm) {
    return ExecuteFxCommon(env, self, co, ei, nullptr, n, p, norm);
}
jint JNICALL JniGoExecuteFX_CSSVV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p, jobject norm) {
    return ExecuteFxCommon(env, self, co, -1, en, n, p, norm);
}

jboolean JNICALL JniGoDeleteFXSequence(JNIEnv*, jobject self, jint id) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return (mgr && mgr->DeleteFXSequence(id)) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniGoRelinkFX2(JNIEnv*, jobject self, jobject fromObj, jobject toObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr || !fromObj) return;
    mgr->RelinkFX(b->ReadThisIdFromJava(fromObj), toObj ? b->ReadThisIdFromJava(toObj) : 0u);
}

void JNICALL JniGoRelinkFX1(JNIEnv*, jobject self, jobject fromObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr || !fromObj) return;
    mgr->RelinkFX(b->ReadThisIdFromJava(fromObj), 0u);
}

// ExecuteParticleSystem (8 overloads)
jint ExecuteParticleCommon(JNIEnv* env, jobject self, jobject coObj, jint elemIdx, jstring elemNameStr,
                           jstring psNameStr, jobject posObj, jobject normObj,
                           jobject extraVelObj, jobject extraForceObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    auto* mgr = b->ResolveFxManagerForCaller(coObj ? coObj : self);
    if (!mgr) return -1;

    float pos[3] = {0.0f, 0.0f, 0.0f};
    float norm[3] = {0.0f, 1.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    if (normObj) b->ReadJavaVector(normObj, norm);
    float eVel[3] = {0.0f, 0.0f, 0.0f};
    float eForce[3] = {0.0f, 0.0f, 0.0f};
    const bool hasVel = (extraVelObj != nullptr && b->ReadJavaVector(extraVelObj, eVel));
    const bool hasForce = (extraForceObj != nullptr && b->ReadJavaVector(extraForceObj, eForce));
    const uint32_t attachH = coObj ? b->ReadThisIdFromJava(coObj) : 0u;
    const std::string elemName = elemNameStr ? JStringToStdString(env, elemNameStr) : std::string();
    const auto dyn = MakeDynResolver(env, coObj ? coObj : self);

    return mgr->ExecuteParticleSystem(JStringToStdString(env, psNameStr), pos, norm,
                                      hasVel ? eVel : nullptr, hasForce ? eForce : nullptr,
                                      attachH, elemIdx, elemName, &dyn);
}

jint JNICALL JniGoExecPS_SVV(JNIEnv* env, jobject self, jstring n, jobject p, jobject d) {
    return ExecuteParticleCommon(env, self, nullptr, -1, nullptr, n, p, d, nullptr, nullptr);
}
jint JNICALL JniGoExecPS_CSVV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p, jobject d) {
    return ExecuteParticleCommon(env, self, co, -1, nullptr, n, p, d, nullptr, nullptr);
}
jint JNICALL JniGoExecPS_CISVV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p, jobject d) {
    return ExecuteParticleCommon(env, self, co, ei, nullptr, n, p, d, nullptr, nullptr);
}
jint JNICALL JniGoExecPS_CSSVV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p, jobject d) {
    return ExecuteParticleCommon(env, self, co, -1, en, n, p, d, nullptr, nullptr);
}
jint JNICALL JniGoExecPS_SVVVV(JNIEnv* env, jobject self, jstring n, jobject p, jobject d, jobject v, jobject f) {
    return ExecuteParticleCommon(env, self, nullptr, -1, nullptr, n, p, d, v, f);
}
jint JNICALL JniGoExecPS_CSVVVV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p, jobject d, jobject v, jobject f) {
    return ExecuteParticleCommon(env, self, co, -1, nullptr, n, p, d, v, f);
}
jint JNICALL JniGoExecPS_CISVVVV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p, jobject d, jobject v, jobject f) {
    return ExecuteParticleCommon(env, self, co, ei, nullptr, n, p, d, v, f);
}
jint JNICALL JniGoExecPS_CSSVVVV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p, jobject d, jobject v, jobject f) {
    return ExecuteParticleCommon(env, self, co, -1, en, n, p, d, v, f);
}

// ExecuteFXTrace* / DeleteFXTrace (9 methods)
// SRC: ChromeEngine2.c:173095-173168 (FUN_101630c0), 174364-174505, GameObject.java:960-982
jint ExecuteTraceCommon(JNIEnv* env, jobject self, jobject coObj, jint elemIdx, jstring elemNameStr,
                        jstring trNameStr, jobject posObj, jobject normObj, jint projectedBoneElemIdx = -1) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    auto* mgr = b->ResolveFxManagerForCaller(coObj ? coObj : self);
    if (!mgr) return -1;

    float pos[3] = {0.0f, 0.0f, 0.0f};
    float norm[3] = {0.0f, 1.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    if (normObj) b->ReadJavaVector(normObj, norm);
    const uint32_t attachH = coObj ? b->ReadThisIdFromJava(coObj) : 0u;
    const std::string elemName = elemNameStr ? JStringToStdString(env, elemNameStr) : std::string();
    const auto dyn = MakeDynResolver(env, coObj ? coObj : self);

    // Resolve owner module's collision world and terrain sampler for CFXTraceClipped / CFXTerrainTraceProjected
    // SRC: ChromeEngine2.c:189150-189400 (FUN_1017eb30), 194183 (FUN_10185590)
    const chrome::scene::RuntimeCollisionWorld* coll = nullptr;
    const chrome::scene::RuntimeTerrainSampler* terr = nullptr;
    if (auto* obj = b->FindObject(b->ReadThisIdFromJava(coObj ? coObj : self))) {
        if (auto* mod = b->ResolveOwnerModule(obj)) {
            coll = &mod->collisionWorld;
            terr = &mod->terrainSampler;
        }
    } else if (auto* activeMod = b->FindModule(b->ActiveModuleHandle())) {
        coll = &activeMod->collisionWorld;
        terr = &activeMod->terrainSampler;
    }

    return mgr->ExecuteFXTrace(JStringToStdString(env, trNameStr), pos, norm,
                               attachH, elemIdx, elemName, &dyn, coll, terr, projectedBoneElemIdx);
}

jint JNICALL JniGoExecTrace_SVV(JNIEnv* env, jobject self, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, nullptr, -1, nullptr, n, p, d);
}
jint JNICALL JniGoExecTrace_CSVV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, -1, nullptr, n, p, d);
}
jint JNICALL JniGoExecTrace_CISVV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, ei, nullptr, n, p, d);
}
jint JNICALL JniGoExecTrace_CSSVV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, -1, en, n, p, d);
}
// SRC: GameObject.java:973-975, Pawn.java:678, ChromeEngine2.c:173153-173165 (FUN_101630c0), 191797 (FUN_10182560)
jint JNICALL JniGoExecTraceProj_CISVV(JNIEnv* env, jobject self, jobject co, jint boneElemId, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, boneElemId, nullptr, n, p, d, boneElemId);
}
jint JNICALL JniGoExecTraceProj_CIISVV(JNIEnv* env, jobject self, jobject co, jint ei, jint boneElemId, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, ei, nullptr, n, p, d, boneElemId);
}
jint JNICALL JniGoExecTraceProj_CSISVV(JNIEnv* env, jobject self, jobject co, jstring en, jint boneElemId, jstring n, jobject p, jobject d) {
    return ExecuteTraceCommon(env, self, co, -1, en, n, p, d, boneElemId);
}
jboolean JNICALL JniGoDeleteFXTrace(JNIEnv*, jobject self, jint id) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return (mgr && mgr->DeleteFXTrace(id)) ? JNI_TRUE : JNI_FALSE;
}

// ExecuteFXLensFlare / DeleteFXLensFlare (5 methods)
jint ExecuteLensFlareCommon(JNIEnv* env, jobject self, jobject coObj, jint elemIdx, jstring elemNameStr,
                            jstring flareNameStr, jobject posObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    auto* mgr = b->ResolveFxManagerForCaller(coObj ? coObj : self);
    if (!mgr) return -1;

    float pos[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, pos);
    const uint32_t attachH = coObj ? b->ReadThisIdFromJava(coObj) : 0u;
    const std::string elemName = elemNameStr ? JStringToStdString(env, elemNameStr) : std::string();
    const auto dyn = MakeDynResolver(env, coObj ? coObj : self);

    return mgr->ExecuteFXLensFlare(JStringToStdString(env, flareNameStr), pos,
                                   attachH, elemIdx, elemName, &dyn);
}

jint JNICALL JniGoExecFlare_SV(JNIEnv* env, jobject self, jstring n, jobject p) {
    return ExecuteLensFlareCommon(env, self, nullptr, -1, nullptr, n, p);
}
jint JNICALL JniGoExecFlare_CSV(JNIEnv* env, jobject self, jobject co, jstring n, jobject p) {
    return ExecuteLensFlareCommon(env, self, co, -1, nullptr, n, p);
}
jint JNICALL JniGoExecFlare_CISV(JNIEnv* env, jobject self, jobject co, jint ei, jstring n, jobject p) {
    return ExecuteLensFlareCommon(env, self, co, ei, nullptr, n, p);
}
jint JNICALL JniGoExecFlare_CSSV(JNIEnv* env, jobject self, jobject co, jstring en, jstring n, jobject p) {
    return ExecuteLensFlareCommon(env, self, co, -1, en, n, p);
}
jboolean JNICALL JniGoDeleteFXLensFlare(JNIEnv*, jobject self, jint id) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return (mgr && mgr->DeleteFXLensFlare(id)) ? JNI_TRUE : JNI_FALSE;
}

// ExecuteFXBlind / DeleteFXBlind (2 methods)
jint JNICALL JniGoExecuteFXBlind(JNIEnv* env, jobject self, jstring name, jfloat delaySec) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr) return -1;
    const auto dyn = MakeDynResolver(env, self);
    return mgr->ExecuteFXBlind(JStringToStdString(env, name), delaySec, &dyn);
}

jboolean JNICALL JniGoDeleteFXBlind(JNIEnv*, jobject self, jint id) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return (mgr && mgr->DeleteFXBlind(id)) ? JNI_TRUE : JNI_FALSE;
}

// ExecuteFXMeshPart / DeleteFXMeshPart (controlled stubs per RE-031 §4.2, §7)
// TODO(RE): implement _PARTICLE_PIECE_MESH splitting (FUN_101708f0) if needed in campaign
jint JNICALL JniGoExecuteFXMeshPartStub(JNIEnv*, jobject) {
    CHROME_STUB("GameObject::ExecuteFXMeshPart");
    return -1;
}

jboolean JNICALL JniGoDeleteFXMeshPartStub(JNIEnv*, jobject, jint) {
    CHROME_STUB("GameObject::DeleteFXMeshPart");
    return JNI_FALSE;
}

// FXTerrainTrace* (12 methods)
jint JNICALL JniGoTerrainTraceBegin(JNIEnv* env, jobject self, jstring texName, jfloat width, jfloat fadeTime) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr) return -1;
    return mgr->TerrainTraceBegin(JStringToStdString(env, texName), width, fadeTime);
}
void JNICALL JniGoTerrainTraceEnd(JNIEnv*, jobject self, jint id) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceEnd(id);
}
void JNICALL JniGoTerrainTraceAddPoint(JNIEnv*, jobject self, jint id, jobject posObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr || !posObj) return;
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (b->ReadJavaVector(posObj, p)) mgr->TerrainTraceAddPoint(id, p);
}
void JNICALL JniGoTerrainTraceClearAll(JNIEnv*, jobject self) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceClearAll();
}
void JNICALL JniGoTerrainTraceSetWidth(JNIEnv*, jobject self, jint id, jfloat w) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetWidth(id, w);
}
void JNICALL JniGoTerrainTraceSetColor(JNIEnv*, jobject self, jint id, jfloat r, jfloat g, jfloat bl, jfloat a) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetColor(id, r, g, bl, a);
}
void JNICALL JniGoTerrainTraceSetURemap(JNIEnv*, jobject self, jint id, jfloat u) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetURemap(id, u);
}
void JNICALL JniGoTerrainTraceSetVRemap(JNIEnv*, jobject self, jint id, jfloat v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetVRemap(id, v);
}
void JNICALL JniGoTerrainTraceSetCapacity(JNIEnv*, jobject self, jint c) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetCapacity(c);
}
jint JNICALL JniGoTerrainTraceGetCapacity(JNIEnv*, jobject self) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return mgr ? mgr->TerrainTraceGetCapacity() : 0;
}
void JNICALL JniGoTerrainTraceSetPolygonOffset(JNIEnv*, jobject self, jfloat off) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->TerrainTraceSetPolygonOffset(off);
}
jfloat JNICALL JniGoTerrainTraceGetPolygonOffset(JNIEnv*, jobject self) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    return mgr ? mgr->TerrainTraceGetPolygonOffset() : 0.0f;
}

// Rain (AddRain / StartRain / StopRain + FXRainHMap* + 20x FXRainSet*)
void JNICALL JniGoAddRain(JNIEnv* env, jobject self, jstring n) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->AddRain(JStringToStdString(env, n));
}
void JNICALL JniGoStartRain(JNIEnv* env, jobject self, jstring n) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->StartRain(JStringToStdString(env, n));
}
void JNICALL JniGoStopRain(JNIEnv* env, jobject self, jstring n) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->StopRain(JStringToStdString(env, n));
}
jfloat JNICALL JniGoRainHMapGetHeight(JNIEnv*, jobject self, jfloat x, jfloat z) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0.0f;
    auto* obj = b->FindObject(b->ReadThisIdFromJava(self));
    auto* mod = obj ? b->ResolveOwnerModule(obj) : b->FindModule(b->ActiveModuleHandle());
    auto* mgr = mod ? b->EnsureModuleFxManager(*mod) : nullptr;
    return mgr ? mgr->RainHMapGetHeight(x, z, mod ? &mod->terrainSampler : nullptr) : 0.0f;
}
jfloat JNICALL JniGoRainHMapGetMinimalHeight(JNIEnv*, jobject self, jfloat x0, jfloat z0, jfloat x1, jfloat z1) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0.0f;
    auto* obj = b->FindObject(b->ReadThisIdFromJava(self));
    auto* mod = obj ? b->ResolveOwnerModule(obj) : b->FindModule(b->ActiveModuleHandle());
    auto* mgr = mod ? b->EnsureModuleFxManager(*mod) : nullptr;
    return mgr ? mgr->RainHMapGetMinimalHeight(x0, z0, x1, z1, mod ? &mod->terrainSampler : nullptr) : 0.0f;
}
void JNICALL JniGoRainSetSortDrops(JNIEnv* env, jobject self, jstring n, jboolean v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetSortDrops(JStringToStdString(env, n), v == JNI_TRUE);
}
void JNICALL JniGoRainSetMinVelocity(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetMinVelocity(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetMaxVelocity(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetMaxVelocity(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetMaterial(JNIEnv* env, jobject self, jstring n, jstring m) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetMaterial(JStringToStdString(env, n), JStringToStdString(env, m));
}
void JNICALL JniGoRainSetDrawMode(JNIEnv* env, jobject self, jstring n, jint m) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetDrawMode(JStringToStdString(env, n), m);
}
void JNICALL JniGoRainSetTextureFrames(JNIEnv* env, jobject self, jstring n, jint fx, jint fy) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetTextureFrames(JStringToStdString(env, n), fx, fy);
}
void JNICALL JniGoRainSetFadeDistanceStart(JNIEnv* env, jobject self, jstring n, jdouble d) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetFadeDistanceStart(JStringToStdString(env, n), d);
}
void JNICALL JniGoRainSetDensity(JNIEnv* env, jobject self, jstring n, jdouble d) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetDensity(JStringToStdString(env, n), d);
}
void JNICALL JniGoRainSetCapacity(JNIEnv* env, jobject self, jstring n, jint c) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetCapacity(JStringToStdString(env, n), c);
}
void JNICALL JniGoRainSetTurbSpeed(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetTurbulencySpeed(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetTurbAmp(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetTurbulencyAmplitude(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetSplashProb(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetSplashProbability(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetDirVarAngle(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetDirVariationAngle(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetDirection(JNIEnv* env, jobject self, jstring n, jobject vecObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr;
    if (!mgr || !vecObj) return;
    float d[3] = {0.0f, -1.0f, 0.0f};
    b->ReadJavaVector(vecObj, d);
    mgr->RainSetDirection(JStringToStdString(env, n), d);
}
void JNICALL JniGoRainSetAlpha(JNIEnv* env, jobject self, jstring n, jdouble v) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetAlpha(JStringToStdString(env, n), v);
}
void JNICALL JniGoRainSetDropSize(JNIEnv* env, jobject self, jstring n, jdouble sx, jdouble sy) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetDropSize(JStringToStdString(env, n), sx, sy);
}
void JNICALL JniGoRainSetCubeSize(JNIEnv* env, jobject self, jstring n, jdouble sz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetCubeSize(JStringToStdString(env, n), sz);
}
void JNICALL JniGoRainSetWaterSplash(JNIEnv* env, jobject self, jstring n, jstring fx) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetWaterSplash(JStringToStdString(env, n), JStringToStdString(env, fx));
}
void JNICALL JniGoRainSetConcreteSplash(JNIEnv* env, jobject self, jstring n, jstring fx) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetConcreteSplash(JStringToStdString(env, n), JStringToStdString(env, fx));
}
void JNICALL JniGoRainSetDropsRotation(JNIEnv* env, jobject self, jstring n, jdouble rMin, jdouble rMax) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mgr = b ? b->ResolveFxManagerForCaller(self) : nullptr) mgr->RainSetDropsRotation(JStringToStdString(env, n), rMin, rMax);
}

} // namespace

// ============================================================================
// RuntimeJniBridge FX Registration & Initialization
// ============================================================================

// Resolves world transform of an attached ControlObject and optional .3da mesh element/bone.
// SRC: ChromeEngine2.c:172319-172395 (FUN_10162210 CFXObject::GetWorldMatrix),
//      ChromeEngine2.c:31601-31620 (FUN_1002af70 CMeshHierarchy::FindElement),
//      JavaChromeEngine/Enums/EFlags.java:59 (_ALWAYS_ON_TOP = 0x0200)
bool RuntimeJniBridge::ResolveFxAttachmentTransform(uint32_t objHandle,
                                                    int32_t elemIdx,
                                                    const std::string& elemName,
                                                    chrome::fx::FxObjectTransform& outTransform) const {
    const auto* co = FindControlObject(objHandle);
    if (!co || co->deletedInEngine) return false;

    float m[16] = {
        co->basisRight[0] * co->scale[0],   co->basisRight[1] * co->scale[0],   co->basisRight[2] * co->scale[0],   0.0f,
        co->basisUp[0] * co->scale[1],      co->basisUp[1] * co->scale[1],      co->basisUp[2] * co->scale[1],      0.0f,
        co->basisForward[0] * co->scale[2], co->basisForward[1] * co->scale[2], co->basisForward[2] * co->scale[2], 0.0f,
        co->worldPos[0],                    co->worldPos[1],                    co->worldPos[2],                    1.0f
    };

    if (elemIdx >= 0 || !elemName.empty()) {
        if (const auto* mo = FindMeshObject(objHandle); mo && mo->meshAssetId != 0) {
            if (const auto* mesh = GetCached3da(mo->meshAssetId)) {
                size_t matchedIdx = mesh->elements.size();
                if (elemIdx >= 0 && static_cast<size_t>(elemIdx) < mesh->elements.size()) {
                    matchedIdx = static_cast<size_t>(elemIdx);
                } else if (!elemName.empty()) {
                    const std::string wantLower = chrome::fx::RuntimeFxRegistry::NormalizeKey(elemName);
                    const std::string wantLod0 = wantLower + "_0";
                    size_t lod0Idx = mesh->elements.size();
                    for (size_t ei = 0; ei < mesh->elements.size(); ++ei) {
                        const std::string en = chrome::fx::RuntimeFxRegistry::NormalizeKey(mesh->elements[ei].name);
                        if (en == wantLower) {
                            matchedIdx = ei;
                            break;
                        }
                        if (lod0Idx == mesh->elements.size() && en == wantLod0) {
                            lod0Idx = ei;
                        }
                    }
                    if (matchedIdx == mesh->elements.size()) matchedIdx = lod0Idx;
                }

                if (matchedIdx < mesh->elements.size()) {
                    // Use live element world matrix (FUN_10162210 -> FUN_1002a080), including per-element
                    // animation channels (FUN_1002a420), morphing (FUN_1002a6b0), procedural rotations,
                    // local overrides, external .3da fallback, and ODE/ragdoll overrides (FUN_100d98a0).
                    // SRC: ChromeEngine2.c:172319-172395 (FUN_10162210), 30918-30946 (FUN_1002a080), 31098 (FUN_1002a420)
                    float elemWorldMat[16]{};
                    if (const_cast<RuntimeJniBridge*>(this)->ComputeMeshElementWorldMatrix(
                            *mo, static_cast<int32_t>(matchedIdx), elemWorldMat)) {
                        std::memcpy(m, elemWorldMat, sizeof(m));
                    }
                }
            }
        }
    }

    auto normCol = [](const float src[3], float dst[3], const float fallback[3]) {
        const float len = std::sqrt(src[0] * src[0] + src[1] * src[1] + src[2] * src[2]);
        if (len > 1e-6f) {
            const float inv = 1.0f / len;
            dst[0] = src[0] * inv; dst[1] = src[1] * inv; dst[2] = src[2] * inv;
        } else {
            dst[0] = fallback[0]; dst[1] = fallback[1]; dst[2] = fallback[2];
        }
    };
    const float defR[3] = {1.0f, 0.0f, 0.0f};
    const float defU[3] = {0.0f, 1.0f, 0.0f};
    const float defF[3] = {0.0f, 0.0f, 1.0f};
    normCol(&m[0], outTransform.right, defR);
    normCol(&m[4], outTransform.up, defU);
    normCol(&m[8], outTransform.forward, defF);
    outTransform.pos[0] = m[12];
    outTransform.pos[1] = m[13];
    outTransform.pos[2] = m[14];
    outTransform.alwaysOnTop = RuntimeControlObject::HasAlwaysOnTopFlag(co->flags);
    const auto* moStaticCheck = FindMeshObject(objHandle);
    outTransform.isStatic = (moStaticCheck != nullptr && moStaticCheck->isStaticMapMesh);
    outTransform.valid = true;
    return true;
}

chrome::fx::RuntimeFxManager* RuntimeJniBridge::EnsureModuleFxManager(RuntimeModule& mod) {
    if (!mod.fxManager) {
        mod.fxManager = std::make_unique<chrome::fx::RuntimeFxManager>(&fxRegistry_);
        mod.fxManager->SetTextureDimResolver([this](const std::string& filePath, uint32_t& outW, uint32_t& outH) {
            // Search UI texture paths first, then standard Data/textures and Data/textures/FX directories
            // SRC: ChromeEngine2.c:187764-187817 (FUN_1017c190 CFXTexture::SetFileName)
            std::filesystem::path resolved = ResolveTexturePath(filePath);
            if (resolved.empty() && !config_.gameDir.empty()) {
                std::string clean = filePath;
                std::replace(clean.begin(), clean.end(), '\\', '/');
                const std::filesystem::path rel(clean);
                const std::filesystem::path fname = rel.filename();
                const std::filesystem::path dataDir = config_.gameDir / "Data";
                const std::filesystem::path candidates[] = {
                    dataDir / "textures" / rel,
                    dataDir / "textures" / "FX" / fname,
                    dataDir / "textures" / fname,
                    dataDir / rel
                };
                std::error_code ec;
                for (const auto& base : candidates) {
                    if (std::filesystem::exists(base, ec) && std::filesystem::is_regular_file(base, ec)) {
                        resolved = base;
                        break;
                    }
                    for (const char* ext : {".tex", ".png", ".jpg", ".tga"}) {
                        auto p = base;
                        p.replace_extension(ext);
                        if (std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
                            resolved = p;
                            break;
                        }
                    }
                    if (!resolved.empty()) break;
                }
            }
            if (resolved.empty()) return false;
            chrome::assets::RuntimeTexture tex{};
            std::string err;
            if (chrome::assets::LoadImageFile(resolved, tex, err) && tex.width > 0 && tex.height > 0) {
                outW = tex.width;
                outH = tex.height;
                return true;
            }
            return false;
        });
        mod.fxManager->SetTransformResolver([this](uint32_t objH, int32_t elemIdx, const std::string& elemName,
                                                   chrome::fx::FxObjectTransform& outTr) {
            return ResolveFxAttachmentTransform(objH, elemIdx, elemName, outTr);
        });
        // Check ControlObject/MeshObject render visibility and hiddenElements flag (0x40) for CFXTrace* visibility
        // SRC: ChromeEngine2.c:191128-191139 (FUN_101817d0: non-MeshObject returns 1; MeshObject checks element flag & 0x40),
        //      ChromeEngine2.c:190101 (CFXTraceClipObject::Render checks FUN_10058c50),
        //      ChromeEngine2.c:192500 (CFXTraceProjectedObject::Render checks +0x284 renderingEnabled & FUN_10058c50 lastRenderedFrame)
        mod.fxManager->SetElementVisibilityResolver([this](uint32_t objH, int32_t elemIdx) -> bool {
            if (const auto* mo = FindMeshObject(objH)) {
                if (mo->deletedInEngine || !mo->renderingEnabled || !IsControlObjectActiveForRender(*mo)) return false;
                if (elemIdx >= 0 && static_cast<size_t>(elemIdx) < mo->hiddenElements.size()) {
                    return !mo->hiddenElements[static_cast<size_t>(elemIdx)];
                }
                return true;
            }
            const auto* co = FindControlObject(objH);
            return co && !co->deletedInEngine && IsControlObjectActiveForRender(*co);
        });

        // Check per-frame camera visibility matching CControlObject::IsVisibleInCurrentFrame (FUN_10058c50).
        // Dynamic MeshObjects are stamped in SyncDynamicMeshes; static .map MeshObjects (rendered via static batch)
        // and non-mesh ControlObjects bypass SyncDynamicMeshes, so they pass here and rely on frustum culling in CollectQuads.
        // SRC: ChromeEngine2.c:55313-55317 (FUN_10058c50: *(obj+0x280) == *(mod+0x344)), 190101, 192500
        const uint32_t modHandleForFx = mod.handleId;
        mod.fxManager->SetObjectFrameVisibilityResolver([this, modHandleForFx](uint32_t objH) -> bool {
            const auto* m = FindModule(modHandleForFx);
            const auto* co = FindControlObject(objH);
            if (!m || !co || co->deletedInEngine) return false;
            if (const auto* mo = FindMeshObject(objH)) {
                if (!mo->isStaticMapMesh && !mo->meshPath.empty()) {
                    return mo->lastVisibleFrameId == m->currentRenderFrameId;
                }
            }
            return true;
        });

        // Monotonic pose revision for CFXTraceProjectedObject vertex cache (FUN_10184900 / FUN_101849e0)
        // SRC: ChromeEngine2.c:193367-193480, docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.1
        mod.fxManager->SetObjectPoseRevisionResolver([this](uint32_t objH) -> uint64_t {
            if (const auto* mo = FindMeshObject(objH)) {
                return static_cast<uint64_t>(mo->anim.animRevision) ^
                       (static_cast<uint64_t>(mo->moviePoseRevision) << 24u) ^
                       (static_cast<uint64_t>(mo->worldTransformRevision) << 44u);
            }
            if (const auto* co = FindControlObject(objH)) {
                return static_cast<uint64_t>(co->worldTransformRevision) << 44u;
            }
            return 0u;
        });

        // Resolve live world-space bone skinning matrix M_elemWorld * M_inv_bind for CFXTraceProjectedObject (0xA007)
        // SRC: ChromeEngine2.c:193430-193480 (FUN_101849e0: FUN_1002a080 * invBind), 30918-30946 (FUN_1002a080)
        auto computeBoneSkinWorldMat = [this](uint32_t objH, int32_t boneElemIdx, float outSkinWorldMat[16]) -> bool {
            auto* mo = FindMeshObject(objH);
            if (!mo || mo->deletedInEngine || mo->meshAssetId == 0 || boneElemIdx < 0) return false;
            const auto* mesh = GetCached3da(mo->meshAssetId);
            if (!mesh || static_cast<size_t>(boneElemIdx) >= mesh->elements.size()) return false;
            float elemWorld[16]{};
            if (!ComputeMeshElementWorldMatrix(*mo, boneElemIdx, elemWorld)) return false;
            const auto& el = mesh->elements[static_cast<size_t>(boneElemIdx)];
            if (el.type == 4u) {
                const float* a = elemWorld;
                const float* b = el.local_matrix;
                for (int col = 0; col < 4; ++col) {
                    for (int row = 0; row < 4; ++row) {
                        outSkinWorldMat[col * 4 + row] =
                            a[0 * 4 + row] * b[col * 4 + 0] +
                            a[1 * 4 + row] * b[col * 4 + 1] +
                            a[2 * 4 + row] * b[col * 4 + 2] +
                            a[3 * 4 + row] * b[col * 4 + 3];
                    }
                }
            } else {
                std::memcpy(outSkinWorldMat, elemWorld, sizeof(elemWorld));
            }
            return true;
        };
        mod.fxManager->SetBoneSkinMatrixResolver(computeBoneSkinWorldMat);

        // Collect LOD0 skinned mesh triangles belonging to boneElemIdx in current world pose for CFXTraceProjectedObject
        // SRC: ChromeEngine2.c:191797 (FUN_10028e40 bone face bucket), 191840-192135 & 192510 (per-LOD buffer, active LOD only),
        //      193297-193480 (FUN_10184800/49e0, sentinel 0xFF at 193319/193445), 26755 & 288676 (skip CollisionHull), 287993-288010 (Q15 LBS)
        mod.fxManager->SetSkinnedMeshCollector([this, computeBoneSkinWorldMat](
                uint32_t objH, int32_t boneElemIdx,
                std::vector<chrome::fx::FxSkinnedTriangle>& outTriangles) -> bool {
            const auto* mo = FindMeshObject(objH);
            if (!mo || mo->deletedInEngine || mo->meshAssetId == 0 || boneElemIdx < 0 || boneElemIdx > 254) return false;
            const auto* mesh = GetCached3da(mo->meshAssetId);
            if (!mesh || static_cast<size_t>(boneElemIdx) >= mesh->elements.size()) return false;

            // Collect LOD0 base names (<base>_0) so lower LOD duplicates (<base>_1..9) are skipped,
            // matching our Vulkan LOD0 mesh renderer (src/renderer/scene_geometry.cpp:251-280).
            std::unordered_set<std::string> lod0Bases;
            for (const auto& elem : mesh->elements) {
                if (elem.type != 2u || elem.surfaces.empty()) continue;
                if (elem.name.size() > 2u &&
                    elem.name[elem.name.size() - 2u] == '_' &&
                    elem.name.back() == '0') {
                    lod0Bases.insert(chrome::fx::RuntimeFxRegistry::NormalizeKey(elem.name.substr(0, elem.name.size() - 2u)));
                }
            }

            constexpr float kInvQ15 = 1.0f / 32768.0f;
            std::unordered_map<uint8_t, std::array<float, 16>> boneMats;
            auto getBoneMat = [&](uint8_t bIdx) -> const float* {
                if (bIdx == 0xFFu || static_cast<size_t>(bIdx) >= mesh->elements.size()) return nullptr;
                auto it = boneMats.find(bIdx);
                if (it == boneMats.end()) {
                    std::array<float, 16> m{};
                    if (!computeBoneSkinWorldMat(objH, static_cast<int32_t>(bIdx), m.data())) return nullptr;
                    it = boneMats.emplace(bIdx, m).first;
                }
                return it->second.data();
            };

            auto buildSkinnedVert = [&](const chrome::level::Runtime3daSurface& surf,
                                        uint16_t vi,
                                        chrome::fx::FxSkinnedVertex& outV) -> bool {
                if (vi >= surf.vertex_count || vi >= surf.skin_vertices.size() ||
                    static_cast<size_t>(vi) * 3u + 2u >= surf.positions.size()) {
                    return false;
                }
                const float px = surf.positions[static_cast<size_t>(vi) * 3u + 0u];
                const float py = surf.positions[static_cast<size_t>(vi) * 3u + 1u];
                const float pz = surf.positions[static_cast<size_t>(vi) * 3u + 2u];
                outV.restPos[0] = px; outV.restPos[1] = py; outV.restPos[2] = pz;

                const auto& sv = surf.skin_vertices[vi];
                const uint8_t b0 = sv.bone_indices[0];
                const uint8_t b1 = sv.bone_indices[1];
                float w0 = static_cast<float>(sv.weights[0]) * kInvQ15;
                float w1 = static_cast<float>(sv.weights[1]) * kInvQ15;
                const float* m0 = getBoneMat(b0);
                const float* m1 = (w1 > 1e-6f) ? getBoneMat(b1) : nullptr;
                if (!m0 && !m1) return false;

                if (m0 && !m1) {
                    w0 = 1.0f; w1 = 0.0f;
                } else if (!m0 && m1) {
                    w0 = 0.0f; w1 = 1.0f;
                } else {
                    const float sum = w0 + w1;
                    if (sum > 1e-6f) {
                        w0 /= sum; w1 /= sum;
                    } else {
                        w0 = 1.0f; w1 = 0.0f;
                    }
                }
                outV.boneIdx[0] = m0 ? b0 : 0xFFu;
                outV.boneIdx[1] = m1 ? b1 : 0xFFu;
                outV.weight[0] = m0 ? w0 : 0.0f;
                outV.weight[1] = m1 ? w1 : 0.0f;

                float wx = 0.0f, wy = 0.0f, wz = 0.0f;
                if (m0 && outV.weight[0] > 1e-6f) {
                    wx += (m0[0] * px + m0[4] * py + m0[8]  * pz + m0[12]) * outV.weight[0];
                    wy += (m0[1] * px + m0[5] * py + m0[9]  * pz + m0[13]) * outV.weight[0];
                    wz += (m0[2] * px + m0[6] * py + m0[10] * pz + m0[14]) * outV.weight[0];
                }
                if (m1 && outV.weight[1] > 1e-6f) {
                    wx += (m1[0] * px + m1[4] * py + m1[8]  * pz + m1[12]) * outV.weight[1];
                    wy += (m1[1] * px + m1[5] * py + m1[9]  * pz + m1[13]) * outV.weight[1];
                    wz += (m1[2] * px + m1[6] * py + m1[10] * pz + m1[14]) * outV.weight[1];
                }
                outV.worldPos[0] = wx; outV.worldPos[1] = wy; outV.worldPos[2] = wz;
                return true;
            };

            const uint8_t targetBone = static_cast<uint8_t>(boneElemIdx);
            for (size_t ei = 0; ei < mesh->elements.size(); ++ei) {
                const auto& el = mesh->elements[ei];
                if (el.type != 2u || el.surfaces.empty()) continue;
                if (ei < mo->hiddenElements.size() && mo->hiddenElements[ei]) continue;
                // Skip physics-only CollisionHull elements (ChromeEngine2.c:26755, 288676)
                const std::string lowerName = chrome::fx::RuntimeFxRegistry::NormalizeKey(el.name);
                if (lowerName.rfind("collisionhull", 0) == 0) continue;
                // Skip lower LOD variants (<base>_1..9) when <base>_0 is present (ChromeEngine2.c:192510)
                if (el.name.size() > 2u &&
                    el.name[el.name.size() - 2u] == '_' &&
                    el.name.back() >= '1' && el.name.back() <= '9') {
                    if (lod0Bases.find(lowerName.substr(0, lowerName.size() - 2u)) != lod0Bases.end()) {
                        continue;
                    }
                }
                for (const auto& surf : el.surfaces) {
                    if (surf.skin_vertices.size() < surf.vertex_count || surf.indices.size() < 3u) continue;
                    for (size_t ii = 0; ii + 2u < surf.indices.size(); ii += 3u) {
                        const uint16_t i0 = surf.indices[ii + 0u];
                        const uint16_t i1 = surf.indices[ii + 1u];
                        const uint16_t i2 = surf.indices[ii + 2u];
                        if (i0 >= surf.skin_vertices.size() || i1 >= surf.skin_vertices.size() || i2 >= surf.skin_vertices.size()) continue;
                        auto touchesBone = [&](uint16_t vi) {
                            const auto& sv = surf.skin_vertices[vi];
                            return sv.bone_indices[0] == targetBone ||
                                   (sv.weights[1] > 0u && sv.bone_indices[1] == targetBone);
                        };
                        if (!touchesBone(i0) && !touchesBone(i1) && !touchesBone(i2)) continue;
                        chrome::fx::FxSkinnedTriangle tri{};
                        if (buildSkinnedVert(surf, i0, tri.v[0]) &&
                            buildSkinnedVert(surf, i1, tri.v[1]) &&
                            buildSkinnedVert(surf, i2, tri.v[2])) {
                            outTriangles.push_back(tri);
                        }
                    }
                }
            }
            return !outTriangles.empty();
        });
    }
    return mod.fxManager.get();
}

chrome::fx::RuntimeFxManager* RuntimeJniBridge::ResolveFxManagerForCaller(void* jobj) {
    if (jobj != nullptr) {
        const uint32_t h = ReadThisIdFromJava(jobj);
        if (auto* obj = FindObject(h)) {
            if (auto* mod = ResolveOwnerModule(obj)) {
                return EnsureModuleFxManager(*mod);
            }
        }
    }
    if (auto* activeMod = FindModule(ActiveModuleHandle())) {
        return EnsureModuleFxManager(*activeMod);
    }
    return nullptr;
}

// Auto-instantiates all FXTexture and FX subclasses from code_inf.pak to populate RuntimeFxRegistry.
// SRC: ChromeEngine2.c:166191-166262 (FUN_1014aa50)
void RuntimeJniBridge::InitFxDefinitions() {
    if (fxDefinitionsInitialized_ || env_ == nullptr || registeredClasses_.empty()) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jclass fxTexBase = env->FindClass("FXTexture");
    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    jclass fxBase = env->FindClass("FX");
    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    if (!fxTexBase || !fxBase) {
        if (fxTexBase) env->DeleteLocalRef(fxTexBase);
        if (fxBase) env->DeleteLocalRef(fxBase);
        return;
    }

    auto instantiateSubclasses = [&](jclass baseCls) {
        for (const std::string& rawName : registeredClasses_) {
            std::string jniName = rawName;
            std::replace(jniName.begin(), jniName.end(), '.', '/');
            jclass cand = env->FindClass(jniName.c_str());
            if (!cand || env->ExceptionCheck() == JNI_TRUE) {
                if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                continue;
            }
            if (!env->IsSameObject(cand, baseCls) && env->IsAssignableFrom(cand, baseCls) == JNI_TRUE) {
                jmethodID ctor = env->GetMethodID(cand, "<init>", "()V");
                if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                if (ctor) {
                    jobject inst = env->NewObject(cand, ctor);
                    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                    if (inst) env->DeleteLocalRef(inst);
                }
            }
            env->DeleteLocalRef(cand);
        }
    };

    // 1. Register all FXTexture subclasses first so FX definitions can reference them
    instantiateSubclasses(fxTexBase);
    // 2. Register all FX subclasses
    instantiateSubclasses(fxBase);

    env->DeleteLocalRef(fxTexBase);
    env->DeleteLocalRef(fxBase);
    fxDefinitionsInitialized_ = true;
}

bool RuntimeJniBridge::RegisterFxNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // 1. FXTexture (5 methods)
    // SRC: JavaChromeEngine/FXTexture.java:1-38, ChromeEngine2.c:187901
    static const JNINativeMethod kFXTextureMethods[] = {
        {const_cast<char*>("Texture"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTexTexture)},
        {const_cast<char*>("File"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTexFile)},
        {const_cast<char*>("FileHQ"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTexFileHQ)},
        {const_cast<char*>("Rect"), const_cast<char*>("(IIII)V"), reinterpret_cast<void*>(&JniFxTexRect)},
        {const_cast<char*>("MultiRect"), const_cast<char*>("(IIIIII)V"), reinterpret_cast<void*>(&JniFxTexMultiRect)},
    };
    if (!RegisterClassNativesFx(env, "FXTexture", kFXTextureMethods, std::size(kFXTextureMethods), outError)) {
        return false;
    }

    // 2. FX (125 methods)
    // SRC: JavaChromeEngine/FX.java:1-435, ChromeEngine2.c:187901
    static const JNINativeMethod kFXMethods[] = {
        {const_cast<char*>("Sequence"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxSequence)},
        {const_cast<char*>("Texture"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTexture)},
        {const_cast<char*>("Expl"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxExpl)},
        {const_cast<char*>("Trace"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTrace)},
        {const_cast<char*>("TraceClipped"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTraceClipped)},
        {const_cast<char*>("TraceProjected"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTraceProjected)},
        {const_cast<char*>("Blind"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxBlind)},
        {const_cast<char*>("Light"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxLight)},
        {const_cast<char*>("DrawPriority"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxDrawPriority)},
        {const_cast<char*>("SymCoords"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxSymCoords)},
        {const_cast<char*>("SymCoordsDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxSymCoordsDyn)},
        {const_cast<char*>("TowardsToCamera"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxTowardsToCamera)},
        {const_cast<char*>("TowardsToCameraDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTowardsToCameraDyn)},
        {const_cast<char*>("Position"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxPosition)},
        {const_cast<char*>("Offset"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxOffset)},
        {const_cast<char*>("RandomPosition"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomPosition)},
        {const_cast<char*>("RandomAnimPosition"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomAnimPosition)},
        {const_cast<char*>("Rotation"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRotation)},
        {const_cast<char*>("RandomRotation"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomRotation)},
        {const_cast<char*>("RandomAnimRotation"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomAnimRotation)},
        {const_cast<char*>("RandomRotationFactor"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxRandomRotationFactor)},
        {const_cast<char*>("Size"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxSize)},
        {const_cast<char*>("RandomSize"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomSize)},
        {const_cast<char*>("RandomAnimSize"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomAnimSize)},
        {const_cast<char*>("Alpha"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxAlpha)},
        {const_cast<char*>("RandomAlpha"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomAlpha)},
        {const_cast<char*>("RandomAnimAlpha"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxRandomAnimAlpha)},
        {const_cast<char*>("v"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxV1)},
        {const_cast<char*>("vDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxVDyn1)},
        {const_cast<char*>("v"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxV2)},
        {const_cast<char*>("vDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxVDyn2)},
        {const_cast<char*>("v"), const_cast<char*>("(DDD)V"), reinterpret_cast<void*>(&JniFxV3)},
        {const_cast<char*>("vDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxVDyn3)},
        {const_cast<char*>("v"), const_cast<char*>("(DDDD)V"), reinterpret_cast<void*>(&JniFxV4)},
        {const_cast<char*>("vDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxVDyn4)},
        {const_cast<char*>("Delay"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxDelay)},
        {const_cast<char*>("Duration"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxDuration)},
        {const_cast<char*>("DurationDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxDurationDyn)},
        {const_cast<char*>("SeqDuration"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxSeqDuration)},
        {const_cast<char*>("SeqDurationDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxSeqDurationDyn)},
        {const_cast<char*>("Repeat"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRepeat)},
        {const_cast<char*>("RepeatDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRepeatDyn)},
        {const_cast<char*>("TextureRepeat"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxTextureRepeat)},
        {const_cast<char*>("LightRange"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxLightRange)},
        {const_cast<char*>("LightRangeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxLightRangeDyn)},
        {const_cast<char*>("LightColor"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxLightColor)},
        {const_cast<char*>("BlindColor"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxBlindColor)},
        {const_cast<char*>("BlindRenderLast"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxBlindRenderLast)},
        {const_cast<char*>("BlindBlendType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxBlindBlendType)},
        {const_cast<char*>("NoFog"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxNoFog)},
        {const_cast<char*>("BlendMode"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxBlendMode)},
        {const_cast<char*>("BlendModeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxBlendModeDyn)},
        {const_cast<char*>("ExecuteFXTrace"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxExecTrace)},
        {const_cast<char*>("ExecuteFXTraceDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxExecTraceDyn)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxExecSeq)},
        {const_cast<char*>("ExecuteFXDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxExecSeqDyn)},
        {const_cast<char*>("Rain"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRain)},
        {const_cast<char*>("RainType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxRainType)},
        {const_cast<char*>("Capacity"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxCapacity)},
        {const_cast<char*>("CapacityDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxCapacityDyn)},
        {const_cast<char*>("Density"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxDensity)},
        {const_cast<char*>("DensityDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxDensityDyn)},
        {const_cast<char*>("Direction"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniFxDirection)},
        {const_cast<char*>("DirectionDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxDirectionDyn)},
        {const_cast<char*>("RainMinVelocity"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRainMinVelocity)},
        {const_cast<char*>("RainMinVelocityDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRainMinVelocityDyn)},
        {const_cast<char*>("RainMaxVelocity"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRainMaxVelocity)},
        {const_cast<char*>("RainMaxVelocityDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRainMaxVelocityDyn)},
        {const_cast<char*>("DirVariationAngle"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxDirVariationAngle)},
        {const_cast<char*>("DirVariationAngleDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxDirVariationAngleDyn)},
        {const_cast<char*>("RainTurbulencySpeed"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRainTurbSpeed)},
        {const_cast<char*>("RainTurbulencySpeedDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRainTurbSpeedDyn)},
        {const_cast<char*>("RainTurbulencyAmplitude"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRainTurbAmp)},
        {const_cast<char*>("RainTurbulencyAmplitudeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRainTurbAmpDyn)},
        {const_cast<char*>("RainCubeSize"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxRainCubeSize)},
        {const_cast<char*>("RainCubeSizeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxRainCubeSizeDyn)},
        {const_cast<char*>("ParticleSystem"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleSystem)},
        {const_cast<char*>("EmiterSize"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxEmiterSize)},
        {const_cast<char*>("EmiterSizeDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxEmiterSizeDyn)},
        {const_cast<char*>("EmiterLifeTime"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxEmiterLifeTime)},
        {const_cast<char*>("EmiterLifeTimeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxEmiterLifeTimeDyn)},
        {const_cast<char*>("EmiterParticleCount"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxEmiterParticleCount)},
        {const_cast<char*>("EmiterParticleCountDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxEmiterParticleCountDyn)},
        {const_cast<char*>("EmiterContinuous"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxEmiterContinuous)},
        {const_cast<char*>("EmiterContinuousDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxEmiterContinuousDyn)},
        {const_cast<char*>("ParticleLifeTime"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxParticleLifeTime)},
        {const_cast<char*>("ParticleLifeTimeDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleLifeTimeDyn)},
        {const_cast<char*>("ParticleDirVariation"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxParticleDirVariation)},
        {const_cast<char*>("ParticleDirVariationDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleDirVariationDyn)},
        {const_cast<char*>("ParticleMass"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxParticleMass)},
        {const_cast<char*>("ParticleMassDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleMassDyn)},
        {const_cast<char*>("ParticleVelocity"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxParticleVelocity)},
        {const_cast<char*>("ParticleVelocityDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleVelocityDyn)},
        {const_cast<char*>("ParticleRandomVelocity"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxParticleRandomVelocity)},
        {const_cast<char*>("ParticleForce"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniFxParticleForce)},
        {const_cast<char*>("ParticleForceDyn"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleForceDyn)},
        {const_cast<char*>("Particle"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticle)},
        {const_cast<char*>("ParticleTrace"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleTrace)},
        {const_cast<char*>("ParticleTraceDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleTraceDyn)},
        {const_cast<char*>("ParticleTraceLinkToObject"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticleTraceLink)},
        {const_cast<char*>("ParticleTail"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxParticleTail)},
        {const_cast<char*>("TailRepeat"), const_cast<char*>("(D)V"), reinterpret_cast<void*>(&JniFxTailRepeat)},
        {const_cast<char*>("TailRepeatDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxTailRepeatDyn)},
        {const_cast<char*>("ParticleTrailLength"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticleTrailLength)},
        {const_cast<char*>("ParticleTrailWidth"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniFxParticleTrailWidth)},
        {const_cast<char*>("ParticleTrailTexture"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxParticleTrailTexture)},
        {const_cast<char*>("ParticleTrailBlendMode"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticleTrailBlendMode)},
        {const_cast<char*>("ParticleTrailLengthtenSpeed"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniFxParticleTrailLengthenSpeed)},
        {const_cast<char*>("ParticleTraceTraceEvery"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticleTraceEvery)},
        {const_cast<char*>("ParticleReflectionTraceEvery"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxParticleReflTraceEvery)},
        {const_cast<char*>("ParticleReflectionSpeedAttenuation"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniFxParticleReflSpeedAtten)},
        {const_cast<char*>("Mesh"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxMesh)},
        {const_cast<char*>("MeshFile"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxMeshFile)},
        {const_cast<char*>("MeshFileDyn"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxMeshFileDyn)},
        {const_cast<char*>("MeshPieces"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniFxMeshPieces)},
        {const_cast<char*>("Scale"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxScale)},
        {const_cast<char*>("MeshPart"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxMeshPart)},
        {const_cast<char*>("DepthTestDisable"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxDepthTestDisable)},
        {const_cast<char*>("LensFlare"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniFxLensFlare)},
        {const_cast<char*>("FlareNoRaytrace"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniFxFlareNoRaytrace)},
        {const_cast<char*>("FlareLensCount"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniFxFlareLensCount)},
        {const_cast<char*>("FlareFade"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxFlareFade)},
        {const_cast<char*>("FlareRange"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxFlareRange)},
        {const_cast<char*>("FlareLensSize"), const_cast<char*>("(DD)V"), reinterpret_cast<void*>(&JniFxFlareLensSize)},
        {const_cast<char*>("FlareFirstLen"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniFxFlareFirstLen)},
    };
    if (!RegisterClassNativesFx(env, "FX", kFXMethods, std::size(kFXMethods), outError)) {
        return false;
    }

    // 3. GameObject FX / Particle / Trace / LensFlare / Blind / Rain / TerrainTrace (77 methods)
    // SRC: ChromeEngine2.c:174085-175220, 181523, 187885-188040
    static const JNINativeMethod kGameObjectFxMethods[] = {
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_SV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CSV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CISV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CSSV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_SVV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CSVV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CISVV)},
        {const_cast<char*>("ExecuteFX"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFX_CSSVV)},
        {const_cast<char*>("DeleteFXSequence"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGoDeleteFXSequence)},
        {const_cast<char*>("RelinkFX"), const_cast<char*>("(LControlObject;LControlObject;)V"), reinterpret_cast<void*>(&JniGoRelinkFX2)},
        {const_cast<char*>("RelinkFX"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniGoRelinkFX1)},

        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_SVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CSVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CISVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CSSVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(Ljava/lang/String;LVector;LVector;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_SVVVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;LVector;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CSVVVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;LVector;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CISVVVV)},
        {const_cast<char*>("ExecuteParticleSystem"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;LVector;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecPS_CSSVVVV)},

        {const_cast<char*>("ExecuteFXTrace"), const_cast<char*>("(Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTrace_SVV)},
        {const_cast<char*>("ExecuteFXTrace"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTrace_CSVV)},
        {const_cast<char*>("ExecuteFXTrace"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTrace_CISVV)},
        {const_cast<char*>("ExecuteFXTrace"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTrace_CSSVV)},
        {const_cast<char*>("DeleteFXTrace"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGoDeleteFXTrace)},
        {const_cast<char*>("ExecuteFXTraceProjected"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTraceProj_CISVV)},
        {const_cast<char*>("ExecuteFXTraceProjected"), const_cast<char*>("(LControlObject;IILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTraceProj_CIISVV)},
        {const_cast<char*>("ExecuteFXTraceProjected"), const_cast<char*>("(LControlObject;Ljava/lang/String;ILjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTraceProj_CSISVV)},
        {const_cast<char*>("ExecuteFXTerrainTraceProjected"), const_cast<char*>("(Ljava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecTrace_SVV)},

        {const_cast<char*>("ExecuteFXLensFlare"), const_cast<char*>("(Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecFlare_SV)},
        {const_cast<char*>("ExecuteFXLensFlare"), const_cast<char*>("(LControlObject;Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecFlare_CSV)},
        {const_cast<char*>("ExecuteFXLensFlare"), const_cast<char*>("(LControlObject;ILjava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecFlare_CISV)},
        {const_cast<char*>("ExecuteFXLensFlare"), const_cast<char*>("(LControlObject;Ljava/lang/String;Ljava/lang/String;LVector;)I"), reinterpret_cast<void*>(&JniGoExecFlare_CSSV)},
        {const_cast<char*>("DeleteFXLensFlare"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGoDeleteFXLensFlare)},

        {const_cast<char*>("ExecuteFXBlind"), const_cast<char*>("(Ljava/lang/String;F)I"), reinterpret_cast<void*>(&JniGoExecuteFXBlind)},
        {const_cast<char*>("DeleteFXBlind"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGoDeleteFXBlind)},

        {const_cast<char*>("ExecuteFXMeshPart"), const_cast<char*>("(LControlObject;ILVector;FLjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFXMeshPartStub)},
        {const_cast<char*>("ExecuteFXMeshPart"), const_cast<char*>("(LControlObject;LControlObject;ILVector;FLjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFXMeshPartStub)},
        {const_cast<char*>("ExecuteFXMeshPart"), const_cast<char*>("(LControlObject;ILControlObject;ILVector;FLjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFXMeshPartStub)},
        {const_cast<char*>("ExecuteFXMeshPart"), const_cast<char*>("(LControlObject;Ljava/lang/String;LControlObject;ILVector;FLjava/lang/String;LVector;LVector;)I"), reinterpret_cast<void*>(&JniGoExecuteFXMeshPartStub)},
        {const_cast<char*>("DeleteFXMeshPart"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniGoDeleteFXMeshPartStub)},

        {const_cast<char*>("FXTerrainTraceBegin"), const_cast<char*>("(Ljava/lang/String;FF)I"), reinterpret_cast<void*>(&JniGoTerrainTraceBegin)},
        {const_cast<char*>("FXTerrainTraceEnd"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGoTerrainTraceEnd)},
        {const_cast<char*>("FXTerrainTraceAddPoint"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniGoTerrainTraceAddPoint)},
        {const_cast<char*>("FXTerrainTraceClearAll"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniGoTerrainTraceClearAll)},
        {const_cast<char*>("FXTerrainTraceSetWidth"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetWidth)},
        {const_cast<char*>("FXTerrainTraceSetColor"), const_cast<char*>("(IFFFF)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetColor)},
        {const_cast<char*>("FXTerrainTraceSetURemap"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetURemap)},
        {const_cast<char*>("FXTerrainTraceSetVRemap"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetVRemap)},
        {const_cast<char*>("FXTerrainTraceSetCapacity"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetCapacity)},
        {const_cast<char*>("FXTerrainTraceGetCapacity"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGoTerrainTraceGetCapacity)},
        {const_cast<char*>("FXTerrainTraceSetPolygonOffset"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniGoTerrainTraceSetPolygonOffset)},
        {const_cast<char*>("FXTerrainTraceGetPolygonOffset"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGoTerrainTraceGetPolygonOffset)},

        {const_cast<char*>("AddRain"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoAddRain)},
        {const_cast<char*>("StartRain"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoStartRain)},
        {const_cast<char*>("StopRain"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoStopRain)},
        {const_cast<char*>("FXRainHMapGetHeight"), const_cast<char*>("(FF)F"), reinterpret_cast<void*>(&JniGoRainHMapGetHeight)},
        {const_cast<char*>("FXRainHMapGetMinimalHeight"), const_cast<char*>("(FFFF)F"), reinterpret_cast<void*>(&JniGoRainHMapGetMinimalHeight)},
        {const_cast<char*>("FXRainSetSortDrops"), const_cast<char*>("(Ljava/lang/String;Z)V"), reinterpret_cast<void*>(&JniGoRainSetSortDrops)},
        {const_cast<char*>("FXRainSetMinVelocity"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetMinVelocity)},
        {const_cast<char*>("FXRainSetMaxVelocity"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetMaxVelocity)},
        {const_cast<char*>("FXRainSetMaterial"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoRainSetMaterial)},
        {const_cast<char*>("FXRainSetDrawMode"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniGoRainSetDrawMode)},
        {const_cast<char*>("FXRainSetTextureFrames"), const_cast<char*>("(Ljava/lang/String;II)V"), reinterpret_cast<void*>(&JniGoRainSetTextureFrames)},
        {const_cast<char*>("FXRainSetFadeDistanceStart"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetFadeDistanceStart)},
        {const_cast<char*>("FXRainSetDensity"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetDensity)},
        {const_cast<char*>("FXRainSetCapacity"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniGoRainSetCapacity)},
        {const_cast<char*>("FXRainSetTurbulencySpeed"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetTurbSpeed)},
        {const_cast<char*>("FXRainSetTurbulencyAmplitude"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetTurbAmp)},
        {const_cast<char*>("FXRainSetSplashProbability"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetSplashProb)},
        {const_cast<char*>("FXRainSetDirVariationAngle"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetDirVarAngle)},
        {const_cast<char*>("FXRainSetDirection"), const_cast<char*>("(Ljava/lang/String;LVector;)V"), reinterpret_cast<void*>(&JniGoRainSetDirection)},
        {const_cast<char*>("FXRainSetAlpha"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetAlpha)},
        {const_cast<char*>("FXRainSetDropSize"), const_cast<char*>("(Ljava/lang/String;DD)V"), reinterpret_cast<void*>(&JniGoRainSetDropSize)},
        {const_cast<char*>("FXRainSetCubeSize"), const_cast<char*>("(Ljava/lang/String;D)V"), reinterpret_cast<void*>(&JniGoRainSetCubeSize)},
        {const_cast<char*>("FXRainSetWaterSplash"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoRainSetWaterSplash)},
        {const_cast<char*>("FXRainSetConcreteSplash"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniGoRainSetConcreteSplash)},
        {const_cast<char*>("FXRainSetDropsRotation"), const_cast<char*>("(Ljava/lang/String;DD)V"), reinterpret_cast<void*>(&JniGoRainSetDropsRotation)},
    };
    if (!RegisterClassNativesFx(env, "GameObject", kGameObjectFxMethods, std::size(kGameObjectFxMethods), outError)) {
        return false;
    }

    AddRegisteredNativeMethodCount(
        std::size(kFXTextureMethods) +
        std::size(kFXMethods) +
        std::size(kGameObjectFxMethods));
    return true;
}

} // namespace chrome::jvm
