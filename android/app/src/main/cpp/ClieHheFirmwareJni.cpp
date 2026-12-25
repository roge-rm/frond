#include <array>
#include <cstring>
#include <fstream>
#include <jni.h>

#include "clie_hhe_import.h"

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_ClieHheFirmwareNative_identify(
    JNIEnv* env, jclass, jstring path) {
    const char* name = env->GetStringUTFChars(path, nullptr);
    if (!name) return nullptr;
    std::ifstream input(name, std::ios::binary | std::ios::ate);
    env->ReleaseStringUTFChars(path, name);
    const auto size = input.tellg();
    std::array<char, 4> header{};
    if (size < std::streamoff(header.size()) || size > std::streamoff(clieHheFirmware::maxArchiveSize) ||
        !input.seekg(0) || !input.read(header.data(), header.size()) ||
        std::memcmp(header.data(), "PK\x03\x04", header.size()) != 0) return nullptr;

    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(bytes.data()), size)) return nullptr;
    clieHheFirmware::SplitRomInfo info;
    std::string error;
    if (!clieHheFirmware::Inspect(bytes.data(), bytes.size(), info, error, true)) return nullptr;

    const char* id = nullptr;
    switch (info.model) {
        case clieHheFirmware::Model::ux40: id = "sony-clie-ux40"; break;
        case clieHheFirmware::Model::ux50: id = "sony-clie-ux50"; break;
        case clieHheFirmware::Model::th55: id = "sony-clie-th55"; break;
        case clieHheFirmware::Model::vz90: id = "sony-clie-vz90"; break;
        case clieHheFirmware::Model::tj25: id = "sony-clie-tj25"; break;
        case clieHheFirmware::Model::tj27: id = "sony-clie-tj27"; break;
        case clieHheFirmware::Model::tj35: id = "sony-clie-tj35"; break;
        case clieHheFirmware::Model::tj37: id = "sony-clie-tj37"; break;
        case clieHheFirmware::Model::nx60: id = "sony-clie-nx60"; break;
        case clieHheFirmware::Model::nx70v: id = "sony-clie-nx70v"; break;
        case clieHheFirmware::Model::nx73v: id = "sony-clie-nx73v"; break;
        case clieHheFirmware::Model::nx80v: id = "sony-clie-nx80v"; break;
        case clieHheFirmware::Model::nz90: id = "sony-clie-nz90"; break;
    }
    const auto identity = std::string(id) + (info.supported ? "\t1" : "\t0") + (info.bluetooth ? "\t1" : "\t0");
    return env->NewStringUTF(identity.c_str());
}
