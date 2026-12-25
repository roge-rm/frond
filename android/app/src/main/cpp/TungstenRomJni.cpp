#include <jni.h>

#include "treo600_import.h"
#include "tungsten_import.h"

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
