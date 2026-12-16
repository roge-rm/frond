#include <fstream>
#include <jni.h>

#include "x51v_image.h"

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_X51vFirmwareNative_imageStatus(
    JNIEnv* env, jclass, jstring path) {
    constexpr auto unrelated = static_cast<jint>(x51vImage::Status::unrelated);
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return unrelated;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    if (size < 4 || size > std::streamoff(x51vImage::maxInputBytes)) return unrelated;

    uint8_t header[4];
    if (!input.seekg(0).read(reinterpret_cast<char*>(header), sizeof(header)) ||
        !x51vImage::IsCandidate(header, size_t(size))) return unrelated;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return unrelated;

    return static_cast<jint>(x51vImage::Inspect(bytes.data(), bytes.size()));
}
