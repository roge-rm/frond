#include <jni.h>

#include <algorithm>
#include <fstream>
#include <vector>

#include "rx5915_image.h"

namespace {
using rx5915Image::Status;

// With whole off, a file whose headers fit counts as accepted.
Status inspect(JNIEnv* env, jstring path, bool whole, rx5915Image::Info& info) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return Status::unrelated;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const std::streamoff size = input.tellg();
    if (size < 512 || size > std::streamoff(rx5915Image::maxInputBytes)) return Status::unrelated;
    std::vector<uint8_t> bytes(std::min<size_t>(size_t(size), rx5915Image::headBytes));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) ||
        !rx5915Image::IsCandidate(bytes.data(), bytes.size(), uint64_t(size))) return Status::unrelated;
    if (!whole) return Status::accepted;
    bytes.resize(size_t(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return Status::unrelated;
    return rx5915Image::Inspect(bytes.data(), bytes.size(), &info);
}
}  // namespace

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_Rx5915FirmwareNative_accepted(
    JNIEnv* env, jclass, jstring path, jboolean whole) {
    rx5915Image::Info info;
    return inspect(env, path, whole, info) == Status::accepted;
}

// The message for an rx5915 file that isn't started, or null. chosen and automatic say what the picker holds.
extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_Rx5915FirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path, jboolean chosen, jboolean automatic) {
    rx5915Image::Info info;
    const auto status = inspect(env, path, true, info);
    if (status == Status::accepted ? chosen || automatic : !chosen && !(status == Status::userStore && automatic))
        return nullptr;
    return env->NewStringUTF(rx5915Image::Message(status, info).c_str());
}
