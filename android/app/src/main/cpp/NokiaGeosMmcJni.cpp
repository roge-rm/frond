#include <functional>
#include <jni.h>
#include <optional>
#include <string>

std::string frondChangeNokiaMmc(const std::string& folder, const std::string& image,
                              const std::optional<std::string>& keep,
                              const std::function<bool(const std::string&)>& exportOld);

namespace {

std::string stringFromJava(JNIEnv* env, jstring value) {
    if (!value) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return {};
    const std::string text(chars);
    env->ReleaseStringUTFChars(value, chars);
    return text;
}

}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_NokiaGeosMmcNative_change(
    JNIEnv* env, jclass, jstring folder, jstring image, jstring keep, jobject exporter) {
    const auto machine = stringFromJava(env, folder);
    const auto source = stringFromJava(env, image);
    const auto backup = stringFromJava(env, keep);
    if (env->ExceptionCheck()) return nullptr;
    jmethodID copy = nullptr;
    if (exporter) {
        const auto type = env->GetObjectClass(exporter);
        if (!type) return nullptr;
        copy = env->GetMethodID(type, "copy", "(Ljava/lang/String;)Z");
        env->DeleteLocalRef(type);
        if (!copy) return nullptr;
    }
    const auto error = frondChangeNokiaMmc(machine, source, keep ? std::optional(backup) : std::nullopt,
        [&](const std::string& path) {
            if (!copy) return false;
            const auto from = env->NewStringUTF(path.c_str());
            if (!from) return false;
            const auto ok = env->CallBooleanMethod(exporter, copy, from);
            env->DeleteLocalRef(from);
            return !env->ExceptionCheck() && ok == JNI_TRUE;
        });
    return env->ExceptionCheck() || error.empty() ? nullptr : env->NewStringUTF(error.c_str());
}
