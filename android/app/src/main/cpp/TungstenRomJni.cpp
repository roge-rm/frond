#include <cstdint>
#include <fstream>
#include <jni.h>
#include <string>
#include <vector>

#include "lifedrive_import.h"
#include "treo600_import.h"
#include "tungsten_import.h"
#include "tungsten_t5_import.h"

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
    // TungstenRom.Split.TREO_600 follows the split ROMs.
    if (treo600Firmware::IsUpdater(path)) return 4;
    return static_cast<jint>(tungstenFirmware::IdentifySplitRom(path));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_TungstenRom_convert(
    JNIEnv* env, jclass, jstring input, jstring output) {
    const auto from = FilePath(env, input), to = FilePath(env, output);
    const auto result = treo600Firmware::IsUpdater(from) ? treo600Firmware::ImportUpdater(from, to)
                                                         : tungstenFirmware::ImportSplitRom(from, to);
    return env->NewStringUTF(result.c_str());
}

// The device an updater is for and whether it's the stock one, like "palm-tungsten-t5\t1", or null.
extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_PalmUpdater_identify(
    JNIEnv* env, jclass, jstring file, jboolean other) {
    std::ifstream input(FilePath(env, file), std::ios::binary | std::ios::ate);
    const auto end = input.tellg();
    if (end <= 0) return nullptr;
    const auto size = static_cast<size_t>(end);
    if (!other && !tungstenT5Firmware::UpdaterSize(size) && !lifeDriveFirmware::UpdaterSize(size)) return nullptr;
    std::vector<uint8_t> bytes(size);
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(bytes.data()), end)) return nullptr;
    const char* found = tungstenT5Firmware::IsStockUpdater(bytes.data(), size) ? "palm-tungsten-t5\t1"
        : lifeDriveFirmware::IsStockUpdater(bytes.data(), size) ? "palm-lifedrive\t1"
        : other && tungstenT5Firmware::IsUpdater(bytes.data(), size) ? "palm-tungsten-t5\t0"
        : other && lifeDriveFirmware::IsUpdater(bytes.data(), size) ? "palm-lifedrive\t0" : nullptr;
    return found ? env->NewStringUTF(found) : nullptr;
}
