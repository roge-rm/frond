#include <algorithm>
#include <fstream>
#include <jni.h>

#include "x51v_image.h"

static size_t probe(JNIEnv* env, jstring path, std::ifstream& input) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return 0;
    input.open(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    if (size < 4 || size > std::streamoff(x51vImage::maxInputBytes)) return 0;

    uint8_t header[x51vImage::probeBytes];
    const auto available = std::min(sizeof(header), size_t(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(header), available) ||
        !x51vImage::IsCandidate(header, available, size_t(size))) return 0;
    return size_t(size);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_X51vFirmwareNative_isCandidate(
    JNIEnv* env, jclass, jstring path) {
    std::ifstream input;
    return probe(env, path, input) != 0;
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_X51vFirmwareNative_imageStatus(
    JNIEnv* env, jclass, jstring path) {
    constexpr auto unrelated = static_cast<jint>(x51vImage::Status::unrelated);
    std::ifstream input;
    const auto size = probe(env, path, input);
    if (!size) return unrelated;
    std::vector<uint8_t> bytes(size);
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return unrelated;

    return static_cast<jint>(x51vImage::Inspect(bytes.data(), bytes.size()));
}
