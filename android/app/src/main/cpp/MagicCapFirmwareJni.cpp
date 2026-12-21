#include <fstream>
#include <jni.h>
#include <vector>

#include "device_profile5.h"
#include "magiccap_image.h"

namespace {
magiccapImage::Result InspectFile(JNIEnv* env, jstring path) {
    constexpr magiccapImage::Result unrelated{magiccapImage::Status::unrelated};
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return unrelated;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    if (size < std::streamoff(magiccapImage::headerBytes) ||
        size > std::streamoff(magiccapImage::maxInputBytes))
        return unrelated;

    uint8_t header[magiccapImage::headerBytes];
    if (!input.seekg(0).read(reinterpret_cast<char*>(header), sizeof(header)) ||
        !magiccapImage::IsCandidate(header, size_t(size))) return unrelated;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return unrelated;

    return magiccapImage::Inspect(bytes.data(), bytes.size());
}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_MagicCapFirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path, jboolean allowOtherFirmware) {
    const auto result = InspectFile(env, path);
    using magiccapImage::Status;
    if (result.status == Status::unrelated || result.status == Status::accepted ||
        (result.status == Status::otherFirmware && allowOtherFirmware)) return nullptr;
    return env->NewStringUTF(magiccapImage::Error(result.status));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_MagicCapFirmwareNative_deviceId(
    JNIEnv* env, jclass, jstring path) {
    const auto result = InspectFile(env, path);
    using magiccapImage::Status;
    if (result.status != Status::accepted && result.status != Status::otherFirmware) return nullptr;
    return env->NewStringUTF(deviceName5(result.device));
}
