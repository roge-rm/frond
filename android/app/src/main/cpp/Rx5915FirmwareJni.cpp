#include <jni.h>

#include <algorithm>
#include <fstream>
#include <vector>

#include "rx5915_image.h"

// The message for an rx5915 file, or null for anything else. chosen and automatic say what the picker holds.
extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_Rx5915FirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path, jboolean chosen, jboolean automatic) {
    using rx5915Image::Status;
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return nullptr;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const std::streamoff size = input.tellg();
    auto status = Status::unrelated;
    rx5915Image::Info info;
    if (size >= 512 && size <= std::streamoff(rx5915Image::maxInputBytes)) {
        std::vector<uint8_t> bytes(std::min<size_t>(size_t(size), rx5915Image::headBytes));
        if (input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) &&
            rx5915Image::IsCandidate(bytes.data(), bytes.size(), uint64_t(size))) {
            bytes.resize(size_t(size));
            if (input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
                status = rx5915Image::Inspect(bytes.data(), bytes.size(), &info);
        }
    }
    if (!chosen && status != Status::accepted && !(status == Status::userStore && automatic)) return nullptr;
    return env->NewStringUTF(rx5915Image::Message(status, info).c_str());
}
