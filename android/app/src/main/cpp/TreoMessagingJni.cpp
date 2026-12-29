#include <jni.h>

#include <charconv>
#include <string>
#include <vector>

#include "radio/MessagingCentre.h"
#include "radio/MessagingFax.h"
#include "sync/vendor/arduinojson/ArduinoJson.h"
#include "treo650_firmware.h"
#include "treo650_import.h"

namespace {
std::string Text(JNIEnv* env, jstring value) {
    if (!value) return {};
    const char* bytes = env->GetStringUTFChars(value, nullptr);
    if (!bytes) return {};
    std::string text(bytes);
    env->ReleaseStringUTFChars(value, bytes);
    return text;
}

std::vector<uint8_t> Bytes(JNIEnv* env, jbyteArray array, size_t limit) {
    if (!array) return {};
    const auto size = env->GetArrayLength(array);
    if (static_cast<size_t>(size) > limit || size == 0) return {};
    std::vector<uint8_t> bytes(size);
    env->GetByteArrayRegion(array, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
    return bytes;
}

jbyteArray Array(JNIEnv* env, const uint8_t* data, size_t size) {
    auto result = env->NewByteArray(size);
    if (result && size) env->SetByteArrayRegion(result, 0, size, reinterpret_cast<const jbyte*>(data));
    return result;
}
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_TreoFirmwareNative_importUpdater(
    JNIEnv* env, jclass, jstring input, jstring ipl, jstring flash, jboolean anyUpdater, jbooleanArray stock) {
    bool known = false;
    const auto result = treo650Firmware::ImportUpdater(Text(env, input), Text(env, ipl), Text(env, flash), anyUpdater, &known);
    const jboolean value = known;
    if (stock && env->GetArrayLength(stock) > 0) env->SetBooleanArrayRegion(stock, 0, 1, &value);
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_TreoFirmwareNative_iplVariant(
    JNIEnv* env, jclass, jbyteArray image) {
    auto bytes = Bytes(env, image, treo650IplBytes5);
    return static_cast<int>(treo650Firmware::identifyIpl(bytes.data(), bytes.size()));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_TreoFirmwareNative_knownUpdater(
    JNIEnv* env, jclass, jlong size, jstring sha) {
    return treo650Firmware::identifyUpdater(size, Text(env, sha)) != treo650Firmware::Variant::Unknown;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_com_rm_frond_MessagingNative_query(
    JNIEnv* env, jclass, jstring root, jstring op, jstring arg, jbyteArray text, jint flags, jbyteArray data) {
    using frondRadio::MessagingCentre;
    const auto store = MessagingCentre::Open(Text(env, root));
    const auto operation = Text(env, op);
    const auto value = Text(env, arg);
    const auto textBytes = Bytes(env, text, 480);
    if (text && env->GetArrayLength(text) > 480) return nullptr;
    const std::string title(textBytes.begin(), textBytes.end());
    // The shared store returns at most 200 messages of one SMS or MMS subject each.
    ArduinoJson::DynamicJsonDocument doc(operation == "messages" ? 256 * 1024 : 1024);
    uint64_t id = 0;
    if (store) {
        if (operation == "register") {
            doc["number"] = store->Register(value, {bool(flags & 1), bool(flags & 2)});
        } else if (operation == "messages") {
            auto messages = doc.createNestedArray("messages");
            for (const auto& message : store->Messages(value)) {
                auto row = messages.createNestedObject();
                row["id"] = message.id;
                row["sender"] = message.sender;
                row["recipient"] = message.recipient;
                row["text"] = message.text;
                row["kind"] = static_cast<int>(message.kind);
                row["state"] = static_cast<int>(message.state);
                row["attachment"] = message.attachment;
                row["attachmentExpired"] = message.attachmentExpired;
            }
        } else if (operation == "send") {
            if (!data) doc["ok"] = store->SendText(value, title);
            else {
                doc["ok"] = store->SendJpeg(value, title,
                    Bytes(env, data, frondRadio::MessagingCentre::maxMessageBytes));
            }
        } else {
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, id);
            if (parsed.ec == std::errc{} && parsed.ptr == end && id) {
                if (operation == "attachment") {
                    const auto bytes = store->AttachmentBytes(id);
                    return Array(env, bytes.data(), bytes.size());
                }
                if (operation == "discard") doc["ok"] = store->Discard(id);
                if (operation == "retry") doc["ok"] = store->Retry(id);
            }
        }
    }
    if (doc.overflowed()) return nullptr;
    std::string json;
    ArduinoJson::serializeJson(doc, json);
    return Array(env, reinterpret_cast<const uint8_t*>(json.data()), json.size());
}

extern "C" JNIEXPORT jobjectArray JNICALL Java_com_rm_frond_MessagingNative_faxPages(
    JNIEnv* env, jclass, jstring folder) {
    const auto names = frondRadio::MessagingCentre::Fax::Pages(Text(env, folder));
    auto type = env->FindClass("java/lang/String");
    if (!type) return nullptr;
    auto result = env->NewObjectArray(names.size(), type, nullptr);
    if (!result) return nullptr;
    for (size_t i = 0; i < names.size(); ++i) {
        auto name = env->NewStringUTF(names[i].c_str());
        if (!name) return nullptr;
        env->SetObjectArrayElement(result, i, name);
        env->DeleteLocalRef(name);
    }
    return result;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_com_rm_frond_MessagingNative_faxPage(
    JNIEnv* env, jclass, jstring folder, jstring name) {
    const auto bytes = frondRadio::MessagingCentre::Fax::Read(Text(env, folder), Text(env, name));
    return bytes.empty() ? nullptr : Array(env, bytes.data(), bytes.size());
}
