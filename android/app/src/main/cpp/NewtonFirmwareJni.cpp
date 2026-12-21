#include <fstream>
#include <jni.h>

#include "newton_image.h"
#include "device_profile5.h"

namespace {
newtonImage::Result inspect(JNIEnv* env, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return {};
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    if (size < 4 || size > std::streamoff(newtonImage::maxInputBytes)) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return newtonImage::Inspect(bytes.data(), bytes.size());
}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_NewtonFirmwareNative_imageError(
    JNIEnv* env, jclass, jstring path, jboolean chosen, jboolean allowOther) {
    const auto result = inspect(env, path);
    if (result.bootable(allowOther) ||
        (!chosen && result.status == newtonImage::Status::unrelated)) return nullptr;
    return env->NewStringUTF(newtonImage::Error(result.status));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_NewtonFirmwareNative_imageDevice(
    JNIEnv* env, jclass, jstring path) {
    const auto result = inspect(env, path);
    if (!result.bootable(true)) return nullptr;
    return env->NewStringUTF(deviceName5(result.device));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_NewtonFirmwareNative_imageOther(
    JNIEnv* env, jclass, jstring path) {
    return inspect(env, path).otherFirmware();
}
