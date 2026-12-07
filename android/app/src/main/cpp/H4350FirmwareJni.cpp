#include <fstream>
#include <jni.h>

#include "h4350_firmware.h"

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_H4350FirmwareNative_imageError(
    JNIEnv* env, jclass, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return nullptr;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    if (!input) return env->NewStringUTF("Choose a readable DiskOnChip image.");

    H4350Doc::ImageLayout layout;
    const auto* error = H4350Doc::InspectLayout(input.tellg(), [&](unsigned page, auto& data) {
        input.seekg(std::streamoff(page) * H4350Doc::pageBytes);
        return bool(input.read(reinterpret_cast<char*>(data.data()), data.size()));
    }, layout);
    return env->NewStringUTF(error ? error : "");
}
