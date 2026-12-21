#include <jni.h>

#include <fstream>
#include <string>

#include "p900_image.h"

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path, jboolean staged, jboolean ritaChosen) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return nullptr;
    const auto* message = p900Image::StagedImportError(name, staged, ritaChosen);
    env->ReleaseStringUTFChars(path, name);
    return message ? env->NewStringUTF(message) : nullptr;
}

namespace {
std::string stringArg(JNIEnv* env, jstring value) {
    const auto* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return {};
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_detect(
    JNIEnv* env, jclass, jstring path) {
    switch (p900Image::DetectCore(stringArg(env, path))) {
        case p900Image::Model::p800: return env->NewStringUTF("sonyericsson-p800");
        case p900Image::Model::p900: return env->NewStringUTF("sonyericsson-p900");
        case p900Image::Model::p910: return env->NewStringUTF("sonyericsson-p910");
        default: return nullptr;
    }
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_validate(
    JNIEnv* env, jclass, jstring id, jstring folder, jboolean any) {
    const auto device = stringArg(env, id);
    const auto directory = std::filesystem::path(stringArg(env, folder));
    const char* names[]{"core.bin", "language.bin", "c-drive.bin"};
    std::string images[3];
    for (int i = 0; i < 3; ++i) {
        std::ifstream input(directory / names[i], std::ios::binary | std::ios::ate);
        if (!input) continue;
        const auto size = input.tellg();
        if (size <= 0 || size > std::streamoff(p900Image::norBytes))
            return env->NewStringUTF("Couldn't read the firmware image.");
        images[i].resize(size_t(size));
        input.seekg(0);
        if (!input.read(images[i].data(), size))
            return env->NewStringUTF("Couldn't read the firmware image.");
    }
    const bool p800 = device == "sonyericsson-p800";
    const bool p910 = device == "sonyericsson-p910";
    p900Image::Firmware firmware;
    using p900Image::Status;
    const auto status = p800 ? p900Image::ImportP800(images[0], images[1], images[2], firmware)
                      : p910 ? p900Image::ImportP910(images[0], images[1], images[2], firmware)
                             : p900Image::Import(images[0], images[1], images[2], any, firmware);
    if (status != Status::accepted) {
        if (status == Status::unrelated || status == Status::wrongModel ||
            status == Status::invalidCore || status == Status::accessoryFirmware)
            if (const auto* message = p900Image::StagedImportError(directory / names[0], false))
                return env->NewStringUTF(message);
        return env->NewStringUTF(p800 ? p900Image::ErrorP800(status)
                                : p910 ? p900Image::ErrorP910(status) : p900Image::Error(status));
    }
    if (!p800 && !p910 && p900Image::InspectCore(images[0]) == Status::otherFirmware) {
        std::ofstream marker(directory / "any-firmware");
        if (!marker) return env->NewStringUTF("Couldn't save the firmware set.");
    }
    return nullptr;
}
