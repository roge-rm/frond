// The Zodiac ROM from Tapwave's update (shared/zodiac-rom/ZodiacRom.h) for the app.
#include <jni.h>

#include <cstdio>
#include <string>

#include "ZodiacRom.h"

// ZodiacRom.convert(input, output): "ok" with the ROM written to output, "none" when input is not a
// zip or PRC (the caller carries on with the file as it is), or "error MESSAGE".
extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_ZodiacRom_convert(JNIEnv* env, jclass, jstring input, jstring output) {
    const char* in = env->GetStringUTFChars(input, nullptr);
    if (!in) return nullptr;
    const char* out = env->GetStringUTFChars(output, nullptr);
    if (!out) {
        env->ReleaseStringUTFChars(input, in);
        return nullptr;
    }
    std::string reply;
    {
        const auto result = frondZodiacRom::extractFile(in);
        using Status = frondZodiacRom::Result::Status;
        if (result.status == Status::error) {
            reply = "error " + result.error;
        } else if (result.status == Status::notUpdate) {
            reply = "none";
        } else {
            std::FILE* file = std::fopen(out, "wb");
            const bool written = file && std::fwrite(result.rom.data(), 1, result.rom.size(), file) == result.rom.size();
            if (file && std::fclose(file) != 0) reply = "error Couldn't save the firmware.";
            else reply = written ? "ok" : "error Couldn't save the firmware.";
        }
    }
    env->ReleaseStringUTFChars(input, in);
    env->ReleaseStringUTFChars(output, out);
    return env->NewStringUTF(reply.c_str());
}
