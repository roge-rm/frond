#include <jni.h>

#include <fstream>

#include "device_profile5.h"

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_HandspringRom_identify(
    JNIEnv* env, jclass, jstring path) {
    const char* bytes = env->GetStringUTFChars(path, nullptr);
    if (!bytes) return nullptr;
    std::ifstream file(bytes, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, bytes);
    if (!file) return nullptr;
    const auto length = file.tellg();
    if (length < 0) return nullptr;
    const auto info = deviceProfileInspect68kRom5(length, [&](uint64_t offset, void* to, size_t count) {
        file.seekg(offset);
        return bool(file.read(static_cast<char*>(to), count));
    });
    if (info.visorPlatinumRom) return env->NewStringUTF("visor-3.52");
    return info.profile ? env->NewStringUTF(info.profile->name) : nullptr;
}
