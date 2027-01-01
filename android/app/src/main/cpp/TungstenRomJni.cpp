#include <cstdint>
#include <fstream>
#include <jni.h>
#include <string>
#include <vector>

#include "Firmware.h"

namespace {
std::string FilePath(JNIEnv* env, jstring value) {
    const char* bytes = env->GetStringUTFChars(value, nullptr);
    if (!bytes) return {};
    std::string path(bytes);
    env->ReleaseStringUTFChars(value, bytes);
    return path;
}
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_TungstenRom_identify(
    JNIEnv* env, jclass, jstring file) {
    const auto path = FilePath(env, file);
    return static_cast<jint>(frondImages::identify(path));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_TungstenRom_convert(
    JNIEnv* env, jclass, jstring input, jstring output) {
    const auto from = FilePath(env, input), to = FilePath(env, output);
    const auto result = frondImages::extract(frondImages::identify(from), from, to);
    return env->NewStringUTF(result.c_str());
}

// The device an updater is for and whether it's the stock one, like "palm-tungsten-t5\t1", or null.
extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_PalmUpdater_identify(
    JNIEnv* env, jclass, jstring file, jboolean other) {
    std::ifstream input(FilePath(env, file), std::ios::binary | std::ios::ate);
    const auto end = input.tellg();
    if (end <= 0) return nullptr;
    const auto size = static_cast<size_t>(end);
    if (!frondImages::candidate(size, other)) return nullptr;
    std::vector<uint8_t> bytes(size);
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(bytes.data()), end)) return nullptr;
    const auto found = frondImages::inspect(bytes.data(), size, other);
    const auto* name = deviceName5(found.device);
    if (!name) return nullptr;
    return env->NewStringUTF((std::string(name) + (found.stock ? "\t1" : "\t0")).c_str());
}
