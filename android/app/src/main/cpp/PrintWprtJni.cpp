#include <jni.h>

#include <exception>
#include <string>
#include <vector>

#include "Printing.h"

namespace {
using Bytes = std::vector<uint8_t>;

void word(Bytes& out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (8 * i)));
}

void text(Bytes& out, const std::string& value) {
    word(out, uint32_t(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_rm_frond_WprtPrint_renderNative(JNIEnv* env, jobject, jbyteArray data) {
    const auto size = env->GetArrayLength(data);
    if (size <= 0 || size_t(size) > frond::wprt::maxSpoolBytes) return nullptr;
    try {
        Bytes input(static_cast<size_t>(size));
        env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(input.data()));
        if (env->ExceptionCheck()) return nullptr;
        const auto print = frondPrint::preview(frondPrint::Source::ViaPc, input.data(), input.size());
        if (!print.renderable) return nullptr;

        Bytes out;
        word(out, uint32_t(print.positionedPages.size()));
        for (const auto& page : print.positionedPages) {
            word(out, uint32_t(page.widthTwips));
            word(out, uint32_t(page.heightTwips));
            word(out, uint32_t(page.runs.size()));
            for (const auto& run : page.runs) {
                word(out, uint32_t(run.xTwips));
                word(out, uint32_t(run.yTwips));
                word(out, uint32_t(run.widthTwips));
                word(out, uint32_t(run.fontTwips));
                word(out, uint32_t(run.alignment));
                word(out, run.rgb);
                word(out, unsigned(run.bold) | unsigned(run.italic) << 1 | unsigned(run.underline) << 2 |
                    unsigned(run.strikeout) << 3 | unsigned(run.clip.has_value()) << 4);
                if (run.clip) {
                    word(out, uint32_t(run.clip->leftTwips));
                    word(out, uint32_t(run.clip->topTwips));
                    word(out, uint32_t(run.clip->rightTwips));
                    word(out, uint32_t(run.clip->bottomTwips));
                }
                text(out, run.font);
                text(out, run.text);
            }
        }
        auto result = env->NewByteArray(jsize(out.size()));
        if (result) env->SetByteArrayRegion(result, 0, jsize(out.size()), reinterpret_cast<const jbyte*>(out.data()));
        return result;
    } catch (const std::exception&) {
        return nullptr;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_rm_frond_Printing_text(JNIEnv* env, jobject, jbyteArray data, jint size) {
    if (size < 0 || size > env->GetArrayLength(data)) return nullptr;
    try {
        Bytes input(static_cast<size_t>(size));
        if (size) env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(input.data()));
        if (env->ExceptionCheck()) return nullptr;
        const auto print = frondPrint::preview(frondPrint::Source::Usb, input.data(), input.size());
        if (!print.renderable) return nullptr;
        Bytes out;
        word(out, uint32_t(print.pages.size()));
        for (const auto& page : print.pages) {
            word(out, uint32_t(page.size()));
            for (const auto& line : page) text(out, line);
        }
        if (out.size() > INT32_MAX) return nullptr;
        auto result = env->NewByteArray(jsize(out.size()));
        if (result) env->SetByteArrayRegion(result, 0, jsize(out.size()), reinterpret_cast<const jbyte*>(out.data()));
        return result;
    } catch (const std::exception&) {
        return nullptr;
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rm_frond_Printing_ready(JNIEnv*, jobject, jboolean attached, jlong bytes, jlong idle) {
    return frondPrint::ready(attached, bytes, idle);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rm_frond_Printing_select(JNIEnv* env, jobject, jint id, jboolean usb, jboolean ir,
                                 jboolean pc, jboolean serial, jboolean usbOn, jboolean irOn) {
    if (id < 0 || size_t(id) >= frondPrint::commands.size()) return nullptr;
    const auto source = frondPrint::Source(id);
    const frondPrint::Printers printers{bool(usb), bool(ir), bool(pc), bool(serial)};
    return printers.poll(source, usbOn, irOn) ? env->NewStringUTF(frondPrint::command(source)) : nullptr;
}

// The Java owner keeps a snapshot between calls. Each event is a version, byte count and outcome.
extern "C" JNIEXPORT jlongArray JNICALL
Java_com_rm_frond_Printing_update(JNIEnv* env, jobject, jlongArray previous, jint action, jlong total, jlong snapshot) {
    using namespace frondPrint;
    Ledger ledger;
    std::array<jlong, 2 + 3 * Ledger::capacity> words{};
    const auto length = env->GetArrayLength(previous);
    if (length < 2 || size_t(length) > words.size() || (length - 2) % 3 ||
        action < 0 || action > int(Outcome::Discarded)) return nullptr;
    env->GetLongArrayRegion(previous, 0, length, words.data());
    if (env->ExceptionCheck()) return nullptr;
    ledger.version = words[0];
    ledger.bytes = words[1];
    for (int i = 2; i < length; i += 3)
        ledger.history[ledger.count++] = {words[i], words[i + 1], Outcome(words[i + 2])};
    if (action == int(Outcome::Received)) ledger.received(total);
    else if (!ledger.finish(snapshot, Outcome(action))) return nullptr;
    words[0] = ledger.version;
    words[1] = ledger.bytes;
    int n = 2;
    for (size_t i = 0; i < ledger.count; ++i) {
        const auto& event = ledger.history[i];
        words[n++] = event.version;
        words[n++] = event.bytes;
        words[n++] = int(event.outcome);
    }
    auto result = env->NewLongArray(n);
    if (result) env->SetLongArrayRegion(result, 0, n, words.data());
    return result;
}
