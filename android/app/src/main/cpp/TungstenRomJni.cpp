#include <jni.h>

#include "tungsten_import.h"

namespace {
std::string FilePath(JNIEnv* env, jstring value) {
    const char* bytes = env->GetStringUTFChars(value, nullptr);
    if (!bytes) return {};
    std::string path(bytes);
    env->ReleaseStringUTFChars(value, bytes);
    return path;
}
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_TungstenRom_identify(
    JNIEnv* env, jclass, jstring file) {
    return static_cast<jint>(tungstenFirmware::IdentifySplitRom(FilePath(env, file)));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_TungstenRom_convert(
    JNIEnv* env, jclass, jstring input, jstring output) {
    const auto result = tungstenFirmware::ImportSplitRom(FilePath(env, input), FilePath(env, output));
    return env->NewStringUTF(result.c_str());
}
