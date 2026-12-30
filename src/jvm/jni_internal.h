#pragma once

#include "core/diagnostics.h"

#include <jni.h>

#include <cstddef>
#include <string>

namespace chrome::jvm::detail {

// Compile-time string wrapper for named JNI stub radar (RE-034 §4.3)
template <size_t N>
struct JniStubName {
    char value[N];
    constexpr JniStubName(const char (&str)[N]) {
        for (size_t i = 0; i < N; ++i) {
            value[i] = str[i];
        }
    }
};

template <JniStubName Name>
void JNICALL JniNamedStubVoid(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
}

template <JniStubName Name>
jboolean JNICALL JniNamedStubFalse(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    return JNI_FALSE;
}

template <JniStubName Name>
jboolean JNICALL JniNamedStubTrue(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    return JNI_TRUE;
}

template <JniStubName Name>
jint JNICALL JniNamedStubZeroInt(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    return 0;
}

template <JniStubName Name>
jfloat JNICALL JniNamedStubZeroFloat(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    return 0.0f;
}

template <JniStubName Name>
jobject JNICALL JniNamedStubNull(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    return nullptr;
}

inline std::string JStringToStdString(JNIEnv* env, jstring jstr) {
    if (env == nullptr || jstr == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string result(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return result;
}

inline jstring StdStringToJString(JNIEnv* env, const std::string& str) {
    if (env == nullptr) {
        return nullptr;
    }
    return env->NewStringUTF(str.c_str());
}

inline bool RegisterClassNatives(JNIEnv* env,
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
        outError = std::string("JNI RegisterNatives('") + className +
                   "') failed with code " + std::to_string(res);
        return false;
    }
    return true;
}

} // namespace chrome::jvm::detail
