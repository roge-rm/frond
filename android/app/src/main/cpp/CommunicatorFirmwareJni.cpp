#include <fstream>
#include <jni.h>

#include "NokiaGeosMmcImage.h"
#include "communicator_image.h"
#include "device_profile5.h"

namespace {
communicatorImage::Detection inspect(JNIEnv* env, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return {};
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    if (size != std::streamoff(communicatorImage::osFlashBytes) &&
        size != 4030464 && size != 984120 && size != 65608)
        return {};
    communicatorImage::Bytes bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return communicatorImage::inspect(bytes.data(), bytes.size());
}

bool supported(DeviceType5 device) {
    const auto* profile = deviceProfile5(device);
    return profile && profile->cohort == DeviceCohort5::communicatorFlash && profile->frontend.available;
}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_CommunicatorFirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path, jboolean required) {
    const auto result = inspect(env, path);
    using communicatorImage::Status;
    if (result.status == Status::unrelated && !required) return nullptr;
    if (result.status == Status::accepted)
        return supported(result.device) ? nullptr : env->NewStringUTF("This Nokia Communicator is unavailable.");
    return env->NewStringUTF(communicatorImage::error(result.status));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_CommunicatorFirmwareNative_deviceId(
    JNIEnv* env, jclass, jstring path) {
    const auto result = inspect(env, path);
    if (result.status != communicatorImage::Status::accepted || !supported(result.device)) return nullptr;
    return env->NewStringUTF(deviceName5(result.device));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_CommunicatorFirmwareNative_mmcImageFits(
    JNIEnv*, jclass, jlong bytes) {
    return bytes >= 0 && frondNokiaGeosMmcImage::fits(bytes);
}
