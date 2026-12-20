#include <algorithm>
#include <array>
#include <fstream>
#include <jni.h>

#include "jornada720_image.h"
#include "jornada820_image.h"

namespace {

// Matches JornadaFirmwareNative.Status.
enum class Status : jint {
    unrelated, invalid720, wrongSize720, jornada680, other720, accepted720,
    invalid820, wrongSize820, accepted820, zip820
};

Status inspect(std::ifstream& input) {
    const auto length = input.tellg();
    if (length < 4 || length > std::streamoff(jornada720Image::maxInputBytes)) return Status::unrelated;
    const auto size = size_t(length);
    std::array<uint8_t, jornada720Image::headerBytes> header{};
    if (!input.seekg(0).read(reinterpret_cast<char*>(header.data()), std::min(size, header.size())))
        return Status::unrelated;

    const bool is820 = jornada820Image::IsCandidate(header.data(), size);
    if (is820 && size != jornada820Image::romBytes) return Status::wrongSize820;
    if (!is820 && !jornada720Image::IsCandidate(header.data(), size)) return Status::unrelated;

    std::vector<uint8_t> bytes(size);
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), length)) return Status::unrelated;
    if (is820) {
        return jornada820Image::Inspect(bytes.data(), size) == jornada820Image::Status::accepted
                   ? Status::accepted820 : Status::invalid820;
    }
    switch (jornada720Image::Inspect(bytes.data(), size)) {
        case jornada720Image::Status::unrelated: return Status::unrelated;
        case jornada720Image::Status::invalid: return Status::invalid720;
        case jornada720Image::Status::wrongSize: return Status::wrongSize720;
        case jornada720Image::Status::jornada680: return Status::jornada680;
        case jornada720Image::Status::jornada820: return Status::invalid820;
        case jornada720Image::Status::otherFirmware: return Status::other720;
        case jornada720Image::Status::accepted: return Status::accepted720;
        case jornada720Image::Status::jornada820Zip: return Status::zip820;
    }
    return Status::unrelated;
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_JornadaFirmwareNative_imageStatus(
    JNIEnv* env, jclass, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return static_cast<jint>(Status::unrelated);
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    return static_cast<jint>(inspect(input));
}
