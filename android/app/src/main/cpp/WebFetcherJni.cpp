// frond-68k's web fetcher on Android: common/web's Fetcher over JNI into the Kotlin WebFetcher
// (its own HTTP/1.1 client, the system's CA store). Installed by android_main.cpp before the core starts.
// The web worker thread calls Fetch; SDL_AndroidGetJNIEnv attaches it to the JVM on its first call
// and detaches it when the thread ends.
#include <SDL.h>
#include <jni.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include "web/Fetcher.h"

namespace {

jclass fetcherClass = nullptr;  // global ref, set at install on SDL's thread
jmethodID fetchMethod = nullptr;
jfieldID errorField, detailField, statusField, headersField, bodyField;

jboolean JNICALL Cancelled(JNIEnv*, jclass, jlong token) {
    const auto* cancel = reinterpret_cast<const std::atomic<bool>*>(token);
    return cancel && cancel->load(std::memory_order_relaxed) ? JNI_TRUE : JNI_FALSE;
}

// Java text back to bytes as Latin-1, the way Java holds header bytes; '?' past that.
std::string Text(JNIEnv* env, jstring text) {
    if (!text) return {};
    const jsize size = env->GetStringLength(text);
    const jchar* chars = env->GetStringChars(text, nullptr);
    if (!chars) return {};
    std::string out(size_t(size), '?');
    for (jsize i = 0; i < size; ++i)
        if (chars[i] < 256) out[size_t(i)] = char(chars[i]);
    env->ReleaseStringChars(text, chars);
    return out;
}

jstring Java(JNIEnv* env, const std::string& text) {
    // Header text is bytes; anything past ASCII goes as Latin-1 so modified UTF-8 never sees bad input.
    std::u16string wide(text.size(), u'\0');
    for (size_t i = 0; i < text.size(); ++i) wide[i] = char16_t(static_cast<unsigned char>(text[i]));
    return env->NewString(reinterpret_cast<const jchar*>(wide.data()), jsize(wide.size()));
}

class AndroidFetcher final : public frondWeb::Fetcher {
   public:
    frondWeb::FetchResponse Fetch(const frondWeb::FetchRequest& request, const frondWeb::FetchLimits& limits) override {
        using Error = frondWeb::FetchResponse::Error;
        frondWeb::FetchResponse response;
        auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
        if (!env || !fetcherClass) {
            response.error = Error::network;
            response.detail = "No Java fetcher";
            return response;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(limits.deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            response.error = Error::timeout;
            return response;
        }
        env->PushLocalFrame(64);
        jclass stringClass = env->FindClass("java/lang/String");
        jobjectArray headers = env->NewObjectArray(jsize(request.headers.size() * 2), stringClass, nullptr);
        for (size_t i = 0; i < request.headers.size(); ++i) {
            env->SetObjectArrayElement(headers, jsize(2 * i), Java(env, request.headers[i].first));
            env->SetObjectArrayElement(headers, jsize(2 * i + 1), Java(env, request.headers[i].second));
        }
        jbyteArray body = nullptr;
        if (request.method == "POST") {
            body = env->NewByteArray(jsize(request.body.size()));
            env->SetByteArrayRegion(body, 0, jsize(request.body.size()), reinterpret_cast<const jbyte*>(request.body.data()));
        }
        jobject result = env->CallStaticObjectMethod(fetcherClass, fetchMethod, Java(env, request.method), Java(env, request.url),
                                                     headers, body, jlong(limits.maxBody), jlong(left),
                                                     jboolean(request.blockLocal), jlong(reinterpret_cast<intptr_t>(limits.cancel)));
        if (env->ExceptionCheck() || !result) {
            env->ExceptionClear();
            response.error = Error::network;
            response.detail = "The fetcher failed";
            env->PopLocalFrame(nullptr);
            return response;
        }
        const int error = env->GetIntField(result, errorField);
        response.error = error >= 0 && error <= int(Error::blocked) ? Error(error) : Error::network;
        response.detail = Text(env, static_cast<jstring>(env->GetObjectField(result, detailField)));
        response.status = env->GetIntField(result, statusField);
        if (auto names = static_cast<jobjectArray>(env->GetObjectField(result, headersField))) {
            const jsize count = env->GetArrayLength(names);
            for (jsize i = 0; i + 1 < count; i += 2) {
                auto name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
                auto value = static_cast<jstring>(env->GetObjectArrayElement(names, i + 1));
                response.headers.emplace_back(Text(env, name), Text(env, value));
                env->DeleteLocalRef(name);
                env->DeleteLocalRef(value);
            }
        }
        if (auto bytes = static_cast<jbyteArray>(env->GetObjectField(result, bodyField))) {
            const jsize size = env->GetArrayLength(bytes);
            response.body.resize(size_t(size));
            if (size) env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(response.body.data()));
        }
        env->PopLocalFrame(nullptr);
        return response;
    }
};

}  // namespace

// Looks the Kotlin class up through the activity's class loader (the web worker can't find app
// classes itself) and sets the host fetcher factory. On SDL's thread, before the core starts.
extern "C" void frondInstallWebFetcher() {
    auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return;
    jclass activityClass = env->GetObjectClass(activity);
    jmethodID getLoader = env->GetMethodID(env->FindClass("java/lang/Class"), "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = env->CallObjectMethod(activityClass, getLoader);
    jmethodID loadClass = env->GetMethodID(env->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    auto found = static_cast<jclass>(env->CallObjectMethod(loader, loadClass, env->NewStringUTF("com.rm.frond.WebFetcher")));
    auto resultClass = static_cast<jclass>(env->CallObjectMethod(loader, loadClass, env->NewStringUTF("com.rm.frond.WebFetcher$Result")));
    if (env->ExceptionCheck() || !found || !resultClass) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return;
    }
    const JNINativeMethod natives[] = {{const_cast<char*>("cancelled"), const_cast<char*>("(J)Z"), reinterpret_cast<void*>(Cancelled)}};
    fetchMethod = env->GetStaticMethodID(found, "fetch",
                                         "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BJJZJ)Lcom/rm/frond/WebFetcher$Result;");
    errorField = env->GetFieldID(resultClass, "error", "I");
    detailField = env->GetFieldID(resultClass, "detail", "Ljava/lang/String;");
    statusField = env->GetFieldID(resultClass, "status", "I");
    headersField = env->GetFieldID(resultClass, "headers", "[Ljava/lang/String;");
    bodyField = env->GetFieldID(resultClass, "body", "[B");
    if (env->ExceptionCheck() || !fetchMethod || env->RegisterNatives(found, natives, 1) != 0) {
        env->ExceptionClear();
        env->DeleteLocalRef(activity);
        return;
    }
    fetcherClass = static_cast<jclass>(env->NewGlobalRef(found));
    env->DeleteLocalRef(activity);
    frondWeb::SetHostFetcherFactory([] { return std::make_unique<AndroidFetcher>(); });
}
