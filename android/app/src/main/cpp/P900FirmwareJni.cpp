#include <jni.h>

#include <fstream>
#include <string>

#include "p900_image.h"
#include "nokia_e90_image.h"
#include "nokia_s80_image.h"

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

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_detectNokia(
    JNIEnv* env, jclass, jstring path) {
    std::ifstream input(stringArg(env, path), std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (!input || size <= 0) return nullptr;
    input.seekg(0);
    const auto kind = input.peek();
    if (kind != 0xa2 && kind != 0xb2) return nullptr;
    const auto limit = kind == 0xb2 ? nokiaE90Image::maxFlashFileBytes : nokiaS80Image::maxFlashFileBytes;
    if (size > std::streamoff(limit)) return nullptr;
    std::string bytes(size_t(size), '\0');
    if (!input.read(bytes.data(), size)) return nullptr;
    if (kind == 0xb2)
        return nokiaE90Image::LooksLikePart(bytes) ? env->NewStringUTF("nokia-e90") : nullptr;
    switch (nokiaS80Image::DetectCore(bytes)) {
        case nokiaS80Image::Model::nokia9300: return env->NewStringUTF("nokia-9300");
        case nokiaS80Image::Model::nokia9500: return env->NewStringUTF("nokia-9500");
        case nokiaS80Image::Model::nokia9300i: return env->NewStringUTF("nokia-9300i");
        default: return nullptr;
    }
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_validate(
    JNIEnv* env, jclass, jstring id, jstring folder, jboolean any) {
    const auto device = stringArg(env, id);
    using Model = nokiaS80Image::Model;
    const auto model = device == "nokia-9500" ? Model::nokia9500
                     : device == "nokia-9300i" ? Model::nokia9300i
                     : device == "nokia-9300" ? Model::nokia9300 : Model::unknown;
    const auto limit = device == "nokia-e90" ? nokiaE90Image::maxFlashFileBytes
                     : model != Model::unknown ? nokiaS80Image::maxFlashFileBytes : p900Image::norBytes;
    const auto directory = std::filesystem::path(stringArg(env, folder));
    const char* names[]{"core.bin", "language.bin", "c-drive.bin"};
    std::string images[3];
    for (int i = 0; i < 3; ++i) {
        std::ifstream input(directory / names[i], std::ios::binary | std::ios::ate);
        if (!input) continue;
        const auto size = input.tellg();
        if (size <= 0 || size > std::streamoff(limit))
            return env->NewStringUTF("Couldn't read the firmware image.");
        images[i].resize(size_t(size));
        input.seekg(0);
        if (!input.read(images[i].data(), size))
            return env->NewStringUTF("Couldn't read the firmware image.");
    }
    if (device == "nokia-e90") {
        try {
            nokiaE90Image::Firmware firmware;
            const auto status = nokiaE90Image::Import(images[0], images[1], images[2], firmware);
            if (status != nokiaE90Image::Status::accepted) return env->NewStringUTF(nokiaE90Image::Error(status));
        } catch (const std::bad_alloc&) {
            return env->NewStringUTF("There isn't enough memory to check the Nokia E90 firmware.");
        }
        // Put the private copies in launch order before publishing the set.
        const auto order = nokiaE90Image::Order(images[0], images[1], images[2]);
        std::error_code ec;
        for (unsigned i = 0; i < 3; ++i) {
            if (order[i] == i) continue;
            std::filesystem::rename(directory / names[order[i]], directory / std::to_string(i), ec);
            if (ec) return env->NewStringUTF("Couldn't save the firmware set.");
        }
        for (unsigned i = 0; i < 3; ++i) {
            if (order[i] == i) continue;
            std::filesystem::rename(directory / std::to_string(i), directory / names[i], ec);
            if (ec) return env->NewStringUTF("Couldn't save the firmware set.");
        }
        return nullptr;
    }
    if (model != Model::unknown) {
        nokiaS80Image::Firmware firmware;
        const auto status = nokiaS80Image::Import(images[0], images[1], images[2], model, firmware);
        return status == nokiaS80Image::Status::accepted ? nullptr : env->NewStringUTF(nokiaS80Image::Error(status));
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
