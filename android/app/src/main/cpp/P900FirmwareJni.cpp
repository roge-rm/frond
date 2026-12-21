#include <jni.h>

#include "p900_image.h"

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_P900FirmwareNative_rejection(
    JNIEnv* env, jclass, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return nullptr;
    const auto* message = p900Image::StagedImportError(name);
    env->ReleaseStringUTFChars(path, name);
    return message ? env->NewStringUTF(message) : nullptr;
}
