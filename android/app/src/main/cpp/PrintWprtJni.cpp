#include <jni.h>

#include <exception>
#include <string>
#include <vector>

#include "PrintWprt.h"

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
        const auto print = frond::renderWprtText(input.data(), input.size());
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
