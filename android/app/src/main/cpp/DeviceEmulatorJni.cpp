#include <jni.h>

#include <fstream>
#include <string>
#include <vector>

#include "device_emulator_firmware.h"

namespace {
std::string string(JNIEnv* env, jstring input) {
    if (!input) return {};
    const char* value = env->GetStringUTFChars(input, nullptr);
    if (!value) return {};
    std::string result(value);
    env->ReleaseStringUTFChars(input, value);
    return result;
}

jstring describe(JNIEnv* env, const deviceEmulator::ImageProfile* image) {
    if (!image) return nullptr;
    const auto result = std::string(image->id) + '\t' + deviceEmulator::ImageLabel(*image) +
                        '\t' + (deviceEmulator::HasCellular(*image) ? "1" : "0") +
                        '\t' + (deviceEmulator::HasStorageSetting(*image) ? "1" : "0") +
                        '\t' + std::to_string(image->ramMib) +
                        '\t' + std::to_string(deviceEmulator::StorageReserveMib(*image)) +
                        '\t' + (image->os == deviceEmulator::Os::custom ? "1" : "0") +
                        '\t' + (image->edition != deviceEmulator::Edition::standard ? "1" : "0");
    return env->NewStringUTF(result.c_str());
}
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rm_frond_DeviceEmulator_identifyNative(JNIEnv* env, jobject, jstring input, jboolean other) {
    std::ifstream file(string(env, input), std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 7 || size > std::streamoff(deviceEmulator::maxImageSize)) return nullptr;
    uint8_t prefix[7];
    if (!file.seekg(0) || !file.read(reinterpret_cast<char*>(prefix), sizeof prefix) ||
        !deviceEmulator::IsImageCandidate(prefix, sizeof prefix, size_t(size))) return nullptr;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!file.seekg(0) || !file.read(reinterpret_cast<char*>(bytes.data()), size)) return nullptr;
    std::string why;
    if (const auto* image = deviceEmulator::Identify(bytes.data(), bytes.size(), why)) return describe(env, image);
    // With other on, an image built for the Device Emulator board that has no profile (FirmwareStore.h mdeOtherImage).
    if (!other || !deviceEmulator::IsCustomImage(bytes.data(), bytes.size(), why)) return nullptr;
    const auto id = deviceEmulator::OtherImageId(bytes.data(), bytes.size());
    const auto result = id + '\t' + deviceEmulator::CustomImageName(bytes.data(), bytes.size()) + " (other image " + id.substr(6, 8) +
                        ")\t0\t" + (deviceEmulator::HasStorageVariable(bytes.data(), bytes.size()) ? "1" : "0") + '\t' +
                        std::to_string(deviceEmulator::customRamMib) + "\t64\t1\t1";
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rm_frond_DeviceEmulator_lookupNative(JNIEnv* env, jobject, jstring id) {
    return describe(env, deviceEmulator::FindImage(string(env, id)));
}

// An other-<hash> id whose image has a profile now; the record carries the profile's id.
extern "C" JNIEXPORT jstring JNICALL
Java_com_rm_frond_DeviceEmulator_lookupOtherNative(JNIEnv* env, jobject, jstring id) {
    return describe(env, deviceEmulator::FindImageByOtherId(string(env, id)));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rm_frond_DeviceEmulator_lookupHashNative(JNIEnv* env, jobject, jstring sha256) {
    return describe(env, deviceEmulator::FindImageByHash(string(env, sha256)));
}
