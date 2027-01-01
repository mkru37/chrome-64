#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::jvm {

using detail::StdStringToJString;

void RuntimeJniBridge::RunModuleCreateSequence(RuntimeModule& mod,
                                               uint32_t callerHandle,
                                               float readWeight) {
    // SRC: ChromeEngine2.c:18567-18640 (FUN_1000f420) — strict 4-stage lifecycle:
    // 1. Module.OnCreate(caller) / Module.OnCreate()
    // 2. For each pending object: Obj.OnCreate(module) / Obj.OnCreate() (+ OnLoadingProgress)
    // 3. For each pending object: Obj.OnPostCreate()
    // 4. Module.OnPostCreate()
    void* modRef = mod.javaGlobalRef;
    void* callerRef = GetJavaObjectRef(callerHandle);
    const std::vector<uint32_t> pending = std::move(mod.pendingCreateIds);
    mod.pendingCreateIds.clear();

    const float totalSteps = static_cast<float>(pending.size() + 1);
    loadingProgress_.phase = 1;
    loadingProgress_.totalObjects = totalSteps;
    loadingProgress_.onCreateCount = 0;

    // Stage 1: Module.OnCreate — call OnCreate(GameObject) first (even if callerRef==null), then OnCreate()
    // SRC: ChromeEngine2.c:18567-18640 (FUN_1000f420), 77917-77932 (FUN_1009f9e0)
    lifecycleTrace_.push_back("Module.OnCreate:" + mod.className);
    InvokeSingleGameObjectMethod(modRef, "OnCreate", callerRef);
    InvokeZeroArgVoidMethod(modRef, "OnCreate");
    ++loadingProgress_.onCreateCount;
    InvokeOnLoadingProgress(callerHandle,
                            readWeight + loadingProgress_.onCreatePercentage *
                                             (static_cast<float>(loadingProgress_.onCreateCount) / totalSteps));

    // Stage 2: Objects.OnCreate — call OnCreate(GameObject) first, then OnCreate()
    // SRC: ChromeEngine2.c:18595-18605 (FUN_1000f420), 77917-77932 (FUN_1009f9e0)
    for (uint32_t objHandle : pending) {
        auto* obj = FindObject(objHandle);
        if (!obj || !obj->javaGlobalRef) continue;
        lifecycleTrace_.push_back("Object.OnCreate:" + obj->className);
        InvokeSingleGameObjectMethod(obj->javaGlobalRef, "OnCreate", modRef);
        InvokeZeroArgVoidMethod(obj->javaGlobalRef, "OnCreate");
        ++loadingProgress_.onCreateCount;
        InvokeOnLoadingProgress(callerHandle,
                                readWeight + loadingProgress_.onCreatePercentage *
                                                 (static_cast<float>(loadingProgress_.onCreateCount) / totalSteps));
    }

    // Stage 3: Objects.OnPostCreate
    for (uint32_t objHandle : pending) {
        auto* obj = FindObject(objHandle);
        if (!obj || !obj->javaGlobalRef) continue;
        lifecycleTrace_.push_back("Object.OnPostCreate:" + obj->className);
        InvokeZeroArgVoidMethod(obj->javaGlobalRef, "OnPostCreate");
    }

    // Stage 4: Module.OnPostCreate
    lifecycleTrace_.push_back("Module.OnPostCreate:" + mod.className);
    InvokeZeroArgVoidMethod(modRef, "OnPostCreate");
}

namespace {

// Binary reader over raw 0x03E9 attribute chunk payload (FUN_100a15b0 / FUN_100a1380)
// SRC: ChromeEngine2.c:79435-80333
struct Attr03E9Reader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool AtEnd() const { return pos >= size; }

    template <typename T>
    bool Read(T& out) {
        if (pos + sizeof(T) > size) return false;
        std::memcpy(&out, data + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }

    bool Skip(size_t n) {
        if (pos + n > size) return false;
        pos += n;
        return true;
    }

    bool ReadStl2(std::string& out) {
        uint16_t len = 0;
        if (!Read(len)) return false;
        if (pos + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
};

struct ReflectedFieldInfo {
    jfieldID fid = nullptr;
    char primType = 'L'; // Z, B, C, S, I, J, F, D, L
    bool isArray = false;
    bool isString = false;
    bool isVector = false;
    char arrayElemPrim = 'L';
    jclass fieldClass = nullptr;     // GlobalRef
    jclass componentClass = nullptr; // GlobalRef (only when isArray && arrayElemPrim == 'L')
};

// Reflection cache mapping Java class name -> field name -> ReflectedFieldInfo (x86: FUN_10097900)
// SRC: ChromeEngine2.c:79665 (FUN_10097900 field lookup by name across class hierarchy)
class JavaFieldReflectionCache {
public:
    explicit JavaFieldReflectionCache(JNIEnv* env) : env_(env) {
        jclass clsClass = env_->FindClass("java/lang/Class");
        jclass fldClass = env_->FindClass("java/lang/reflect/Field");
        if (clsClass && fldClass) {
            midGetName_ = env_->GetMethodID(clsClass, "getName", "()Ljava/lang/String;");
            midGetSuperclass_ = env_->GetMethodID(clsClass, "getSuperclass", "()Ljava/lang/Class;");
            midGetDeclaredFields_ = env_->GetMethodID(clsClass, "getDeclaredFields", "()[Ljava/lang/reflect/Field;");
            midIsArray_ = env_->GetMethodID(clsClass, "isArray", "()Z");
            midGetComponentType_ = env_->GetMethodID(clsClass, "getComponentType", "()Ljava/lang/Class;");
            midFieldGetName_ = env_->GetMethodID(fldClass, "getName", "()Ljava/lang/String;");
            midFieldGetType_ = env_->GetMethodID(fldClass, "getType", "()Ljava/lang/Class;");
            midFieldGetModifiers_ = env_->GetMethodID(fldClass, "getModifiers", "()I");
        }
        if (clsClass) env_->DeleteLocalRef(clsClass);
        if (fldClass) env_->DeleteLocalRef(fldClass);
        if (env_->ExceptionCheck() == JNI_TRUE) env_->ExceptionClear();
    }

    ~JavaFieldReflectionCache() {
        for (auto& kv : cache_) {
            for (auto& fkv : kv.second) {
                if (fkv.second.fieldClass) env_->DeleteGlobalRef(fkv.second.fieldClass);
                if (fkv.second.componentClass) env_->DeleteGlobalRef(fkv.second.componentClass);
            }
        }
    }

    const ReflectedFieldInfo* FindField(jclass cls, const std::string& fieldName) {
        if (!cls || !midGetName_ || !midGetDeclaredFields_) return nullptr;
        const std::string clsName = GetClassName(cls);
        if (clsName.empty()) return nullptr;
        auto it = cache_.find(clsName);
        if (it == cache_.end()) {
            it = cache_.emplace(clsName, BuildClassFields(cls)).first;
        }
        auto fit = it->second.find(fieldName);
        return (fit != it->second.end()) ? &fit->second : nullptr;
    }

private:
    std::string ReadJString(jstring js) const {
        if (!js) return {};
        const char* utf = env_->GetStringUTFChars(js, nullptr);
        std::string s = utf ? utf : "";
        if (utf) env_->ReleaseStringUTFChars(js, utf);
        return s;
    }

    std::string GetClassName(jclass cls) const {
        auto js = static_cast<jstring>(env_->CallObjectMethod(cls, midGetName_));
        if (env_->ExceptionCheck() == JNI_TRUE) {
            env_->ExceptionClear();
            return {};
        }
        std::string name = ReadJString(js);
        if (js) env_->DeleteLocalRef(js);
        return name;
    }

    static char TypeNameToPrim(const std::string& tname) {
        if (tname == "boolean") return 'Z';
        if (tname == "byte") return 'B';
        if (tname == "char") return 'C';
        if (tname == "short") return 'S';
        if (tname == "int") return 'I';
        if (tname == "long") return 'J';
        if (tname == "float") return 'F';
        if (tname == "double") return 'D';
        return 'L';
    }

    std::unordered_map<std::string, ReflectedFieldInfo> BuildClassFields(jclass startCls) {
        std::unordered_map<std::string, ReflectedFieldInfo> fields;
        jclass cur = static_cast<jclass>(env_->NewLocalRef(startCls));
        while (cur != nullptr) {
            auto arr = static_cast<jobjectArray>(env_->CallObjectMethod(cur, midGetDeclaredFields_));
            if (env_->ExceptionCheck() == JNI_TRUE) {
                env_->ExceptionClear();
                arr = nullptr;
            }
            if (arr != nullptr) {
                const jsize len = env_->GetArrayLength(arr);
                for (jsize i = 0; i < len; ++i) {
                    jobject fld = env_->GetObjectArrayElement(arr, i);
                    if (!fld) continue;
                    const jint mods = env_->CallIntMethod(fld, midFieldGetModifiers_);
                    // Skip static fields (Modifier.STATIC == 0x0008)
                    if ((mods & 0x0008) == 0) {
                        auto jname = static_cast<jstring>(env_->CallObjectMethod(fld, midFieldGetName_));
                        std::string fname = ReadJString(jname);
                        if (jname) env_->DeleteLocalRef(jname);
                        if (!fname.empty() && fields.find(fname) == fields.end()) {
                            jfieldID fid = env_->FromReflectedField(fld);
                            auto typeCls = static_cast<jclass>(env_->CallObjectMethod(fld, midFieldGetType_));
                            if (fid && typeCls) {
                                ReflectedFieldInfo info{};
                                info.fid = fid;
                                const std::string tname = GetClassName(typeCls);
                                info.primType = TypeNameToPrim(tname);
                                info.isString = (tname == "java.lang.String");
                                info.isVector = (tname == "Vector");
                                info.isArray = (env_->CallBooleanMethod(typeCls, midIsArray_) == JNI_TRUE);
                                info.fieldClass = static_cast<jclass>(env_->NewGlobalRef(typeCls));
                                if (info.isArray) {
                                    auto compCls = static_cast<jclass>(env_->CallObjectMethod(typeCls, midGetComponentType_));
                                    if (compCls) {
                                        const std::string cname = GetClassName(compCls);
                                        info.arrayElemPrim = TypeNameToPrim(cname);
                                        if (info.arrayElemPrim == 'L') {
                                            info.componentClass = static_cast<jclass>(env_->NewGlobalRef(compCls));
                                        }
                                        env_->DeleteLocalRef(compCls);
                                    }
                                }
                                fields.emplace(std::move(fname), info);
                            }
                            if (typeCls) env_->DeleteLocalRef(typeCls);
                        }
                    }
                    if (env_->ExceptionCheck() == JNI_TRUE) env_->ExceptionClear();
                    env_->DeleteLocalRef(fld);
                }
                env_->DeleteLocalRef(arr);
            }
            jclass superCls = static_cast<jclass>(env_->CallObjectMethod(cur, midGetSuperclass_));
            if (env_->ExceptionCheck() == JNI_TRUE) {
                env_->ExceptionClear();
                superCls = nullptr;
            }
            env_->DeleteLocalRef(cur);
            cur = superCls;
        }
        return fields;
    }

    JNIEnv* env_ = nullptr;
    jmethodID midGetName_ = nullptr;
    jmethodID midGetSuperclass_ = nullptr;
    jmethodID midGetDeclaredFields_ = nullptr;
    jmethodID midIsArray_ = nullptr;
    jmethodID midGetComponentType_ = nullptr;
    jmethodID midFieldGetName_ = nullptr;
    jmethodID midFieldGetType_ = nullptr;
    jmethodID midFieldGetModifiers_ = nullptr;
    std::unordered_map<std::string, std::unordered_map<std::string, ReflectedFieldInfo>> cache_;
};

// Deferred object_id reference queues (x86: FUN_100a4e30 -> FUN_1000ea50 -> FUN_100a4f10)
// SRC: ChromeEngine2.c:18270-18290 (FUN_1000ea50), 81460-81580 (FUN_100a4e30, FUN_100a4f10)
struct Pending03E9FieldRef {
    jobject targetObj = nullptr; // GlobalRef
    jfieldID fid = nullptr;
    jclass fieldClass = nullptr; // Borrowed from cache
    int32_t mapObjectId = 0;
};

struct Pending03E9ArrayElemRef {
    jobjectArray arrayObj = nullptr; // GlobalRef
    jclass componentClass = nullptr; // Borrowed from cache
    jsize index = 0;
    int32_t mapObjectId = 0;
};

struct Pending03E9RefList {
    jobject targetObj = nullptr; // GlobalRef
    jfieldID fid = nullptr;
    jclass componentClass = nullptr; // Borrowed from cache
    std::vector<int32_t> mapObjectIds;
};

// Deferred ObjectRefList.Validate(Module) queue (x86: FUN_100a4f10 case 0x0D -> FUN_100aa1a0)
// SRC: ChromeEngine2.c:81591-81600, JavaChromeEngine/ObjectRefList.java:26-42
struct Pending03E9ObjectRefListValidate {
    jobject listObj = nullptr; // GlobalRef
};

struct Deserialize03E9Context {
    RuntimeJniBridge* bridge = nullptr;
    JNIEnv* env = nullptr;
    JavaFieldReflectionCache* cache = nullptr;
    uint32_t modHandle = 0;
    jobject modObj = nullptr; // Borrowed from RuntimeModule::javaGlobalRef
    std::vector<Pending03E9FieldRef> fieldRefs;
    std::vector<Pending03E9ArrayElemRef> arrayElemRefs;
    std::vector<Pending03E9RefList> refLists;
    std::vector<Pending03E9ObjectRefListValidate> objectRefListsToValidate;

    void ReleasePendingGlobalRefs() {
        for (auto& r : fieldRefs) {
            if (r.targetObj) env->DeleteGlobalRef(r.targetObj);
        }
        fieldRefs.clear();
        for (auto& r : arrayElemRefs) {
            if (r.arrayObj) env->DeleteGlobalRef(r.arrayObj);
        }
        arrayElemRefs.clear();
        for (auto& r : refLists) {
            if (r.targetObj) env->DeleteGlobalRef(r.targetObj);
        }
        refLists.clear();
        for (auto& r : objectRefListsToValidate) {
            if (r.listObj) env->DeleteGlobalRef(r.listObj);
        }
        objectRefListsToValidate.clear();
    }
};

void ParseSemicolonObjectIdList(const std::string& s, std::vector<int32_t>& outIds) {
    // SRC: ChromeEngine2.c:81715-81762 (FUN_100a4f10 preserves slot count/indices for every non-empty token)
    size_t start = 0;
    while (start < s.size()) {
        size_t semi = s.find(';', start);
        if (semi == std::string::npos) semi = s.size();
        if (semi > start) {
            int32_t id = 0;
            try {
                id = std::stoi(s.substr(start, semi - start));
            } catch (...) {
                id = 0;
            }
            outIds.push_back(id);
        }
        start = semi + 1;
    }
}

// Helper for 0x13 (Script), 0x14 (FileName), 0x15 (AnimSeq) single-String wrapper classes
// SRC: ChromeEngine2.c:83395 (FUN_100aa270), 83438 (FUN_100aa350), 83453 (FUN_100aa3a0)
jobject CreateStringWrapperObject(JNIEnv* env, const char* className, const std::string& value) {
    jclass cls = env->FindClass(className);
    if (env->ExceptionCheck() == JNI_TRUE || !cls) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return nullptr;
    }
    jmethodID ctor = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;)V");
    jobject inst = nullptr;
    if (env->ExceptionCheck() != JNI_TRUE && ctor) {
        jstring js = env->NewStringUTF(value.c_str());
        inst = env->NewObject(cls, ctor, js);
        if (js) env->DeleteLocalRef(js);
    }
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        inst = nullptr;
    }
    env->DeleteLocalRef(cls);
    return inst;
}

// Helper for 0x12 (Enum subclass) instantiation via <init>(I)V or <init>()V + nValue
// SRC: ChromeEngine2.c:80195, 83361 (FUN_100aa1d0, GSStandardClasses+0x94)
jobject CreateEnumObject(JNIEnv* env, jclass enumCls, int32_t intVal) {
    if (!enumCls) return nullptr;
    jobject inst = nullptr;
    jmethodID ctorInt = env->GetMethodID(enumCls, "<init>", "(I)V");
    if (env->ExceptionCheck() != JNI_TRUE && ctorInt) {
        inst = env->NewObject(enumCls, ctorInt, static_cast<jint>(intVal));
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
            inst = nullptr;
        }
        return inst;
    }
    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    jmethodID ctorDef = env->GetMethodID(enumCls, "<init>", "()V");
    if (env->ExceptionCheck() != JNI_TRUE && ctorDef) {
        inst = env->NewObject(enumCls, ctorDef);
        if (env->ExceptionCheck() != JNI_TRUE && inst) {
            jfieldID valFid = env->GetFieldID(enumCls, "nValue", "I");
            if (env->ExceptionCheck() != JNI_TRUE && valFid) {
                env->SetIntField(inst, valFid, static_cast<jint>(intVal));
            }
        }
    }
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        inst = nullptr;
    }
    return inst;
}

bool Deserialize03E9List(Attr03E9Reader& reader,
                         jobject targetObj,
                         jclass targetCls,
                         Deserialize03E9Context& ctx,
                         int depth);

// Instantiate nested MetaObject (0x0F) — prefers GameObject via CreateJavaObject, falls back to NewObject()
// SRC: ChromeEngine2.c:79435-79566 (FUN_100a1380)
jobject CreateNestedMetaObject(const std::string& nestedClass,
                               Deserialize03E9Context& ctx,
                               bool& outIsLocal,
                               uint32_t& outHandle) {
    outIsLocal = false;
    outHandle = 0;
    if (nestedClass.empty()) return nullptr;
    std::string err;
    const uint32_t h = ctx.bridge->CreateJavaObject(nestedClass, false, ctx.modHandle, err);
    if (h != 0) {
        outHandle = h;
        // Queue nested 0x0F GameObject (e.g. dlg_Line, Action, Condition, Weapon) for OnCreate/OnPostCreate
        // in RunModuleCreateSequence after its fields & refs are deserialized.
        // SRC: ChromeEngine2.c:79480-79493 (FUN_100a1380: FUN_101cdee0 + FUN_100a15b0 + vtable+0x2c OnInit)
        if (auto* mod = ctx.bridge->FindModule(ctx.modHandle)) {
            mod->pendingCreateIds.push_back(h);
        }
        if (auto* obj = ctx.bridge->FindObject(h)) {
            // SRC: ChromeEngine2.c:79475-79495 (FUN_100a1380: *(byte*)(obj + 0x42) = 1 createdDuringLoading)
            obj->createdDuringLoading = true;
            return static_cast<jobject>(obj->javaGlobalRef);
        }
    }
    // Non-GameObject Java class fallback (e.g., plain data structs)
    std::string jniPath = nestedClass;
    std::replace(jniPath.begin(), jniPath.end(), '.', '/');
    jclass cls = ctx.env->FindClass(jniPath.c_str());
    if (ctx.env->ExceptionCheck() == JNI_TRUE) {
        ctx.env->ExceptionClear();
        return nullptr;
    }
    if (!cls) return nullptr;
    jmethodID ctor = ctx.env->GetMethodID(cls, "<init>", "()V");
    if (ctx.env->ExceptionCheck() == JNI_TRUE || !ctor) {
        if (ctx.env->ExceptionCheck() == JNI_TRUE) ctx.env->ExceptionClear();
        ctx.env->DeleteLocalRef(cls);
        return nullptr;
    }
    jobject inst = ctx.env->NewObject(cls, ctor);
    ctx.env->DeleteLocalRef(cls);
    if (ctx.env->ExceptionCheck() == JNI_TRUE) {
        ctx.env->ExceptionClear();
        return nullptr;
    }
    outIsLocal = true;
    return inst;
}

bool Deserialize03E9Value(Attr03E9Reader& reader,
                          uint8_t type,
                          const ReflectedFieldInfo* field,
                          jobject targetObj,
                          Deserialize03E9Context& ctx,
                          int depth) {
    if (depth > 32) return false;
    JNIEnv* env = ctx.env;
    auto clearEx = [env]() {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    };

    switch (type) {
    case 0x00:
    case 0x01: {
        uint8_t v = 0;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'Z') env->SetBooleanField(targetObj, field->fid, v != 0 ? JNI_TRUE : JNI_FALSE);
            else if (field->primType == 'B') env->SetByteField(targetObj, field->fid, static_cast<jbyte>(v));
            else if (field->primType == 'C') env->SetCharField(targetObj, field->fid, static_cast<jchar>(v));
            else if (field->primType == 'I') env->SetIntField(targetObj, field->fid, static_cast<jint>(v));
            clearEx();
        }
        return true;
    }
    case 0x02: {
        int32_t v = 0;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'I') env->SetIntField(targetObj, field->fid, static_cast<jint>(v));
            else if (field->primType == 'Z') env->SetBooleanField(targetObj, field->fid, v != 0 ? JNI_TRUE : JNI_FALSE);
            else if (field->primType == 'F') env->SetFloatField(targetObj, field->fid, static_cast<jfloat>(v));
            else if (field->primType == 'S') env->SetShortField(targetObj, field->fid, static_cast<jshort>(v));
            else if (field->primType == 'B') env->SetByteField(targetObj, field->fid, static_cast<jbyte>(v));
            clearEx();
        }
        return true;
    }
    case 0x12: {
        // Enum subclass instance (SRC: ChromeEngine2.c:80195, 83361 FUN_100aa1d0)
        int32_t v = 0;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'L' && field->fieldClass) {
                jobject enumObj = CreateEnumObject(env, field->fieldClass, v);
                if (enumObj) {
                    env->SetObjectField(targetObj, field->fid, enumObj);
                    env->DeleteLocalRef(enumObj);
                }
            } else if (field->primType == 'I') {
                env->SetIntField(targetObj, field->fid, static_cast<jint>(v));
            } else if (field->primType == 'Z') {
                env->SetBooleanField(targetObj, field->fid, v != 0 ? JNI_TRUE : JNI_FALSE);
            }
            clearEx();
        }
        return true;
    }
    case 0x03: {
        float v = 0.0f;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'F') env->SetFloatField(targetObj, field->fid, v);
            else if (field->primType == 'D') env->SetDoubleField(targetObj, field->fid, static_cast<jdouble>(v));
            else if (field->primType == 'I') env->SetIntField(targetObj, field->fid, static_cast<jint>(v));
            clearEx();
        }
        return true;
    }
    case 0x04: {
        double v = 0.0;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'D') env->SetDoubleField(targetObj, field->fid, v);
            else if (field->primType == 'J') {
                int64_t iv = 0;
                std::memcpy(&iv, &v, sizeof(iv));
                env->SetLongField(targetObj, field->fid, static_cast<jlong>(iv));
            }
            clearEx();
        }
        return true;
    }
    case 0x05: {
        int16_t v = 0;
        if (!reader.Read(v)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'S') env->SetShortField(targetObj, field->fid, static_cast<jshort>(v));
            else if (field->primType == 'I') env->SetIntField(targetObj, field->fid, static_cast<jint>(v));
            clearEx();
        }
        return true;
    }
    case 0x06: {
        std::string s;
        if (!reader.ReadStl2(s)) return false;
        if (targetObj && field && field->isString) {
            jstring js = env->NewStringUTF(s.c_str());
            if (js) {
                env->SetObjectField(targetObj, field->fid, js);
                env->DeleteLocalRef(js);
            }
            clearEx();
        }
        return true;
    }
    case 0x0D: {
        // ObjectRefList (SRC: ChromeEngine2.c:79955, 81591-81600, 83310 FUN_100aa120/140/1a0; ObjectRefList.java:26-42)
        std::string s;
        if (!reader.ReadStl2(s)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->isString) {
                jstring js = env->NewStringUTF(s.c_str());
                if (js) {
                    env->SetObjectField(targetObj, field->fid, js);
                    env->DeleteLocalRef(js);
                }
            } else if (field->primType == 'L') {
                jclass listCls = env->FindClass("ObjectRefList");
                if (env->ExceptionCheck() != JNI_TRUE && listCls) {
                    jmethodID ctor = env->GetMethodID(listCls, "<init>", "()V");
                    jfieldID sListFid = env->GetFieldID(listCls, "sList", "Ljava/lang/String;");
                    if (env->ExceptionCheck() != JNI_TRUE && ctor && sListFid) {
                        jobject listObj = env->NewObject(listCls, ctor);
                        if (listObj && env->ExceptionCheck() != JNI_TRUE) {
                            jstring js = env->NewStringUTF(s.c_str());
                            env->SetObjectField(listObj, sListFid, js);
                            if (js) env->DeleteLocalRef(js);
                            if (!field->fieldClass || env->IsInstanceOf(listObj, field->fieldClass) == JNI_TRUE) {
                                env->SetObjectField(targetObj, field->fid, listObj);
                                Pending03E9ObjectRefListValidate pv{};
                                pv.listObj = env->NewGlobalRef(listObj);
                                ctx.objectRefListsToValidate.push_back(pv);
                            }
                            env->DeleteLocalRef(listObj);
                        }
                    }
                    env->DeleteLocalRef(listCls);
                }
            }
            clearEx();
        }
        return true;
    }
    case 0x0E: {
        // Path[] via loadingModule.GetPathListByIDs(str) (SRC: ChromeEngine2.c:80025, 83080 FUN_100a9c70)
        std::string s;
        if (!reader.ReadStl2(s)) return false;
        if (targetObj && field) {
            if (field->isString) {
                jstring js = env->NewStringUTF(s.c_str());
                if (js) {
                    env->SetObjectField(targetObj, field->fid, js);
                    env->DeleteLocalRef(js);
                }
            } else if (ctx.modObj != nullptr) {
                jclass modCls = env->GetObjectClass(ctx.modObj);
                jmethodID mid = modCls ? env->GetMethodID(modCls, "GetPathListByIDs", "(Ljava/lang/String;)[LPath;") : nullptr;
                if (env->ExceptionCheck() != JNI_TRUE && mid) {
                    jstring js = env->NewStringUTF(s.c_str());
                    jobject pathArr = env->CallObjectMethod(ctx.modObj, mid, js);
                    if (js) env->DeleteLocalRef(js);
                    if (env->ExceptionCheck() != JNI_TRUE && pathArr) {
                        if (!field->fieldClass || env->IsInstanceOf(pathArr, field->fieldClass) == JNI_TRUE) {
                            env->SetObjectField(targetObj, field->fid, pathArr);
                        }
                        env->DeleteLocalRef(pathArr);
                    }
                }
                if (modCls) env->DeleteLocalRef(modCls);
            }
            clearEx();
        }
        return true;
    }
    case 0x13:
    case 0x14:
    case 0x15: {
        // 0x13 = Script(String) (ChromeEngine2.c:80233, 83395 FUN_100aa270)
        // 0x14 = FileName(String) (ChromeEngine2.c:80288, 83453 FUN_100aa3a0)
        // 0x15 = AnimSeq(String) (ChromeEngine2.c:80326, 83438 FUN_100aa350)
        std::string s;
        if (!reader.ReadStl2(s)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->isString) {
                jstring js = env->NewStringUTF(s.c_str());
                if (js) {
                    env->SetObjectField(targetObj, field->fid, js);
                    env->DeleteLocalRef(js);
                }
            } else if (field->primType == 'L') {
                const char* wrapperCls = (type == 0x13) ? "Script" : ((type == 0x14) ? "FileName" : "AnimSeq");
                jobject wrapObj = CreateStringWrapperObject(env, wrapperCls, s);
                if (wrapObj) {
                    if (!field->fieldClass || env->IsInstanceOf(wrapObj, field->fieldClass) == JNI_TRUE) {
                        env->SetObjectField(targetObj, field->fid, wrapObj);
                    }
                    env->DeleteLocalRef(wrapObj);
                }
            }
            clearEx();
        }
        return true;
    }
    case 0x08: {
        float vec[3]{};
        if (!reader.Read(vec)) return false;
        if (targetObj && field && field->isVector) {
            auto jv = static_cast<jobject>(ctx.bridge->CreateJavaVector(vec[0], vec[1], vec[2]));
            if (jv) {
                env->SetObjectField(targetObj, field->fid, jv);
                env->DeleteLocalRef(jv);
            }
            clearEx();
        }
        return true;
    }
    case 0x09: {
        uint32_t bval = 0;
        if (!reader.Read(bval)) return false;
        if (targetObj && field && !field->isArray) {
            if (field->primType == 'Z') env->SetBooleanField(targetObj, field->fid, bval != 0 ? JNI_TRUE : JNI_FALSE);
            else if (field->primType == 'I') env->SetIntField(targetObj, field->fid, static_cast<jint>(bval != 0 ? 1 : 0));
            clearEx();
        }
        return true;
    }
    case 0x0C: {
        uint32_t refId = 0;
        if (!reader.Read(refId)) return false;
        if (targetObj && field && !field->isArray && field->primType == 'L' && refId != 0) {
            Pending03E9FieldRef pr{};
            pr.targetObj = env->NewGlobalRef(targetObj);
            pr.fid = field->fid;
            pr.fieldClass = field->fieldClass;
            pr.mapObjectId = static_cast<int32_t>(refId);
            ctx.fieldRefs.push_back(pr);
        }
        return true;
    }
    case 0x11: {
        std::string listStr;
        if (!reader.ReadStl2(listStr)) return false;
        if (targetObj && field && field->isArray && field->componentClass) {
            Pending03E9RefList rl{};
            rl.targetObj = env->NewGlobalRef(targetObj);
            rl.fid = field->fid;
            rl.componentClass = field->componentClass;
            ParseSemicolonObjectIdList(listStr, rl.mapObjectIds);
            ctx.refLists.push_back(std::move(rl));
        }
        return true;
    }
    case 0x0F: {
        // Nested MetaObject (SRC: ChromeEngine2.c:79435-79566, FUN_100a1380)
        std::string nestedClass;
        if (!reader.ReadStl2(nestedClass)) return false;
        if (nestedClass.empty()) return true;

        bool isLocal = false;
        uint32_t nestedHandle = 0;
        jobject nestedObj = CreateNestedMetaObject(nestedClass, ctx, isLocal, nestedHandle);
        jclass nestedCls = nestedObj ? env->GetObjectClass(nestedObj) : nullptr;
        const bool ok = Deserialize03E9List(reader, nestedObj, nestedCls, ctx, depth + 1);
        if (nestedCls) env->DeleteLocalRef(nestedCls);

        // Invoke CMeshObject::OnInit LoadMesh after 0x03E9 fields are deserialized (before OnCreate)
        // SRC: ChromeEngine2.c:79490-79493 (FUN_100a1380 calls vtable+0x2c OnInit after FUN_100a15b0),
        //      60371-60395 (FUN_1007b170: CMeshObject::OnInit calls vtable+0xf4 LoadMesh before FUN_100588b0)
        if (ok && nestedHandle != 0) {
            if (auto* nestedMo = ctx.bridge->FindMeshObject(nestedHandle)) {
                ctx.bridge->SyncAndLoadMeshFromJavaField(*nestedMo);
            }
        }

        if (ok && nestedObj && targetObj && field && !field->isArray && field->primType == 'L') {
            if (!field->fieldClass || env->IsInstanceOf(nestedObj, field->fieldClass) == JNI_TRUE) {
                env->SetObjectField(targetObj, field->fid, nestedObj);
            }
            clearEx();
        }
        if (isLocal && nestedObj) env->DeleteLocalRef(nestedObj);
        return ok;
    }
    case 0x10: {
        // Array of elements (actions, object refs, strings, primitives)
        // SRC: ChromeEngine2.c:80050-80280 (FUN_100a15b0 case 0x10)
        int32_t count = 0;
        if (!reader.Read(count) || count < 0 || count > 65536) return false;

        jobjectArray objArr = nullptr;
        jintArray intArr = nullptr;
        jfloatArray fltArr = nullptr;
        jbooleanArray boolArr = nullptr;
        if (targetObj && field && field->isArray) {
            if (field->arrayElemPrim == 'L' && field->componentClass) {
                objArr = env->NewObjectArray(static_cast<jsize>(count), field->componentClass, nullptr);
            } else if (field->arrayElemPrim == 'I') {
                intArr = env->NewIntArray(static_cast<jsize>(count));
            } else if (field->arrayElemPrim == 'F') {
                fltArr = env->NewFloatArray(static_cast<jsize>(count));
            } else if (field->arrayElemPrim == 'Z') {
                boolArr = env->NewBooleanArray(static_cast<jsize>(count));
            }
            clearEx();
        }

        for (int32_t i = 0; i < count; ++i) {
            uint8_t elemType = 0;
            if (!reader.Read(elemType)) {
                if (objArr) env->DeleteLocalRef(objArr);
                if (intArr) env->DeleteLocalRef(intArr);
                if (fltArr) env->DeleteLocalRef(fltArr);
                if (boolArr) env->DeleteLocalRef(boolArr);
                return false;
            }
            std::string elemName;
            if (!reader.ReadStl2(elemName)) {
                if (objArr) env->DeleteLocalRef(objArr);
                if (intArr) env->DeleteLocalRef(intArr);
                if (fltArr) env->DeleteLocalRef(fltArr);
                if (boolArr) env->DeleteLocalRef(boolArr);
                return false;
            }
            uint8_t isNull = 0;
            if (!reader.Read(isNull)) {
                if (objArr) env->DeleteLocalRef(objArr);
                if (intArr) env->DeleteLocalRef(intArr);
                if (fltArr) env->DeleteLocalRef(fltArr);
                if (boolArr) env->DeleteLocalRef(boolArr);
                return false;
            }
            if (isNull != 0) continue;

            if (elemType == 0x0F) {
                std::string nestedClass;
                if (!reader.ReadStl2(nestedClass)) return false;
                if (!nestedClass.empty()) {
                    bool isLocal = false;
                    uint32_t nestedHandle = 0;
                    jobject nestedObj = CreateNestedMetaObject(nestedClass, ctx, isLocal, nestedHandle);
                    jclass nestedCls = nestedObj ? env->GetObjectClass(nestedObj) : nullptr;
                    const bool ok = Deserialize03E9List(reader, nestedObj, nestedCls, ctx, depth + 1);
                    if (nestedCls) env->DeleteLocalRef(nestedCls);
                    // Invoke CMeshObject::OnInit LoadMesh after 0x03E9 fields are deserialized (before OnCreate)
                    // SRC: ChromeEngine2.c:79490-79493 (FUN_100a1380 calls vtable+0x2c OnInit after FUN_100a15b0),
                    //      60371-60395 (FUN_1007b170: CMeshObject::OnInit calls vtable+0xf4 LoadMesh before FUN_100588b0)
                    if (ok && nestedHandle != 0) {
                        if (auto* nestedMo = ctx.bridge->FindMeshObject(nestedHandle)) {
                            ctx.bridge->SyncAndLoadMeshFromJavaField(*nestedMo);
                        }
                    }
                    if (ok && objArr && nestedObj) {
                        if (!field->componentClass || env->IsInstanceOf(nestedObj, field->componentClass) == JNI_TRUE) {
                            env->SetObjectArrayElement(objArr, static_cast<jsize>(i), nestedObj);
                        }
                        clearEx();
                    }
                    if (isLocal && nestedObj) env->DeleteLocalRef(nestedObj);
                    if (!ok) return false;
                }
            } else if (elemType == 0x0C) {
                uint32_t refId = 0;
                if (!reader.Read(refId)) return false;
                if (objArr && refId != 0) {
                    Pending03E9ArrayElemRef er{};
                    er.arrayObj = static_cast<jobjectArray>(env->NewGlobalRef(objArr));
                    er.componentClass = field->componentClass;
                    er.index = static_cast<jsize>(i);
                    er.mapObjectId = static_cast<int32_t>(refId);
                    ctx.arrayElemRefs.push_back(er);
                }
            } else if (elemType == 0x06) {
                std::string s;
                if (!reader.ReadStl2(s)) return false;
                if (objArr) {
                    jstring js = env->NewStringUTF(s.c_str());
                    if (js) {
                        if (!field->componentClass || env->IsInstanceOf(js, field->componentClass) == JNI_TRUE) {
                            env->SetObjectArrayElement(objArr, static_cast<jsize>(i), js);
                        }
                        env->DeleteLocalRef(js);
                    }
                    clearEx();
                }
            } else if (elemType == 0x13 || elemType == 0x14 || elemType == 0x15) {
                std::string s;
                if (!reader.ReadStl2(s)) return false;
                if (objArr) {
                    const char* wrapperCls = (elemType == 0x13) ? "Script" : ((elemType == 0x14) ? "FileName" : "AnimSeq");
                    jobject wrapObj = CreateStringWrapperObject(env, wrapperCls, s);
                    if (wrapObj) {
                        if (!field->componentClass || env->IsInstanceOf(wrapObj, field->componentClass) == JNI_TRUE) {
                            env->SetObjectArrayElement(objArr, static_cast<jsize>(i), wrapObj);
                        }
                        env->DeleteLocalRef(wrapObj);
                    }
                    clearEx();
                }
            } else if (elemType == 0x12) {
                int32_t iv = 0;
                if (!reader.Read(iv)) return false;
                if (objArr && field->componentClass) {
                    jobject enumObj = CreateEnumObject(env, field->componentClass, iv);
                    if (enumObj) {
                        env->SetObjectArrayElement(objArr, static_cast<jsize>(i), enumObj);
                        env->DeleteLocalRef(enumObj);
                    }
                    clearEx();
                } else if (intArr) {
                    jint jiv = static_cast<jint>(iv);
                    env->SetIntArrayRegion(intArr, static_cast<jsize>(i), 1, &jiv);
                    clearEx();
                }
            } else if (elemType == 0x08) {
                float vec[3]{};
                if (!reader.Read(vec)) return false;
                if (objArr) {
                    auto jv = static_cast<jobject>(ctx.bridge->CreateJavaVector(vec[0], vec[1], vec[2]));
                    if (jv) {
                        if (!field->componentClass || env->IsInstanceOf(jv, field->componentClass) == JNI_TRUE) {
                            env->SetObjectArrayElement(objArr, static_cast<jsize>(i), jv);
                        }
                        env->DeleteLocalRef(jv);
                    }
                    clearEx();
                }
            } else if (elemType == 0x02) {
                int32_t iv = 0;
                if (!reader.Read(iv)) return false;
                if (intArr) {
                    jint jiv = static_cast<jint>(iv);
                    env->SetIntArrayRegion(intArr, static_cast<jsize>(i), 1, &jiv);
                    clearEx();
                }
            } else if (elemType == 0x03) {
                float fv = 0.0f;
                if (!reader.Read(fv)) return false;
                if (fltArr) {
                    jfloat jfv = fv;
                    env->SetFloatArrayRegion(fltArr, static_cast<jsize>(i), 1, &jfv);
                    clearEx();
                }
            } else if (elemType == 0x09) {
                uint32_t bv = 0;
                if (!reader.Read(bv)) return false;
                if (boolArr) {
                    jboolean jbv = (bv != 0) ? JNI_TRUE : JNI_FALSE;
                    env->SetBooleanArrayRegion(boolArr, static_cast<jsize>(i), 1, &jbv);
                    clearEx();
                }
            } else {
                if (!Deserialize03E9Value(reader, elemType, nullptr, nullptr, ctx, depth + 1)) {
                    return false;
                }
            }
        }

        if (targetObj && field && field->isArray) {
            if (objArr) env->SetObjectField(targetObj, field->fid, objArr);
            else if (intArr) env->SetObjectField(targetObj, field->fid, intArr);
            else if (fltArr) env->SetObjectField(targetObj, field->fid, fltArr);
            else if (boolArr) env->SetObjectField(targetObj, field->fid, boolArr);
            clearEx();
        }
        if (objArr) env->DeleteLocalRef(objArr);
        if (intArr) env->DeleteLocalRef(intArr);
        if (fltArr) env->DeleteLocalRef(fltArr);
        if (boolArr) env->DeleteLocalRef(boolArr);
        return true;
    }
    default:
        return false;
    }
}

bool Deserialize03E9List(Attr03E9Reader& reader,
                         jobject targetObj,
                         jclass targetCls,
                         Deserialize03E9Context& ctx,
                         int depth) {
    if (depth > 32) return false;
    while (!reader.AtEnd()) {
        uint8_t type = 0;
        if (!reader.Read(type)) return false;
        if (type == 0xFF) return true;

        std::string name;
        if (!reader.ReadStl2(name)) return false;

        const ReflectedFieldInfo* field =
            (targetObj && targetCls && ctx.cache) ? ctx.cache->FindField(targetCls, name) : nullptr;
        if (!Deserialize03E9Value(reader, type, field, targetObj, ctx, depth)) {
            return false;
        }
    }
    return true;
}

void ResolvePending03E9Refs(RuntimeModule& mod, Deserialize03E9Context& ctx) {
    // SRC: ChromeEngine2.c:18270-18290 (FUN_1000ea50 "Updating object refs..."), 81526 (FUN_100a4f10)
    JNIEnv* env = ctx.env;
    auto resolveObj = [&](int32_t mapObjId) -> jobject {
        auto it = mod.mapObjectIdToHandle.find(mapObjId);
        if (it == mod.mapObjectIdToHandle.end()) return nullptr;
        auto* obj = ctx.bridge->FindObject(it->second);
        return (obj && obj->javaGlobalRef) ? static_cast<jobject>(obj->javaGlobalRef) : nullptr;
    };

    for (const auto& r : ctx.fieldRefs) {
        jobject resolved = resolveObj(r.mapObjectId);
        if (resolved && r.targetObj && r.fid) {
            if (!r.fieldClass || env->IsInstanceOf(resolved, r.fieldClass) == JNI_TRUE) {
                env->SetObjectField(r.targetObj, r.fid, resolved);
            }
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        }
    }

    for (const auto& r : ctx.arrayElemRefs) {
        jobject resolved = resolveObj(r.mapObjectId);
        if (resolved && r.arrayObj) {
            if (!r.componentClass || env->IsInstanceOf(resolved, r.componentClass) == JNI_TRUE) {
                env->SetObjectArrayElement(r.arrayObj, r.index, resolved);
            }
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        }
    }

    for (const auto& rl : ctx.refLists) {
        // SRC: ChromeEngine2.c:81715-81762 (FUN_100a4f10 preserves array length & slot indices; unresolved stay null)
        if (!rl.targetObj || !rl.fid || !rl.componentClass) continue;
        jobjectArray arr = env->NewObjectArray(static_cast<jsize>(rl.mapObjectIds.size()), rl.componentClass, nullptr);
        if (arr) {
            for (jsize i = 0; i < static_cast<jsize>(rl.mapObjectIds.size()); ++i) {
                const int32_t mid = rl.mapObjectIds[static_cast<size_t>(i)];
                if (mid != 0) {
                    if (jobject ro = resolveObj(mid)) {
                        if (env->IsInstanceOf(ro, rl.componentClass) == JNI_TRUE) {
                            env->SetObjectArrayElement(arr, i, ro);
                        }
                    }
                }
            }
            env->SetObjectField(rl.targetObj, rl.fid, arr);
            env->DeleteLocalRef(arr);
        }
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    }

    // Validate deferred ObjectRefList instances (SRC: ChromeEngine2.c:81591-81600, ObjectRefList.java:26-42)
    if (!ctx.objectRefListsToValidate.empty() && ctx.modObj != nullptr) {
        jclass listCls = env->FindClass("ObjectRefList");
        jmethodID valMid = (listCls && env->ExceptionCheck() != JNI_TRUE)
                               ? env->GetMethodID(listCls, "Validate", "(LModule;)V")
                               : nullptr;
        if (valMid && env->ExceptionCheck() != JNI_TRUE) {
            for (const auto& pv : ctx.objectRefListsToValidate) {
                if (pv.listObj) {
                    env->CallVoidMethod(pv.listObj, valMid, ctx.modObj);
                    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                }
            }
        }
        if (listCls) env->DeleteLocalRef(listCls);
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    }

    ctx.ReleasePendingGlobalRefs();
}

} // namespace

uint32_t RuntimeJniBridge::LoadModuleFromMap(const std::string& mapRelativePath,
                                             uint32_t callerHandle,
                                             std::string& outError) {
    if (env_ == nullptr) {
        outError = "JNI bridge not initialized.";
        return 0;
    }

    const std::filesystem::path resolvedMap = ResolveGamePath(mapRelativePath);
    std::error_code ec;
    if (!std::filesystem::exists(resolvedMap, ec)) {
        outError = "Map file not found: " + resolvedMap.string();
        return 0;
    }

    // Reset loading progress (phase 0 = reading .map)
    // SRC: ChromeEngine2.c:242603-242628 (FUN_101d4660: CLoadingProgress resets lastProgress before 0.0f dispatch)
    loadingProgress_.onCreateCount = 0;
    loadingProgress_.phase = 0;
    loadingProgress_.totalObjects = 1.0f;
    loadingProgress_.lastProgress = -1.0f;
    loadingProgressHistory_.clear();
    InvokeOnLoadingProgress(callerHandle, 0.0f);

    auto levelMap = std::make_unique<chrome::level::RuntimeLevelMap>();
    if (!chrome::level::LoadLevelMapFile(resolvedMap, *levelMap, outError)) {
        return 0;
    }

    const float readWeight = 1.0f - loadingProgress_.onCreatePercentage;
    InvokeOnLoadingProgress(callerHandle, readWeight);

    // Determine Java module class from .map root chunk (e.g. ChromeModuleSingle / FilmModule)
    std::string moduleClass = levelMap->level_name;
    if (moduleClass.empty()) {
        moduleClass = "ChromeModuleSingle";
    }
    // Verify class exists in code.pak; fallback to base Module if needed
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jclass probe = env->FindClass(moduleClass.c_str());
    if (probe == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        moduleClass = "Module";
    } else {
        env->DeleteLocalRef(probe);
    }

    // Instantiate Java Module without calling OnCreate yet (we attach map metadata first)
    const uint32_t modHandle = CreateJavaObject(moduleClass, false, callerHandle, outError);
    if (modHandle == 0) {
        return 0;
    }

    RuntimeModule* mod = FindModule(modHandle);
    CHROME_VERIFY(mod != nullptr, "Created module handle did not resolve to RuntimeModule");

    mod->mapPath = mapRelativePath;
    mod->resolvedMapPath = resolvedMap;
    mod->name = levelMap->instance_name;

    const std::filesystem::path mapDir = resolvedMap.parent_path();
    mod->lmapsZipPath = mapDir / "lmaps.zip";
    mod->texturesDirPath = mapDir / "textures";
    mod->hasLmapsZip = std::filesystem::exists(mod->lmapsZipPath, ec);
    mod->hasTexturesDir = std::filesystem::exists(mod->texturesDirPath, ec) &&
                          std::filesystem::is_directory(mod->texturesDirPath, ec);

    const size_t objCount = levelMap->objects.size();
    mod->levelMap = std::move(levelMap);

    // RE-027: Load terrain .height into RuntimeTerrainSampler (SRC: RE-006/RE-007/RE-027)
    if (mod->levelMap->terrain.present && !mod->levelMap->terrain.height_path.empty()) {
        std::filesystem::path hmPath = ResolveGamePath(mod->levelMap->terrain.height_path);
        if (!std::filesystem::exists(hmPath, ec)) {
            hmPath = mapDir / std::filesystem::path(mod->levelMap->terrain.height_path).filename();
        }
        std::string hmErr;
        if (chrome::level::LoadHeightMapFile(hmPath, mod->heightMap, hmErr)) {
            mod->terrainSampler.Initialize(mod->heightMap, mod->levelMap->terrain);
        }
    }

    // Sync level fog state from 0x0007 DiskLevelFog (SRC: ChromeEngine2.c:16744-16758 FUN_1000c910, RE-008)
    mod->fogColor[0] = mod->levelMap->fog.color[0];
    mod->fogColor[1] = mod->levelMap->fog.color[1];
    mod->fogColor[2] = mod->levelMap->fog.color[2];
    mod->fogNear = mod->levelMap->fog.near_dist;
    mod->fogFar = mod->levelMap->fog.far_dist;
    mod->fogType = mod->levelMap->fog.enabled ? mod->levelMap->fog.fog_type : 0;
    mod->fogDensity = mod->levelMap->fog.density;

    // Sync CTrees visibility range from 0x0008 -> 0x000F / 0x004F before Java OnCreate
    // SRC: ChromeEngine2.c:45177-45180 (FUN_10044490), 49419-49425 (0x000F), 49456-49464 (0x004F)
    if (mod->levelMap->has_trees_visibility) {
        mod->treesVisibilityBlendRange = mod->levelMap->trees_vis_near;
        mod->treesVisibilityRange = mod->levelMap->trees_vis_far;
    }

    // Bind CMovieManager player to loaded 0x0020 movies (SRC: RE-017/RE-022/RE-027)
    mod->moviePlayer.SetMovies(&mod->levelMap->movies);

    // 1. Instantiate dynamic .map objects in JVM FIRST so mapObjectIdToHandle is populated before collision/refs
    // SRC: ChromeEngine2.c:77486-77562 (FUN_1009f420), 225482-225565 (FUN_101ba390 CMovieTrackObject::FindObject)
    mod->staticMapMeshCount = 0;
    mod->dynamicMapObjectCount = 0;
    for (const auto& mapObj : mod->levelMap->objects) {
        if (mapObj.class_name == "MeshObject") {
            ++mod->staticMapMeshCount;
        } else {
            ++mod->dynamicMapObjectCount;
        }
    }

    if (config_.instantiateLevelObjects) {
        std::unordered_set<uint32_t> movieReferencedObjIds;
        std::unordered_set<std::string> movieReferencedObjNames;
        auto toLowerStr = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        };
        for (const auto& mv : mod->levelMap->movies) {
            for (const auto& tr : mv.object_tracks) {
                if (tr.by_name && !tr.object_name.empty()) {
                    movieReferencedObjNames.insert(toLowerStr(tr.object_name));
                } else if (!tr.by_name && tr.object_id != 0) {
                    movieReferencedObjIds.insert(tr.object_id);
                }
            }
            for (const auto& cam : mv.cameras) {
                for (const auto& k : cam.pos_keys) {
                    if (k.obj_ref_id > 0) movieReferencedObjIds.insert(static_cast<uint32_t>(k.obj_ref_id));
                }
                for (const auto& k : cam.target_keys) {
                    if (k.obj_ref_id > 0) movieReferencedObjIds.insert(static_cast<uint32_t>(k.obj_ref_id));
                }
            }
        }

        auto instantiateMapObj = [&](const chrome::level::RuntimeMapObject& mapObj) {
            if (static_cast<int32_t>(mapObj.object_id) >= mod->nextObjectId) {
                mod->nextObjectId = static_cast<int32_t>(mapObj.object_id) + 1;
            }
            if (mapObj.class_name.empty()) {
                return;
            }
            const bool isMovieActor =
                (movieReferencedObjIds.find(mapObj.object_id) != movieReferencedObjIds.end()) ||
                (!mapObj.instance_name.empty() &&
                 movieReferencedObjNames.find(toLowerStr(mapObj.instance_name)) != movieReferencedObjNames.end());
            // SRC: ChromeEngine2.c:22706 (ChunkLoadGameObject calls CreateObject with param_2=0 so static MeshObject gets a JVM object),
            //      ChromeEngine2.c:55197 (CControlObject default flags = 0x05343029, bit 0x100000 = EFlags._NOT_STATIC set by default),
            //      ChromeEngine2.c:56149 (FUN_10059ad0: 0x000D normalizes bit 0x100000 = EFlags._NOT_STATIC via ^ 0x100000),
            //      ChromeEngine2.c:98246/99031 (FUN_100d39e0/FUN_100d6580: 0x100000 separates MovingNonODEObjects from StaticObjects),
            //      JavaChromeEngine/Enums/EFlags.java:107-112 (_NOT_STATIC = 0x100000),
            //      JavaChromeGame/Pawn.java:398,466 (stCollObject.Obstacle.IsInPortalObject() requires non-null Obstacle on TraceObjectsExclude),
            //      JavaChromeEngine/MeshObject.java:1329-1335 (bSG defaults false, OnCreate disables physics)
            constexpr uint32_t kDefaultControlFlags = 0x05343029u;
            const uint32_t effectiveFlags = mapObj.has_control_flags ? mapObj.control_flags : kDefaultControlFlags;
            const bool hasNotStaticFlag = ((effectiveFlags & 0x00100000u) != 0u);
            const bool isStaticMapMeshObj =
                !isMovieActor &&
                !hasNotStaticFlag &&
                !mapObj.has_parent_in_map &&
                mapObj.class_name == "MeshObject" &&
                !mapObj.mesh_name.empty() &&
                !chrome::level::IsEditorOnlyObject(mapObj);
            std::string objErr;
            // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.3 (.map object keeps object_id and createdDuringLoading=true)
            const uint32_t objHandle = CreateJavaObject(mapObj.class_name,
                                                        false,
                                                        modHandle,
                                                        objErr,
                                                        static_cast<int32_t>(mapObj.object_id),
                                                        true);
            if (objHandle == 0) {
                return;
            }
            mod->pendingCreateIds.push_back(objHandle);
            if (isStaticMapMeshObj) {
                if (auto* mo = FindMeshObject(objHandle)) {
                    mo->isStaticMapMesh = true;
                    auto& dmIds = mod->dynamicMeshObjectIds;
                    dmIds.erase(std::remove(dmIds.begin(), dmIds.end(), objHandle), dmIds.end());
                }
            }

            if (auto* obj = FindObject(objHandle)) {
                obj->name = mapObj.instance_name;
            }

            if (auto* co = FindControlObject(objHandle)) {
                if (mapObj.has_control_flags) {
                    // SRC: ChromeEngine2.c:56146-56160 (FUN_10059ad0: 0x000D flags, physicsType, mass, collFlags)
                    co->flags = mapObj.control_flags;
                    co->physicsType = mapObj.control_physics_type;
                    co->mass = mapObj.control_mass;
                    co->collFlags = mapObj.control_coll_flags;
                }
                if (mapObj.has_world_matrix) {
                    const float* m = mapObj.world_matrix;
                    co->worldPos[0] = m[12];
                    co->worldPos[1] = m[13];
                    co->worldPos[2] = m[14];
                    auto extractAxis = [](float x, float y, float z, float outAxis[3], float& outScale) {
                        const float len = std::sqrt(x * x + y * y + z * z);
                        if (len > 1e-6f) {
                            outAxis[0] = x / len;
                            outAxis[1] = y / len;
                            outAxis[2] = z / len;
                            outScale = len;
                        } else {
                            outScale = 1.0f;
                        }
                    };
                    extractAxis(m[0], m[1], m[2], co->basisRight, co->scale[0]);
                    extractAxis(m[4], m[5], m[6], co->basisUp, co->scale[1]);
                    extractAxis(m[8], m[9], m[10], co->basisForward, co->scale[2]);
                    // SRC: ChromeEngine2.c:56113 (FUN_10059ad0 -> FUN_100590d0:55519 loads 0x0004 into local matrix +0x94),
                    //      18388 (FUN_1000ea50 AttachChild(child, 0): 0x0015 children keep parent-local transform)
                    const float* lm = mapObj.has_parent_in_map ? mapObj.local_matrix : mapObj.world_matrix;
                    co->localPos[0] = lm[12];
                    co->localPos[1] = lm[13];
                    co->localPos[2] = lm[14];
                    extractAxis(lm[0], lm[1], lm[2], co->localBasisRight, co->localScale[0]);
                    extractAxis(lm[4], lm[5], lm[6], co->localBasisUp, co->localScale[1]);
                    extractAxis(lm[8], lm[9], lm[10], co->localBasisForward, co->localScale[2]);
                    co->hasLocalBasis = true;
                    // SRC: ChromeEngine2.c:56108-56145 (FUN_10059ad0: 0x0004 sets destDir = normalize(worldMat.col2))
                    co->destDir[0] = co->basisForward[0];
                    co->destDir[1] = co->basisForward[1];
                    co->destDir[2] = co->basisForward[2];
                }
            }

            if (auto* lo = FindLightObject(objHandle)) {
                if (mapObj.light.has_light_chunk) {
                    // SRC: ChromeEngine2.c:59317-59333 (CLightObject::LightType2LightObjectType), 284643-284656
                    lo->color[0] = mapObj.light.color[0];
                    lo->color[1] = mapObj.light.color[1];
                    lo->color[2] = mapObj.light.color[2];
                    lo->minDistance = mapObj.light.min_distance;
                    lo->maxDistance = mapObj.light.max_distance;
                    lo->attenuationAtMax = mapObj.light.attenuation_at_max;
                    lo->dynLightEnabled = mapObj.light.enabled;
                    switch (mapObj.light.light_type) {
                        case 0: lo->lightType = 0; break; // Directional
                        case 1: lo->lightType = 1; break; // Omni
                        case 2: lo->lightType = 2; break; // Omni2
                        case 4: lo->lightType = 3; break; // SpotSpotMap
                        case 5: lo->lightType = 4; break; // SpotSpotMapShadow
                        default: lo->lightType = 1; break;
                    }
                }
            }

            if (auto* mo = FindMeshObject(objHandle)) {
                if (mapObj.has_mesh_object_mode) {
                    // SRC: Original/ChromeEngine2.dll:0x10080049 (CMeshObject::LoadChunk 0x0E -> +0x66C traceCollType),
                    //      ChromeEngine2.c:63347 (FUN_10080a70 SaveChunk 0x0E)
                    mo->traceCollType = static_cast<int32_t>(mapObj.mesh_object_mode);
                }
                if (!mapObj.mesh_name.empty()) {
                    mo->meshPath = mapObj.mesh_name;
                    if (meshObjectMeshNameField_ != nullptr && mo->javaGlobalRef != nullptr) {
                        jstring jmesh = StdStringToJString(env, mapObj.mesh_name);
                        env->SetObjectField(static_cast<jobject>(mo->javaGlobalRef),
                                            static_cast<jfieldID>(meshObjectMeshNameField_),
                                            jmesh);
                        if (jmesh) env->DeleteLocalRef(jmesh);
                    }
                    std::string meshErr;
                    const uint32_t assetId = LoadOrGetCached3da(mapObj.mesh_name, meshErr);
                    if (assetId != 0) {
                        mo->meshAssetId = assetId;
                        if (const auto* mesh = GetCached3da(assetId)) {
                            // SRC: Original/ChromeEngine2.dll:0x1007bf20-0x1007bf30 (CModelObject vtable+0xf0 unconditionally copies CMesh+0x264 -> +0x294 objectSize),
                            //      ChromeEngine2.c:26883-26886 (FUN_100237b0 CMesh+0x264)
                            mo->objectSize = mesh->mesh_size;
                            mo->hiddenElements.assign(mesh->elements.size(), false);
                            mo->elementCollisionEnabled.assign(mesh->elements.size(), true);
                            mo->elementSkins.assign(mesh->elements.size(), std::string());
                            mo->materialCulling.assign(mesh->materials.size(), 0);
                        }
                    }
                    // Auto-load animation sequences (.scr) for animated meshes
                    // SRC: ChromeEngine2.c:61366-61456 (FUN_1007d000), RE-015 / RE-017
                    bool loadedAnim = false;
                    if (!mapObj.movie.anim_script.empty()) {
                        loadedAnim = LoadMeshAnimSeqFile(*mo, mapObj.movie.anim_script);
                        if (!loadedAnim) {
                            const std::filesystem::path meshDir = std::filesystem::path(mapObj.mesh_name).parent_path();
                            loadedAnim = LoadMeshAnimSeqFile(*mo, (meshDir / mapObj.movie.anim_script).string());
                        }
                    }
                    if (!loadedAnim) {
                        std::filesystem::path siblingScr(mapObj.mesh_name);
                        siblingScr.replace_extension(".scr");
                        LoadMeshAnimSeqFile(*mo, siblingScr.string());
                    }
                    // Apply saved .skn skin from .map chunk 0x005F (FUN_10080a70:63339-63368)
                    if (!mapObj.skin_name.empty()) {
                        ApplyMeshSkin(*mo, mapObj.skin_name, false);
                    }
                }
            }
        };

        for (const auto& mapObj : mod->levelMap->objects) {
            instantiateMapObj(mapObj);
        }
        for (const auto& mapObj : mod->levelMap->non_spatial_objects) {
            instantiateMapObj(mapObj);
        }

        // 1a. Instantiate movie-owned virtual objects (chunk 0x167A inside 0x0020, CMovieManager+0x370).
        // Kept outside childObjectIds/controlObjectIds so SaveGame & GetObjectsFromClass stay 1:1 with original.
        // SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940), 225546-225595 (FUN_101ba390 CMovieTrackObject::FindObject)
        for (const auto& mapObj : mod->levelMap->movie_objects) {
            auto mo = std::make_unique<RuntimeMeshObject>();
            const uint32_t vh = handles_.Allocate(mo.get(), RuntimeHandleType::MeshObject);
            if (vh == 0) continue;
            mo->handleId = vh;
            mo->className = mapObj.class_name.empty() ? "MeshObject" : mapObj.class_name;
            mo->name = mapObj.instance_name;
            mo->uniqueId = static_cast<int32_t>(mapObj.object_id);
            mo->ownerModuleHandle = modHandle;
            mo->createdDuringLoading = true;
            mo->activeOnModule = false;
            mo->renderingEnabled = false;
            if (mapObj.has_control_flags) {
                mo->flags = mapObj.control_flags;
                mo->physicsType = mapObj.control_physics_type;
                mo->mass = mapObj.control_mass;
                mo->collFlags = mapObj.control_coll_flags;
            }
            if (mapObj.has_mesh_object_mode) {
                // SRC: Original/ChromeEngine2.dll:0x10080049 (CMeshObject::LoadChunk 0x0E -> +0x66C traceCollType)
                mo->traceCollType = static_cast<int32_t>(mapObj.mesh_object_mode);
            }
            if (mapObj.has_world_matrix) {
                const float* m = mapObj.world_matrix;
                mo->worldPos[0] = m[12];
                mo->worldPos[1] = m[13];
                mo->worldPos[2] = m[14];
                auto extractAxis = [](float x, float y, float z, float outAxis[3], float& outScale) {
                    const float len = std::sqrt(x * x + y * y + z * z);
                    if (len > 1e-6f) {
                        outAxis[0] = x / len;
                        outAxis[1] = y / len;
                        outAxis[2] = z / len;
                        outScale = len;
                    } else {
                        outScale = 1.0f;
                    }
                };
                extractAxis(m[0], m[1], m[2], mo->basisRight, mo->scale[0]);
                extractAxis(m[4], m[5], m[6], mo->basisUp, mo->scale[1]);
                extractAxis(m[8], m[9], m[10], mo->basisForward, mo->scale[2]);
                std::memcpy(mo->localPos, mo->worldPos, sizeof(mo->localPos));
                std::memcpy(mo->localBasisRight, mo->basisRight, sizeof(mo->localBasisRight));
                std::memcpy(mo->localBasisUp, mo->basisUp, sizeof(mo->localBasisUp));
                std::memcpy(mo->localBasisForward, mo->basisForward, sizeof(mo->localBasisForward));
                std::memcpy(mo->localScale, mo->scale, sizeof(mo->localScale));
            }
            if (!mapObj.mesh_name.empty()) {
                mo->meshPath = mapObj.mesh_name;
                std::string meshErr;
                const uint32_t assetId = LoadOrGetCached3da(mapObj.mesh_name, meshErr);
                if (assetId != 0) {
                    mo->meshAssetId = assetId;
                    if (const auto* mesh = GetCached3da(assetId)) {
                        // SRC: Original/ChromeEngine2.dll:0x1007bf20-0x1007bf30 (CModelObject vtable+0xf0 unconditionally copies CMesh+0x264 -> +0x294 objectSize),
                        //      ChromeEngine2.c:26883-26886 (FUN_100237b0 CMesh+0x264)
                        mo->objectSize = mesh->mesh_size;
                        mo->hiddenElements.assign(mesh->elements.size(), false);
                        mo->elementCollisionEnabled.assign(mesh->elements.size(), true);
                        mo->elementSkins.assign(mesh->elements.size(), std::string());
                        mo->materialCulling.assign(mesh->materials.size(), 0);
                    }
                }
            }
            ownedObjects_[vh] = std::move(mo);
            mod->movieVirtualObjectIds.push_back(vh);
            if (mapObj.object_id != 0u &&
                mod->mapObjectIdToHandle.find(static_cast<int32_t>(mapObj.object_id)) == mod->mapObjectIdToHandle.end()) {
                mod->mapObjectIdToHandle[static_cast<int32_t>(mapObj.object_id)] = vh;
            }
        }

        // 1b. Resolve 0x0015 parent -> child hierarchy links so GetChildren() works in OnCreate/OnPostCreate (e.g. Container)
        // SRC: ChromeEngine2.c:56162-56210 (CControlObject::LoadChunk 0x0015), 18375-18402 (FUN_1000ea50 attaches +0x2d4 children)
        auto linkMapChildren = [&](const chrome::level::RuntimeMapObject& mapObj) {
            if (mapObj.child_object_ids.empty()) return;
            auto pit = mod->mapObjectIdToHandle.find(static_cast<int32_t>(mapObj.object_id));
            if (pit == mod->mapObjectIdToHandle.end()) return;
            auto* parentCo = FindControlObject(pit->second);
            if (!parentCo) return;
            for (uint32_t childMapId : mapObj.child_object_ids) {
                auto cit = mod->mapObjectIdToHandle.find(static_cast<int32_t>(childMapId));
                if (cit == mod->mapObjectIdToHandle.end() || cit->second == pit->second) continue;
                auto* childCo = FindControlObject(cit->second);
                if (!childCo) continue;
                childCo->parentHandle = parentCo->handleId;
                if (std::find(parentCo->childHandles.begin(), parentCo->childHandles.end(), childCo->handleId) ==
                    parentCo->childHandles.end()) {
                    parentCo->childHandles.push_back(childCo->handleId);
                }
                // SRC: ChromeEngine2.c:18388 (FUN_1000ea50 calls vtable+0x78(child, 0) = AttachChild(child, keepWorldPos=false)):
                // childCo->localPos/localBasis/localScale already hold raw 0x0004 parent-local transform,
                // and childCo->worldPos/basis/scale already hold composed parent.world * local from LoadLevelMap.
            }
        };
        for (const auto& mapObj : mod->levelMap->objects) {
            linkMapChildren(mapObj);
        }
        for (const auto& mapObj : mod->levelMap->non_spatial_objects) {
            linkMapChildren(mapObj);
        }

        // 2. Deserialize 0x03E9 Java attributes into Module and all instantiated objects + resolve object_id refs
        // SRC: ChromeEngine2.c:79435-80333 (FUN_100a1380, FUN_100a15b0), 18270-18290 (FUN_1000ea50), 81526 (FUN_100a4f10)
        JavaFieldReflectionCache reflCache(env);
        Deserialize03E9Context attrCtx{};
        attrCtx.bridge = this;
        attrCtx.env = env;
        attrCtx.cache = &reflCache;
        attrCtx.modHandle = modHandle;
        attrCtx.modObj = static_cast<jobject>(mod->javaGlobalRef);

        if (!mod->levelMap->raw_root_03e9_payload.empty() && mod->javaGlobalRef != nullptr) {
            if (env->PushLocalFrame(64) == 0) {
                jobject modObj = static_cast<jobject>(mod->javaGlobalRef);
                jclass modCls = env->GetObjectClass(modObj);
                Attr03E9Reader reader{mod->levelMap->raw_root_03e9_payload.data(),
                                      mod->levelMap->raw_root_03e9_payload.size(), 0};
                Deserialize03E9List(reader, modObj, modCls, attrCtx, 0);
                env->PopLocalFrame(nullptr);
            }
        }

        auto deserializeMapObjAttrs = [&](const chrome::level::RuntimeMapObject& mapObj) {
            if (mapObj.raw_03e9_payload.empty()) return;
            auto it = mod->mapObjectIdToHandle.find(static_cast<int32_t>(mapObj.object_id));
            if (it == mod->mapObjectIdToHandle.end()) return;
            auto* obj = FindObject(it->second);
            if (!obj || !obj->javaGlobalRef) return;
            if (env->PushLocalFrame(64) == 0) {
                jobject jObj = static_cast<jobject>(obj->javaGlobalRef);
                jclass jCls = env->GetObjectClass(jObj);
                Attr03E9Reader reader{mapObj.raw_03e9_payload.data(), mapObj.raw_03e9_payload.size(), 0};
                Deserialize03E9List(reader, jObj, jCls, attrCtx, 0);
                env->PopLocalFrame(nullptr);
            }
        };

        for (const auto& mapObj : mod->levelMap->objects) {
            deserializeMapObjAttrs(mapObj);
        }
        for (const auto& mapObj : mod->levelMap->non_spatial_objects) {
            deserializeMapObjAttrs(mapObj);
        }

        ResolvePending03E9Refs(*mod, attrCtx);
    }

    // 3. Populate RuntimeCollisionWorld using RuntimeHandleTable IDs (for JVM objects) and fallback hull octrees
    // Collect & clear any collisionInstanceId assigned to nested 0x03E9 MeshObjects during Step 2 (FUN_100a1380 -> FUN_1007b170)
    // before clearing collisionWorld, then re-register those exact handles after .map objects so indices never alias.
    // SRC: ChromeEngine2.c:18270-18290 (FUN_1000ea50), 18295-18406 (FUN_1000eab0),
    //      60371-60395 (FUN_1007b170 CMeshObject::OnInit), 79493-79496 (FUN_100a1380 nested 0x03E9 OnInit),
    //      275599 (FUN_102083d0), JavaChromeGame/Levels/Triggers/Container.java:37
    std::vector<uint32_t> preRegisteredCollHandles;
    for (uint32_t h : mod->controlObjectIds) {
        if (auto* mo = FindMeshObject(h); mo && mo->collisionInstanceId != 0u) {
            preRegisteredCollHandles.push_back(h);
            mo->collisionInstanceId = 0u;
        }
    }
    for (uint32_t vh : mod->movieVirtualObjectIds) {
        if (auto* mo = FindMeshObject(vh)) {
            mo->collisionInstanceId = 0u;
        }
    }
    mod->collisionWorld.Clear();
    std::unordered_map<uint32_t, uint32_t> assetToCollIdx;
    for (const auto& mapObj : mod->levelMap->objects) {
        if (mapObj.mesh_name.empty()) continue;
        // SRC: ChromeEngine2.c:60484-60510 (FUN_1007b390 CMeshObject::LoadMesh), 26128-26195 (FUN_10022c50 CMesh::Initialize),
        //      14233-14365 (FUN_100093d0 CObjectContainer::Insert):
        // All CMeshObjects with .3da collision register regardless of mesh path (no "interface"/"niebo" path exclusion;
        // e.g. Ladder uses Data\Interface\Drabina.3da, Barrier uses Data\Interface\2Face.3da); non-colliding helpers
        // (SoundEmitter/Flare/Sky) are excluded strictly via EFlags (_COLLISION=0x01 / _BLOCK_TRACE=0x08 / _BLOCK_MOVE=0x20).
        auto handleIt = mod->mapObjectIdToHandle.find(static_cast<int32_t>(mapObj.object_id));
        const uint32_t collObjId = (handleIt != mod->mapObjectIdToHandle.end()) ? handleIt->second : 0u;

        // Respect CControlObject EFlags from 0x000D (_COLLISION=0x01, _BLOCK_TRACE=0x08, _BLOCK_MOVE=0x20; default 0x05343029).
        // Static MeshObjects (collObjId == 0) cannot toggle flags at runtime, so skip if _COLLISION is off or neither move nor trace is blocked.
        // SRC: ChromeEngine2.c:55197 (CControlObject default 0x5343029), 56146-56153 (FUN_10059ad0 0x000D),
        //      19106/19301 (FUN_10009b30 mask 0x09), 99031/211413 (FUN_1000a610 mask 0x21), JavaChromeEngine/Enums/EFlags.java:11,29,41
        constexpr uint32_t kDefaultControlFlags = 0x05343029u;
        const uint32_t objFlags = mapObj.has_control_flags ? mapObj.control_flags : kDefaultControlFlags;
        const bool hasCollision = ((objFlags & 0x0001u) != 0u);
        const bool blocksTrace = ((objFlags & 0x0008u) != 0u);
        const bool blocksMove = ((objFlags & 0x0020u) != 0u);
        // SRC: ChromeEngine2.c:177992, 19300, JavaChromeEngine/Enums/EFlags.java:63 (_FXPARTICLE_COLLISION = 0x2000)
        const bool blocksFxParticle = ((objFlags & 0x2000u) != 0u);
        if (collObjId == 0u && (!hasCollision || (!blocksMove && !blocksTrace))) {
            continue;
        }

        std::string meshErr;
        const uint32_t assetId = LoadOrGetCached3da(mapObj.mesh_name, meshErr);
        if (assetId == 0) continue;
        const auto* mesh = GetCached3da(assetId);
        if (!mesh) continue;

        uint32_t collMeshIdx = 0;
        auto it = assetToCollIdx.find(assetId);
        if (it == assetToCollIdx.end()) {
            chrome::level::Runtime3daCollisionData copyColl;
            if (mesh->has_collision && !mesh->collision.Empty()) {
                copyColl = mesh->collision;
            } else if (collObjId != 0u) {
                // Dynamic interactive objects (e.g. Container with _HULL) may omit prebuilt octree in .3da
                chrome::level::BuildFallbackCollisionOctree(*mesh, copyColl.full_octree);
            }
            if (copyColl.Empty()) continue;
            collMeshIdx = mod->collisionWorld.AddCollisionMesh(std::move(copyColl));
            assetToCollIdx[assetId] = collMeshIdx;
        } else {
            collMeshIdx = it->second;
        }
        if (mod->collisionWorld.AddInstance(collObjId, false, collMeshIdx, mapObj.world_matrix, blocksMove, blocksTrace, blocksFxParticle)) {
            if (collObjId != 0u) {
                if (auto* mo = FindMeshObject(collObjId)) {
                    mo->collisionInstanceId = static_cast<uint32_t>(mod->collisionWorld.instances.size());
                    SyncControlObjectCollision(*mo);
                }
            }
        }
    }

    // Re-register the exact nested 0x03E9 MeshObjects whose meshes were loaded during Step 2 (CMeshObject::OnInit -> LoadMesh)
    // SRC: ChromeEngine2.c:79493-79496 (FUN_100a1380), 60371-60395 (FUN_1007b170), 60484-60530 (FUN_1007b390),
    //      14234-14365 (FUN_100093d0 CObjectContainer::Insert)
    for (uint32_t h : preRegisteredCollHandles) {
        auto* mo = FindMeshObject(h);
        if (!mo || mo->deletedInEngine || mo->meshAssetId == 0u || mo->collisionInstanceId != 0u) {
            continue;
        }
        const auto* mesh = GetCached3da(mo->meshAssetId);
        if (!mesh || !mesh->has_collision || mesh->collision.Empty()) {
            continue;
        }
        uint32_t collMeshIdx = 0;
        auto it = assetToCollIdx.find(mo->meshAssetId);
        if (it == assetToCollIdx.end()) {
            chrome::level::Runtime3daCollisionData copyColl = mesh->collision;
            collMeshIdx = mod->collisionWorld.AddCollisionMesh(std::move(copyColl));
            assetToCollIdx[mo->meshAssetId] = collMeshIdx;
        } else {
            collMeshIdx = it->second;
        }
        const float sx = (mo->scale[0] != 0.0f) ? mo->scale[0] : 1.0f;
        const float sy = (mo->scale[1] != 0.0f) ? mo->scale[1] : 1.0f;
        const float sz = (mo->scale[2] != 0.0f) ? mo->scale[2] : 1.0f;
        const float worldMat[16] = {
            mo->basisRight[0] * sx,   mo->basisRight[1] * sx,   mo->basisRight[2] * sx,   0.0f,
            mo->basisUp[0] * sy,      mo->basisUp[1] * sy,      mo->basisUp[2] * sy,      0.0f,
            mo->basisForward[0] * sz, mo->basisForward[1] * sz, mo->basisForward[2] * sz, 0.0f,
            mo->worldPos[0],          mo->worldPos[1],          mo->worldPos[2],          1.0f
        };
        // SRC: ChromeEngine2.c:19106, 19300-19301, 99031, 177992; JavaChromeEngine/Enums/EFlags.java:29,41,63
        const bool blocksMove = (mo->flags & 0x0020u) != 0u;
        const bool blocksTrace = (mo->flags & 0x0008u) != 0u;
        const bool blocksFxParticle = (mo->flags & 0x2000u) != 0u;
        if (mod->collisionWorld.AddInstance(mo->handleId, false, collMeshIdx, worldMat, blocksMove, blocksTrace, blocksFxParticle)) {
            mo->collisionInstanceId = static_cast<uint32_t>(mod->collisionWorld.instances.size());
            SyncControlObjectCollision(*mo);
        }
    }

    // Also index 3D trees from 0x0008->0x000C into collisionWorld (object_id = 0, is_tree = true)
    // SRC: ChromeEngine2.c:49315-49405 (CTrees::LoadChunk), 45256 (FUN_10044700: kind==2 grass, kind!=2 .3da), RE-010
    for (const auto& treeInst : mod->levelMap->trees) {
        if (treeInst.tree_type_index >= mod->levelMap->tree_types.size()) continue;
        const auto& tt = mod->levelMap->tree_types[treeInst.tree_type_index];
        if (tt.kind == 2 || tt.path.empty()) continue;
        std::string meshErr;
        const uint32_t assetId = LoadOrGetCached3da(tt.path, meshErr);
        if (assetId == 0) continue;
        const auto* mesh = GetCached3da(assetId);
        if (!mesh || !mesh->has_collision || mesh->collision.Empty()) continue;
        uint32_t collMeshIdx = 0;
        auto it = assetToCollIdx.find(assetId);
        if (it == assetToCollIdx.end()) {
            chrome::level::Runtime3daCollisionData copyColl = mesh->collision;
            collMeshIdx = mod->collisionWorld.AddCollisionMesh(std::move(copyColl));
            assetToCollIdx[assetId] = collMeshIdx;
        } else {
            collMeshIdx = it->second;
        }
        // SRC: ChromeEngine2.c:47325 (FUN_10048000), 47407 (FUN_100481f0), 46839-46844 (CTrees::Trace), 49511 (FUN_1004bc50)
        // Tree instance flags (+0x68) bit 0 disables movement/physics collision (e.g. bushes), while trace still tests them.
        const bool blocksMove = (treeInst.flags & 1u) == 0u;
        mod->collisionWorld.AddInstance(0u, true, collMeshIdx, treeInst.world_matrix, blocksMove, true);
    }

    if (!mod->collisionWorld.Empty()) {
        mod->collisionWorld.BuildSpatialGrid(1000.0f);
    }

    // RE-032: Populate CGrass instances from chunk 0x0008/0x0011, CWater from chunk 0x0019, bind environment callbacks,
    // and auto-register breakable glass elements on all .map MeshObjects (surfaceType == 4 SRF_GLASS)
    // SRC: ChromeEngine2.c:18725-18729 (chunk 0x19 CWater), 37690-37758 (FUN_10037390),
    //      45240-45283 (FUN_10044700), 60428-60501 (FUN_1007b2a0 called from CMeshObject::LoadMesh FUN_1007b390)
    mod->grassSystem.LoadFromLevelMap(*mod->levelMap, ResolveGamePath("Data"));
    if (mod->levelMap->water.present) {
        mod->waterLevel = mod->levelMap->water.pos[1];
        mod->waterSystem.LoadFromLevelMap(mod->levelMap->water, ResolveGamePath("Data"));
    }
    SetupModuleEnvCallbacks(*mod);
    for (uint32_t h : mod->controlObjectIds) {
        if (auto* mo = FindMeshObject(h); mo && mo->meshAssetId != 0) {
            RegisterMeshBrokenGlass(*mo);
        }
    }

    // RE-033: Build visibility portal hierarchy (0x003A/0x1644/0x1645) and load PathMap (.pfm / PathMap.ini)
    // SRC: ChromeEngine2.c:18425-18500 (CLevel::LinkPortalHierarchy), 122517-122588 (CPathFinder::ReadFromFile)
    mod->portalSystem.BuildFromLevelMap(*mod->levelMap, &mod->mapObjectIdToHandle);
    for (const auto& kv : mod->portalSystem.Sectors()) {
        if (!kv.second.isOuterSector && kv.second.groupHandleId != 0u) {
            if (auto* grp = FindGroupObject(kv.second.groupHandleId)) {
                grp->isPortal = true;
                grp->flags |= chrome::nav::RuntimePortalSystem::kFlagPortalObject;
            }
        }
    }
    if (!mod->levelMap->pfm_path.empty()) {
        std::string pfmErr;
        mod->pathMap.LoadFromFile(ResolveGamePath(mod->levelMap->pfm_path), pfmErr);
    }
    {
        const auto iniPath = ResolveGamePath("Data/PathMap.ini");
        if (std::filesystem::exists(iniPath)) {
            std::string iniErr;
            mod->pathMap.LoadPathMapIni(iniPath, iniErr);
        }
    }

    // Reset module level timer before OnCreate sequence (SRC: ChromeEngine2.c:239780, FUN_10007ee0)
    ResetLevelTimer(mod->timer);

    // Phase 1: 4-stage OnCreate / OnPostCreate sequence (x86: FUN_1000f420)
    // SRC: ChromeEngine2.c:18567-18640 (FUN_1000f420)
    loadingProgress_.phase = 1;
    loadingProgress_.totalObjects = static_cast<float>(objCount + 1);
    loadingProgress_.onCreateCount = 0;

    if (config_.invokeLevelLifecycleCallbacks) {
        // SRC: ChromeEngine2.c:239779-239782 (CGame+0x790 isLoadingModule cleared to 0 BEFORE FUN_1000f420,
        //      so objects created inside OnCreate/OnPostCreate run their own OnCreate immediately, while
        //      CGame+0x688 loadingModuleHandle remains set during FUN_1000f420)
        SetLoadingModuleContext(false, modHandle);
        RunModuleCreateSequence(*mod, callerHandle, readWeight);
        SetLoadingModuleContext(false, 0);
    }

    // Suppress multi-second dt jump on first Simulate() after LoadModule (SRC: ChromeEngine2.c:239800, CGame+0x680)
    gameState_.resetTimerOnNextTick = true;

    InvokeOnLoadingProgress(callerHandle, 1.0f);

    if (callbacks_.onModuleLoaded) {
        callbacks_.onModuleLoaded(*mod);
    }

    return modHandle;
}

bool RuntimeJniBridge::ActivateModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:17180-17205 (FUN_1000d340: FUN_10007e50 CLevelTimer::Tick BEFORE handler 5 OnActivate),
    //      ChromeEngine2.c:238590 (CGame+0x5c4..0x5c8 multiple active modules, RE-025)
    RuntimeModule* mod = FindModule(moduleHandle);
    if (mod == nullptr) {
        return false;
    }
    mod->active = true;
    auto& activeList = gameState_.activeModuleHandles;
    if (std::find(activeList.begin(), activeList.end(), moduleHandle) == activeList.end()) {
        activeList.push_back(moduleHandle);
    }
    // SRC: ChromeEngine2.c:17188 (FUN_1000d340 calls FUN_10007e50(mod+0xfe8) before OnActivate so
    //      a stopped level timer syncs lastGameTimeSec to current gameTime before ChromeModuleSingle.OnActivate calls TimerStart)
    TickLevelTimer(mod->timer);
    InvokeHandler(moduleHandle, "OnActivate");
    if (auto* modRef = FindModule(moduleHandle); modRef && !modRef->deletedInEngine) {
        const auto coIds = modRef->controlObjectIds;
        const auto chIds = modRef->childObjectIds;
        for (uint32_t h : coIds) {
            if (auto* o = FindObject(h); o && !o->deletedInEngine) InvokeHandler(h, "OnActivate");
        }
        for (uint32_t h : chIds) {
            if (auto* o = FindObject(h); o && !o->deletedInEngine) InvokeHandler(h, "OnActivate");
        }
    }
    if (callbacks_.onModuleActiveChanged) {
        callbacks_.onModuleActiveChanged(moduleHandle, true);
    }
    return true;
}

bool RuntimeJniBridge::DeactivateModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:17207-17228 (FUN_1000d3a0: broadcast handler 6 OnDeactivate to module objects),
    //      ChromeEngine2.c:238590 (CGame+0x5c4..0x5c8, RE-025)
    RuntimeModule* mod = FindModule(moduleHandle);
    if (mod == nullptr) {
        return false;
    }
    mod->active = false;
    auto& activeList = gameState_.activeModuleHandles;
    activeList.erase(std::remove(activeList.begin(), activeList.end(), moduleHandle), activeList.end());
    InvokeHandler(moduleHandle, "OnDeactivate");
    if (auto* modRef = FindModule(moduleHandle); modRef && !modRef->deletedInEngine) {
        const auto coIds = modRef->controlObjectIds;
        const auto chIds = modRef->childObjectIds;
        for (uint32_t h : coIds) {
            if (auto* o = FindObject(h); o && !o->deletedInEngine) InvokeHandler(h, "OnDeactivate");
        }
        for (uint32_t h : chIds) {
            if (auto* o = FindObject(h); o && !o->deletedInEngine) InvokeHandler(h, "OnDeactivate");
        }
    }
    if (callbacks_.onModuleActiveChanged) {
        callbacks_.onModuleActiveChanged(moduleHandle, false);
    }
    return true;
}

void RuntimeJniBridge::InvokeOnLoadingProgress(uint32_t callerHandle, float progress) {
    // SRC: ChromeEngine2.c:242603-242628 (FUN_101d4660: CLoadingProgress throttles OnLoadingProgress
    //      to > 0.01 delta or 0.0f, avoiding ~1000 redundant ForceRender swapchain presents on Level00)
    const float clamped = std::clamp(progress, 0.0f, 1.0f);
    const bool isStart = (clamped == 0.0f && loadingProgress_.lastProgress < 0.0f);
    const bool isEnd = (clamped >= 1.0f && loadingProgress_.lastProgress < 1.0f);
    const bool deltaExceeded = (clamped - loadingProgress_.lastProgress) > 0.01f;
    if (!isStart && !isEnd && !deltaExceeded) {
        return;
    }

    loadingProgress_.lastProgress = clamped;
    loadingProgressHistory_.push_back(clamped);

    if (env_ == nullptr || callerHandle == 0) {
        return;
    }
    void* callerRef = GetJavaObjectRef(callerHandle);
    if (callerRef == nullptr) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(callerRef);
    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        return;
    }
    jmethodID mid = env->GetMethodID(cls, "OnLoadingProgress", "(F)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return;
    }
    if (mid != nullptr) {
        env->CallVoidMethod(obj, mid, static_cast<jfloat>(clamped));
        if (env->ExceptionCheck() == JNI_TRUE) {
            RecordException("OnLoadingProgress(F)V");
        }
    }
}

void RuntimeJniBridge::ClearDeferredCallsForModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:243692, Module.java:1203 (DisableAllCallMethods, RE-025)
    auto* mod = FindModule(moduleHandle);
    if (!mod) return;
    for (auto& entry : mod->timeHandlers) {
        entry.targetHandle = 0;
    }
    mod->disabledTimeHandlers.clear();
}

} // namespace chrome::jvm
