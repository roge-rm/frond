#include <jni.h>

#include "radio/PalmNetMailHost.h"

namespace {

using namespace frondRadio::palmNet;

std::string ReadBytes(JNIEnv* env, jbyteArray data) {
    if (!data) return {};
    std::string result(env->GetArrayLength(data), '\0');
    if (!result.empty())
        env->GetByteArrayRegion(data, 0, result.size(), reinterpret_cast<jbyte*>(result.data()));
    return result;
}

jbyteArray WriteBytes(JNIEnv* env, std::string_view bytes) {
    const auto data = env->NewByteArray(bytes.size());
    if (data && !bytes.empty())
        env->SetByteArrayRegion(data, 0, bytes.size(), reinterpret_cast<const jbyte*>(bytes.data()));
    return data;
}

class AndroidMailConnection final : public MailConnection {
   public:
    AndroidMailConnection(JNIEnv* env, jobject socket) : env(env), socket(socket) {
        auto cls = env->GetObjectClass(socket);
        connect = env->GetMethodID(cls, "connect", "(Ljava/lang/String;I)Z");
        startTls = env->GetMethodID(cls, "startTls", "(Ljava/lang/String;)Z");
        write = env->GetMethodID(cls, "write", "([B)Z");
        read = env->GetMethodID(cls, "read", "(I)[B");
        close = env->GetMethodID(cls, "close", "()V");
        env->DeleteLocalRef(cls);
    }

    ~AndroidMailConnection() override {
        if (close && !env->ExceptionCheck()) env->CallVoidMethod(socket, close);
    }

    bool Connect(std::string_view hostname, uint16_t port) override {
        if (!connect || env->ExceptionCheck()) return false;
        const std::string owned(hostname);
        const auto host = env->NewStringUTF(owned.c_str());
        if (!host) return false;
        const auto status = env->CallBooleanMethod(socket, connect, host, jint(port));
        env->DeleteLocalRef(host);
        return status && !env->ExceptionCheck();
    }

    bool StartTls(std::string_view hostname) override {
        if (!startTls || env->ExceptionCheck()) return false;
        const std::string owned(hostname);
        const auto host = env->NewStringUTF(owned.c_str());
        if (!host) return false;
        const auto status = env->CallBooleanMethod(socket, startTls, host);
        env->DeleteLocalRef(host);
        return status && !env->ExceptionCheck();
    }

    bool Write(std::string_view bytes) override {
        if (!write || env->ExceptionCheck()) return false;
        const auto data = WriteBytes(env, bytes);
        if (!data) return false;
        const auto status = env->CallBooleanMethod(socket, write, data);
        env->DeleteLocalRef(data);
        return status && !env->ExceptionCheck();
    }

    size_t Read(char* bytes, size_t limit) override {
        if (!read || env->ExceptionCheck()) return 0;
        const auto data = static_cast<jbyteArray>(env->CallObjectMethod(socket, read, jint(limit)));
        if (!data || env->ExceptionCheck()) return 0;
        const auto count = env->GetArrayLength(data);
        if (size_t(count) <= limit)
            env->GetByteArrayRegion(data, 0, count, reinterpret_cast<jbyte*>(bytes));
        env->DeleteLocalRef(data);
        return size_t(count) <= limit && !env->ExceptionCheck() ? count : 0;
    }

   private:
    JNIEnv* env;
    jobject socket;
    jmethodID connect, startTls, write, read, close;
};

}  // namespace

extern "C" JNIEXPORT jbyteArray JNICALL Java_com_rm_frond_PalmNetMail_process(
    JNIEnv* env, jobject, jbyteArray data, jobjectArray fields, jintArray ports, jobject socket) {
    if (env->GetArrayLength(fields) != 7 || env->GetArrayLength(ports) != 4 || !socket)
        return env->NewByteArray(0);

    jint options[4];
    env->GetIntArrayRegion(ports, 0, 4, options);
    const auto field = [&](int index) {
        const auto bytes = static_cast<jbyteArray>(env->GetObjectArrayElement(fields, index));
        auto result = ReadBytes(env, bytes);
        env->DeleteLocalRef(bytes);
        return result;
    };
    MailAccount account;
    account.imap = {field(0), uint16_t(options[0]), options[1] != 0, field(1), field(2)};
    account.smtp = {field(3), uint16_t(options[2]), options[3] != 0, field(4), field(5)};
    account.sender = field(6);
    if (env->ExceptionCheck()) return nullptr;
    const auto result = HandleMailRequest(ReadBytes(env, data), account, [&] {
        return std::make_unique<AndroidMailConnection>(env, socket);
    });
    if (env->ExceptionCheck()) return nullptr;
    return WriteBytes(env, std::string_view(reinterpret_cast<const char*>(result.data()), result.size()));
}
