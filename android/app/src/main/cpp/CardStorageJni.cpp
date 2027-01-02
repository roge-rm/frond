// The storage library (src/common/storage) for the app: card files edited in place, raw images
// and the FAT on either, for CardFile.kt and FatImage.kt. Every call runs on the caller's thread;
// one handle is used by one thread at a time. Paths and names are Java strings, UTF-16 here and
// UTF-8 in the library.
//
// Errors come back as FatImage.FatException with the library's message, a cancel as
// FatImage.Cancelled. An exception thrown by a Kotlin callback (a stream, a hook, a replace's work)
// stops the change and comes back as it is.
#include <jni.h>

#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "device_profile5.h"
#include "Peripherals.h"
#include "MachineControl.h"
#include "HostAudio.h"
#include "HostInput.h"
#include "HostSensors.h"
#include "HostNotifications.h"
#include "Location.h"
#include "Connections.h"
#include "Firmware.h"
#include "be300_image.h"
#include "RitaSet.h"
#include "session/MachineStore.h"
#include <unordered_set>
#include "spitz_nand.h"
#include "storage/CardFile.h"
#include "storage/FatImage.h"
#include "storage/Io.h"
#include "zaurus_collie_image.h"

namespace {

using frondStorage::Blocks;
using frondStorage::FatImage;

JavaVM* vm = nullptr;

// A Java exception is pending; the library unwinds and the call returns with it.
struct JavaThrown {};

JNIEnv* envHere() {
    JNIEnv* env = nullptr;
    if (!vm || vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return nullptr;
    return env;
}

void check(JNIEnv* env) {
    if (env->ExceptionCheck()) throw JavaThrown{};
}

std::string utf8(JNIEnv* env, jstring s) {
    if (!s) return {};
    const jsize n = env->GetStringLength(s);
    std::u16string text(size_t(n), u'\0');
    env->GetStringRegion(s, 0, n, reinterpret_cast<jchar*>(text.data()));
    check(env);
    return frondStorage::fat::utf8(text);
}

jstring java(JNIEnv* env, const std::string& s) {
    const auto text = frondStorage::fat::utf16(s);
    jstring out = env->NewString(reinterpret_cast<const jchar*>(text.data()), jsize(text.size()));
    check(env);
    return out;
}

void throwNamed(JNIEnv* env, const char* cls, const std::string* message) {
    if (env->ExceptionCheck()) return;
    jclass c = env->FindClass(cls);
    if (!c) return;
    jmethodID init = env->GetMethodID(c, "<init>", message ? "(Ljava/lang/String;)V" : "()V");
    if (!init) return;
    jobject e = message ? env->NewObject(c, init, java(env, *message)) : env->NewObject(c, init);
    if (e) env->Throw(static_cast<jthrowable>(e));
}

// Runs `f`, turning what the library throws into Java exceptions. `fallback` is returned then.
template <class R, class F>
R guarded(JNIEnv* env, R fallback, F&& f) {
    try {
        return f();
    } catch (const JavaThrown&) {
    } catch (const frondStorage::Cancelled&) {
        throwNamed(env, "com/rm/frond/FatImage$Cancelled", nullptr);
    } catch (const frondStorage::Error& e) {
        throwNamed(env, "com/rm/frond/FatImage$FatException", &e.message);
    } catch (const std::bad_alloc&) {
        if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/lang/OutOfMemoryError"), "card storage");
    } catch (const std::exception& e) {
        const std::string message = e.what();
        throwNamed(env, "com/rm/frond/FatImage$FatException", &message);
    }
    return fallback;
}

template <class F>
void guardedVoid(JNIEnv* env, F&& f) {
    guarded(env, 0, [&] {
        f();
        return 0;
    });
}

// An open card file or raw image. `owner` is the Kotlin CardFile, for its hooks.
struct Card {
    std::unique_ptr<frondStorage::CardFile> card;
    std::unique_ptr<frondStorage::RawBlocks> raw;
    jobject owner{nullptr};
    Blocks& blocks() { return card ? static_cast<Blocks&>(*card) : static_cast<Blocks&>(*raw); }
};

Card* cardOf(jlong h) { return reinterpret_cast<Card*>(h); }
FatImage* fatOf(jlong h) { return reinterpret_cast<FatImage*>(h); }

// Calls owner.name(args) for a hook; a Kotlin exception stops the change.
void callOwner(jobject owner, const char* name, const char* step) {
    JNIEnv* env = envHere();
    if (!env || !owner) return;
    check(env);
    jclass c = env->GetObjectClass(owner);
    if (step) {
        jmethodID m = env->GetMethodID(c, name, "(Ljava/lang/String;)V");
        check(env);
        env->CallVoidMethod(owner, m, java(env, step));
    } else {
        jmethodID m = env->GetMethodID(c, name, "()V");
        check(env);
        env->CallVoidMethod(owner, m);
    }
    env->DeleteLocalRef(c);
    check(env);
}

frondStorage::Entry entryOf(JNIEnv* env, jstring name, jboolean directory, jlong size, jint firstCluster) {
    frondStorage::Entry e;
    e.name = utf8(env, name);
    e.directory = directory;
    e.size = size;
    e.firstCluster = uint32_t(firstCluster);
    return e;
}

// Entries as FatImage.kt decodes them: names, short names, then the numbers (directory, size,
// first cluster, DOS date, DOS time) for each.
jobjectArray entries(JNIEnv* env, const std::vector<frondStorage::Entry>& list) {
    jclass object = env->FindClass("java/lang/Object");
    jobjectArray out = env->NewObjectArray(jsize(2 * list.size() + 1), object, nullptr);
    check(env);
    std::vector<jlong> numbers;
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& e = list[i];
        jstring name = java(env, e.name), shortName = java(env, e.shortName);
        env->SetObjectArrayElement(out, jsize(1 + 2 * i), name);
        env->SetObjectArrayElement(out, jsize(2 + 2 * i), shortName);
        env->DeleteLocalRef(name);
        env->DeleteLocalRef(shortName);
        numbers.insert(numbers.end(), {jlong(e.directory), jlong(e.size), jlong(e.firstCluster), jlong(e.modified.date),
                                       jlong(e.modified.time)});
    }
    jlongArray n = env->NewLongArray(jsize(numbers.size()));
    check(env);
    env->SetLongArrayRegion(n, 0, jsize(numbers.size()), numbers.data());
    env->SetObjectArrayElement(out, 0, n);
    return out;
}

jlongArray longs(JNIEnv* env, const std::vector<jlong>& v) {
    jlongArray out = env->NewLongArray(jsize(v.size()));
    check(env);
    env->SetLongArrayRegion(out, 0, jsize(v.size()), v.data());
    return out;
}

jstring reply(JNIEnv* env, const frondStorage::Result& r) {
    return java(env, r.ok ? std::string("ok") : "error " + r.code + " " + r.message);
}

constexpr jint chunkBytes = 1 << 20;

// A Kotlin time in milliseconds since 1970 as a FAT date in local time; 0 or less is now.
std::optional<frondStorage::fat::Stamp> stampOf(jlong millis) {
    if (millis <= 0) return std::nullopt;
    const std::time_t seconds = std::time_t(millis / 1000);
    std::tm t{};
    if (!localtime_r(&seconds, &t)) return std::nullopt;
    return frondStorage::fat::stampOf(t);
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* javaVm, void*) {
    vm = javaVm;
    return JNI_VERSION_1_6;
}

#define STORAGE(name) Java_com_rm_frond_CardStorage_##name

// ---- Card files ----

// openCard(path, writable, owner): a card file opened for a Files… visit, settled first.
extern "C" JNIEXPORT jlong JNICALL STORAGE(openCard)(JNIEnv* env, jclass, jstring path, jboolean writable, jobject owner) {
    return guarded(env, jlong(0), [&] {
        auto c = std::make_unique<Card>();
        c->card = frondStorage::CardFile::open(utf8(env, path), writable);
        c->owner = env->NewGlobalRef(owner);
        return reinterpret_cast<jlong>(c.release());
    });
}

// openRaw(path, writable): a raw image, written straight in.
extern "C" JNIEXPORT jlong JNICALL STORAGE(openRaw)(JNIEnv* env, jclass, jstring path, jboolean writable) {
    return guarded(env, jlong(0), [&] {
        auto c = std::make_unique<Card>();
        c->raw = std::make_unique<frondStorage::RawBlocks>(utf8(env, path), writable);
        return reinterpret_cast<jlong>(c.release());
    });
}

// close(card): fixes the CRCs of data a failed change left, then closes and unlocks the file.
extern "C" JNIEXPORT void JNICALL STORAGE(close)(JNIEnv* env, jclass, jlong h) {
    std::unique_ptr<Card> c(cardOf(h));
    if (!c) return;
    if (c->card && !c->card->dead) guardedVoid(env, [&] { c->card->settleData(); });
    // A settle that fails leaves the pending list, which the next settle finishes.
    if (c->card) c->card->dead = true;
    if (c->owner) env->DeleteGlobalRef(c->owner);
}

// hooks(card, firstWrite, crash): whether to call the owner's firstWrite() and crashAt(step).
extern "C" JNIEXPORT void JNICALL STORAGE(hooks)(JNIEnv*, jclass, jlong h, jboolean firstWrite, jboolean crash) {
    auto* c = cardOf(h);
    if (!c->card) return;
    jobject owner = c->owner;
    c->card->beforeFirstWrite = nullptr;
    c->card->crashHook = nullptr;
    if (firstWrite) c->card->beforeFirstWrite = [owner] { callOwner(owner, "firstWrite", nullptr); };
    if (crash) c->card->crashHook = [owner](const char* step) { callOwner(owner, "crashAt", step); };
}

// Tests: after a simulated crash nothing more reaches the disk.
extern "C" JNIEXPORT void JNICALL STORAGE(kill)(JNIEnv*, jclass, jlong h) {
    if (auto* c = cardOf(h); c->card) c->card->dead = true;
}

// numbers(card): length, generation, card bytes written, journal bytes written.
extern "C" JNIEXPORT jlongArray JNICALL STORAGE(numbers)(JNIEnv* env, jclass, jlong h) {
    return guarded(env, jlongArray(nullptr), [&] {
        auto* c = cardOf(h);
        if (!c->card) return longs(env, {jlong(c->raw->length()), 0, 0, 0});
        return longs(env, {jlong(c->card->payloadBytes()), jlong(c->card->generation()), jlong(c->card->cardBytesWritten),
                           jlong(c->card->journalBytesWritten)});
    });
}

// writes(card): each write into the card file as file offset, length.
extern "C" JNIEXPORT jlongArray JNICALL STORAGE(writes)(JNIEnv* env, jclass, jlong h) {
    return guarded(env, jlongArray(nullptr), [&] {
        std::vector<jlong> out;
        if (auto* c = cardOf(h); c->card)
            for (const auto& [at, n] : c->card->writes) out.insert(out.end(), {jlong(at), jlong(n)});
        return longs(env, out);
    });
}

extern "C" JNIEXPORT jboolean JNICALL STORAGE(inUse)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jboolean(false), [&] { return jboolean(frondStorage::inUse(utf8(env, path))); });
}

extern "C" JNIEXPORT jboolean JNICALL STORAGE(unsettled)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jboolean(false), [&] { return jboolean(frondStorage::unsettled(utf8(env, path))); });
}

// settle(path): what Files… or a crash left beside the card finished. "ok" or "error CODE MESSAGE".
extern "C" JNIEXPORT jstring JNICALL STORAGE(settle)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jstring(nullptr), [&] { return reply(env, frondStorage::settleChanges(utf8(env, path))); });
}

// discard(path): drops an unfinished change that doesn't match the card, then settles the rest.
// "ok" or "error CODE MESSAGE".
extern "C" JNIEXPORT jstring JNICALL STORAGE(discard)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jstring(nullptr), [&] { return reply(env, frondStorage::discardMismatched(utf8(env, path))); });
}

// readiness(path): as settle, and "error busy" when the card is open in Files.
extern "C" JNIEXPORT jstring JNICALL STORAGE(readiness)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jstring(nullptr), [&] { return reply(env, frondStorage::readiness(utf8(env, path))); });
}

// verify(path): the generation (0 for v1) when the header and every CRC check out, else -1.
extern "C" JNIEXPORT jlong JNICALL STORAGE(verify)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jlong(-1), [&] {
        const auto g = frondStorage::verifiedGeneration(utf8(env, path));
        return g ? jlong(*g) : jlong(-1);
    });
}

// header(path): the first 64 bytes of a card file, or null.
extern "C" JNIEXPORT jbyteArray JNICALL STORAGE(header)(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jbyteArray(nullptr), [&]() -> jbyteArray {
        const auto p = std::filesystem::path(utf8(env, path));
        const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return nullptr;
        frondStorage::Fd closer(fd);
        uint8_t head[frondSdFile::headerBytes];
        if (!frondStorage::readAllAt(fd, head, sizeof(head), 0)) return nullptr;
        jbyteArray out = env->NewByteArray(jsize(sizeof(head)));
        check(env);
        env->SetByteArrayRegion(out, 0, jsize(sizeof(head)), reinterpret_cast<const jbyte*>(head));
        return out;
    });
}

// cardInfo(path, checked): a container's version, payload bytes, side bytes, generation and kind
// (0 SD or Pro, 1 classic stick, 2 NAND) from its header, or null when it isn't one. With
// `checked`, also null unless its size, header CRC and every chunk check out.
extern "C" JNIEXPORT jlongArray JNICALL STORAGE(cardInfo)(JNIEnv* env, jclass, jstring path, jboolean checked) {
    return guarded(env, jlongArray(nullptr), [&]() -> jlongArray {
        const auto p = std::filesystem::path(utf8(env, path));
        frondSdFile::Info info;
        if (checked) {
            if (!frondStorage::verify(p, info).ok) return nullptr;
        } else {
            const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return nullptr;
            frondStorage::Fd closer(fd);
            uint8_t head[frondSdFile::headerBytes];
            if (!frondStorage::readAllAt(fd, head, sizeof(head), 0) || !frondSdFile::parseContainer(head, info)) return nullptr;
        }
        return longs(env, {jlong(info.version), jlong(info.payloadBytes), jlong(info.sideBytes), jlong(info.generation),
                           jlong(info.nand ? 2 : info.classic ? 1 : 0)});
    });
}

// settledCopy(card, journal, out): the card with a save's journal applied, into an OutputStream,
// neither file changed. Throws FatException when the journal doesn't apply.
extern "C" JNIEXPORT void JNICALL STORAGE(settledCopy)(JNIEnv* env, jclass, jstring card, jstring journal, jobject out) {
    guardedVoid(env, [&] {
        jmethodID write = env->GetMethodID(env->GetObjectClass(out), "write", "([BII)V");
        check(env);
        jbyteArray buffer = env->NewByteArray(chunkBytes);
        check(env);
        const bool ok = frondStorage::writeApplied(utf8(env, card), utf8(env, journal), [&](const uint8_t* b, size_t n) {
            for (size_t done = 0; done < n;) {
                const jint part = jint(std::min<size_t>(size_t(chunkBytes), n - done));
                env->SetByteArrayRegion(buffer, 0, part, reinterpret_cast<const jbyte*>(b + done));
                env->CallVoidMethod(out, write, buffer, 0, part);
                check(env);
                done += size_t(part);
            }
            return true;
        });
        env->DeleteLocalRef(buffer);
        if (!ok) throw frondStorage::Error("The card's unfinished save doesn't apply.");
    });
}

// encodeV2(payload, generation): a v2 card file of the payload, as the card tool makes one.
extern "C" JNIEXPORT jbyteArray JNICALL STORAGE(encodeV2)(JNIEnv* env, jclass, jbyteArray payload, jlong generation) {
    return guarded(env, jbyteArray(nullptr), [&]() -> jbyteArray {
        std::vector<uint8_t> in(size_t(env->GetArrayLength(payload))), file;
        env->GetByteArrayRegion(payload, 0, jsize(in.size()), reinterpret_cast<jbyte*>(in.data()));
        if (!frondSdFile::encodeV2(in.data(), in.size(), uint64_t(generation), file)) return nullptr;
        jbyteArray out = env->NewByteArray(jsize(file.size()));
        check(env);
        env->SetByteArrayRegion(out, 0, jsize(file.size()), reinterpret_cast<const jbyte*>(file.data()));
        return out;
    });
}

// format(card, label): a fresh FAT12 or FAT16 file system over the whole card.
extern "C" JNIEXPORT void JNICALL STORAGE(format)(JNIEnv* env, jclass, jlong h, jstring label) {
    guardedVoid(env, [&] { FatImage::format(cardOf(h)->blocks(), label ? utf8(env, label) : "FROND"); });
}

// ---- The FAT on an open card ----

extern "C" JNIEXPORT jlong JNICALL STORAGE(fatOpen)(JNIEnv* env, jclass, jlong h) {
    return guarded(env, jlong(0), [&] { return reinterpret_cast<jlong>(new FatImage(cardOf(h)->blocks())); });
}

extern "C" JNIEXPORT void JNICALL STORAGE(fatClose)(JNIEnv*, jclass, jlong f) { delete fatOf(f); }

// fatNumbers(fat): cluster bytes, free bytes, total bytes, bytes written, committed, FAT bits.
extern "C" JNIEXPORT jlongArray JNICALL STORAGE(fatNumbers)(JNIEnv* env, jclass, jlong f) {
    return guarded(env, jlongArray(nullptr), [&] {
        auto* fat = fatOf(f);
        return longs(env, {jlong(fat->clusterBytes()), jlong(fat->freeBytes()), jlong(fat->totalBytes()),
                           jlong(fat->bytesWritten), jlong(fat->committed), jlong(fat->fatBits())});
    });
}

extern "C" JNIEXPORT jobjectArray JNICALL STORAGE(fatList)(JNIEnv* env, jclass, jlong f, jstring path) {
    return guarded(env, jobjectArray(nullptr), [&] { return entries(env, fatOf(f)->list(utf8(env, path))); });
}

extern "C" JNIEXPORT jobjectArray JNICALL STORAGE(fatFind)(JNIEnv* env, jclass, jlong f, jstring path) {
    return guarded(env, jobjectArray(nullptr), [&] {
        std::vector<frondStorage::Entry> found;
        if (auto e = fatOf(f)->find(utf8(env, path))) found.push_back(*e);
        return entries(env, found);
    });
}

// fatRead(fat, name, directory, size, firstCluster, out): the file's bytes into an OutputStream.
extern "C" JNIEXPORT void JNICALL STORAGE(fatRead)(JNIEnv* env, jclass, jlong f, jstring name, jboolean directory,
                                                    jlong size, jint firstCluster, jobject out) {
    guardedVoid(env, [&] {
        const auto entry = entryOf(env, name, directory, size, firstCluster);
        jmethodID write = env->GetMethodID(env->GetObjectClass(out), "write", "([BII)V");
        check(env);
        jbyteArray buffer = env->NewByteArray(chunkBytes);
        check(env);
        fatOf(f)->read(entry, [&](const char* b, int64_t n) {
            for (int64_t done = 0; done < n;) {
                const jint part = jint(std::min<int64_t>(chunkBytes, n - done));
                env->SetByteArrayRegion(buffer, 0, part, reinterpret_cast<const jbyte*>(b + done));
                env->CallVoidMethod(out, write, buffer, 0, part);
                check(env);
                done += part;
            }
        });
        env->DeleteLocalRef(buffer);
    });
}

// fatAdd(fat, path, name, input, size, modified): a new file of `size` bytes from an InputStream,
// dated `modified` (milliseconds since 1970, 0 for now).
extern "C" JNIEXPORT void JNICALL STORAGE(fatAdd)(JNIEnv* env, jclass, jlong f, jstring path, jstring name, jobject input,
                                                   jlong size, jlong modified) {
    guardedVoid(env, [&] {
        jmethodID read = env->GetMethodID(env->GetObjectClass(input), "read", "([BII)I");
        check(env);
        jbyteArray buffer = env->NewByteArray(chunkBytes);
        check(env);
        fatOf(f)->add(utf8(env, path), utf8(env, name), [&](char* b, int64_t n) -> int64_t {
            const jint got = env->CallIntMethod(input, read, buffer, 0, jint(std::min<int64_t>(chunkBytes, n)));
            check(env);
            if (got <= 0) return 0;
            env->GetByteArrayRegion(buffer, 0, got, reinterpret_cast<jbyte*>(b));
            return got;
        }, size, stampOf(modified));
        env->DeleteLocalRef(buffer);
    });
}

// fatMakeFolder(fat, path, name, modified): dated as fatAdd.
extern "C" JNIEXPORT void JNICALL STORAGE(fatMakeFolder)(JNIEnv* env, jclass, jlong f, jstring path, jstring name, jlong modified) {
    guardedVoid(env, [&] { fatOf(f)->makeFolder(utf8(env, path), utf8(env, name), stampOf(modified)); });
}

// fatBatch(fat, work): work.run()'s adds and folders as one change with one commit.
extern "C" JNIEXPORT void JNICALL STORAGE(fatBatch)(JNIEnv* env, jclass, jlong f, jobject work) {
    guardedVoid(env, [&] {
        jmethodID run = env->GetMethodID(env->GetObjectClass(work), "run", "()V");
        check(env);
        fatOf(f)->batch([&] {
            env->CallVoidMethod(work, run);
            check(env);
        });
    });
}

extern "C" JNIEXPORT void JNICALL STORAGE(fatRemove)(JNIEnv* env, jclass, jlong f, jstring path) {
    guardedVoid(env, [&] { fatOf(f)->remove(utf8(env, path)); });
}

extern "C" JNIEXPORT void JNICALL STORAGE(fatMove)(JNIEnv* env, jclass, jlong f, jstring from, jstring to, jstring newName) {
    guardedVoid(env, [&] { fatOf(f)->move(utf8(env, from), utf8(env, to), utf8(env, newName)); });
}

// fatCopy(fat, from, to, newName, steps): steps.cancelled() is asked and steps.copied(bytes) told
// as the copy goes.
extern "C" JNIEXPORT void JNICALL STORAGE(fatCopy)(JNIEnv* env, jclass, jlong f, jstring from, jstring to, jstring newName,
                                                    jobject steps) {
    guardedVoid(env, [&] {
        jclass c = env->GetObjectClass(steps);
        jmethodID cancelled = env->GetMethodID(c, "cancelled", "()Z");
        check(env);
        jmethodID copied = env->GetMethodID(c, "copied", "(J)V");
        check(env);
        fatOf(f)->copy(
            utf8(env, from), utf8(env, to), utf8(env, newName),
            [&] {
                const bool stop = env->CallBooleanMethod(steps, cancelled);
                check(env);
                return stop;
            },
            [&](int64_t done) {
                env->CallVoidMethod(steps, copied, jlong(done));
                check(env);
            });
    });
}

// fatReplace(fat, victim, work): work.run() makes the new entry; the victim goes in the same commit.
extern "C" JNIEXPORT void JNICALL STORAGE(fatReplace)(JNIEnv* env, jclass, jlong f, jstring victim, jobject work) {
    guardedVoid(env, [&] {
        jmethodID run = env->GetMethodID(env->GetObjectClass(work), "run", "()V");
        check(env);
        fatOf(f)->replace(utf8(env, victim), [&] {
            env->CallVoidMethod(work, run);
            check(env);
        });
    });
}

extern "C" JNIEXPORT jlong JNICALL STORAGE(fatSizeOf)(JNIEnv* env, jclass, jlong f, jstring path) {
    return guarded(env, jlong(0), [&] { return jlong(fatOf(f)->sizeOf(utf8(env, path))); });
}

extern "C" JNIEXPORT jboolean JNICALL STORAGE(fatCopiesMatch)(JNIEnv* env, jclass, jlong f) {
    return guarded(env, jboolean(false), [&] { return jboolean(fatOf(f)->fatCopiesMatch()); });
}

// fatCheck(fat): the problems an fsck would find, as text.
extern "C" JNIEXPORT jobjectArray JNICALL STORAGE(fatCheck)(JNIEnv* env, jclass, jlong f) {
    return guarded(env, jobjectArray(nullptr), [&] {
        const auto problems = fatOf(f)->check();
        jobjectArray out = env->NewObjectArray(jsize(problems.size()), env->FindClass("java/lang/String"), nullptr);
        check(env);
        for (size_t i = 0; i < problems.size(); ++i) {
            jstring s = java(env, problems[i]);
            env->SetObjectArrayElement(out, jsize(i), s);
            env->DeleteLocalRef(s);
        }
        return out;
    });
}

extern "C" JNIEXPORT void JNICALL STORAGE(sync)(JNIEnv* env, jclass, jlong h) {
    guardedVoid(env, [&] { cardOf(h)->blocks().sync(); });
}

// checkName(name): throws FatException when FAT can't hold the name.
extern "C" JNIEXPORT void JNICALL STORAGE(checkName)(JNIEnv* env, jclass, jstring name) {
    guardedVoid(env, [&] { frondStorage::fat::checkName(utf8(env, name)); });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_ZaurusImages_nativeCollieNor(JNIEnv* env, jclass, jstring path) {
    return guarded(env, jboolean(false), [&] {
        const frondStorage::Fd file(::open(utf8(env, path).c_str(), O_RDONLY | O_CLOEXEC));
        if (file.fd < 0) return jboolean(false);
        const auto size = frondStorage::sizeOf(file.fd);
        if (size < 0) return jboolean(false);
        return jboolean(zaurusCollieImage::Matches(size_t(size), [&](uint64_t at, uint8_t* bytes, size_t count) {
            return frondStorage::readAllAt(file.fd, bytes, count, at);
        }));
    });
}

// The staged raw NAND or DBK must identify the selected model before the session is created.
extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_ZaurusImages_nativeValidNand(
        JNIEnv* env, jclass, jstring path, jstring device) {
    return guarded(env, jboolean(false), [&] {
        frondStorage::Fd file(::open(utf8(env, path).c_str(), O_RDONLY | O_CLOEXEC));
        if (file.fd < 0) return jboolean(false);
        const auto size = frondStorage::sizeOf(file.fd);
        if (size <= 0 || uint64_t(size) > spitzClamshell128DbkSize) return jboolean(false);
        return jboolean(spitzValidateNandFile(size_t(size), deviceTypeNamed5(utf8(env, device).c_str()),
            [](void* context, size_t offset, uint8_t* data, size_t length) {
                return frondStorage::readAllAt(static_cast<const frondStorage::Fd*>(context)->fd, data, length, offset);
            }, &file));
    });
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_Peripherals_change(
    JNIEnv* env, jclass, jstring device, jstring port, jstring choice, jstring current, jboolean occupied) {
    const frondPeripheral::Peripherals parts(deviceTypeNamed5(utf8(env, device).c_str()));
    const auto name = utf8(env, port);
    const auto value = utf8(env, choice);
    frondPeripheral::Change result{frondPeripheral::Availability::Absent};
    if (name == "usb-host")
        result = parts.usbHost(value, utf8(env, current), occupied);
    else if ((name == "infrared-keyboard" || name == "serial-keyboard") && (value == "on" || value == "off"))
        result = parts.keyboard(name == "infrared-keyboard", value == "on", occupied);
    else if (value.empty()) {
        for (const auto part : deviceHardwareAll5)
            if (name == deviceHardwareName5(part)) result = parts.port(part, occupied);
    }
    return result ? env->NewStringUTF(result.command) : nullptr;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_Peripherals_usbChoices(
    JNIEnv* env, jclass, jstring device, jstring current, jboolean cable) {
    const frondPeripheral::Peripherals parts(deviceTypeNamed5(utf8(env, device).c_str()));
    std::string result;
    for (const char* name : parts.usbChoices(utf8(env, current), cable)) {
        if (!result.empty()) result += ' ';
        result += name;
    }
    return env->NewStringUTF(result.c_str());
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_Peripherals_card(
    JNIEnv* env, jclass, jstring device, jstring name, jboolean insert, jstring modem, jstring ethernet,
    jstring waveLan, jstring gsm, jboolean storageBusy, jstring camera, jboolean storageKnown) {
    const frondPeripheral::Peripherals parts(deviceTypeNamed5(utf8(env, device).c_str()));
    const auto result = parts.card(utf8(env, name),
        {utf8(env, modem), utf8(env, ethernet), utf8(env, waveLan), utf8(env, gsm), bool(storageBusy),
         utf8(env, camera), bool(storageKnown)}, insert);
    return result ? env->NewStringUTF(result.command) : nullptr;
}

#define MACHINE(method) Java_com_rm_frond_MachineStore_##method

namespace {
std::vector<std::string> machineNames(JNIEnv* env, jobjectArray names) {
    std::vector<std::string> result;
    const jsize count = env->GetArrayLength(names);
    for (jsize i = 0; i < count; ++i) {
        auto value = static_cast<jstring>(env->GetObjectArrayElement(names, i));
        check(env);
        result.push_back(utf8(env, value));
        env->DeleteLocalRef(value);
    }
    return result;
}
}

extern "C" JNIEXPORT jlong JNICALL MACHINE(faxLimit)(JNIEnv* env, jclass, jstring relative) {
    return guarded(env, jlong(0), [&] { return jlong(frondMachine::faxLimit(utf8(env, relative))); });
}

extern "C" JNIEXPORT jlong JNICALL MACHINE(geosLimit)(JNIEnv* env, jclass, jstring device, jstring relative,
                                                      jboolean unsavedDuplicate) {
    return guarded(env, jlong(0), [&] {
        return jlong(frondMachine::geosLimit(utf8(env, device), utf8(env, relative), unsavedDuplicate));
    });
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(geosFile)(JNIEnv* env, jclass, jstring folder, jstring device,
                                                        jstring relative, jboolean unsavedDuplicate) {
    return guarded(env, jboolean(false), [&] {
        return jboolean(frondMachine::geosFile(std::filesystem::u8path(utf8(env, folder)), utf8(env, device),
                                               utf8(env, relative), unsavedDuplicate));
    });
}

extern "C" JNIEXPORT jstring JNICALL MACHINE(freeName)(JNIEnv* env, jclass, jstring base,
                                                       jboolean duplicate, jobjectArray names) {
    return guarded(env, jstring(nullptr), [&] {
        const auto list = machineNames(env, names);
        const std::unordered_set<std::string> used(list.begin(), list.end());
        return java(env, frondMachine::freeName(utf8(env, base), duplicate,
            [&](const std::string& name) { return used.count(name); }));
    });
}

extern "C" JNIEXPORT jint JNICALL MACHINE(checkImport)(JNIEnv*, jclass, jlong magic, jlong version, jboolean known) {
    return static_cast<jint>(frondMachine::checkImport(magic, version, known));
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(ignored)(JNIEnv* env, jclass, jstring name) {
    return guarded(env, jboolean(false), [&] { return jboolean(frondMachine::ignored(utf8(env, name))); });
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(packable)(JNIEnv* env, jclass, jstring name) {
    return guarded(env, jboolean(false), [&] { return jboolean(frondMachine::packable(utf8(env, name), true)); });
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(canExport)(JNIEnv*, jclass, jboolean locked, jboolean disk,
                                                        jboolean sibo, jboolean linked) {
    return frondMachine::canExport(locked, disk, sibo, linked);
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(publish)(JNIEnv* env, jclass, jstring source, jstring target,
                                                      jobjectArray names) {
    return guarded(env, jboolean(false), [&] {
        frondMachine::Moves moves;
        for (const auto& name : machineNames(env, names)) moves.emplace_back(name, name);
        return jboolean(frondMachine::publish(utf8(env, source), utf8(env, target), moves));
    });
}

extern "C" JNIEXPORT jboolean JNICALL MACHINE(removeContents)(JNIEnv* env, jclass, jstring dir, jstring lock) {
    return guarded(env, jboolean(false), [&] {
        return jboolean(frondMachine::removeContents(utf8(env, dir), utf8(env, lock)));
    });
}
extern "C" JNIEXPORT jboolean JNICALL MACHINE(reserve)(JNIEnv* env, jclass, jstring root, jstring id) {
    return guarded(env, jboolean(false), [&] { return jboolean(frondMachine::reserve(utf8(env, root), utf8(env, id))); });
}

extern "C" JNIEXPORT jint JNICALL MACHINE(duplicateCards)(JNIEnv*, jclass, jint choice, jboolean hasCard,
                                                         jboolean linkAway) {
    using frondMachine::Cards;
    if (choice < 0 || choice > static_cast<jint>(Cards::None)) return static_cast<jint>(Cards::Missing);
    return static_cast<jint>(frondMachine::duplicateCards(static_cast<Cards>(choice), hasCard, linkAway));
}
#undef MACHINE

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_be300(
    JNIEnv* env, jclass, jstring boot, jstring nand) {
    return guarded(env, jboolean(false), [&] {
        return jboolean(be300Image::acceptsFiles(utf8(env, boot), utf8(env, nand)));
    });
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_FirmwareStore_primary(
    JNIEnv* env, jclass, jstring id) {
    return guarded(env, jstring(nullptr), [&] {
        return java(env, frondImages::layout(deviceTypeNamed5(utf8(env, id).c_str())).primary);
    });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_required(
    JNIEnv* env, jclass, jstring id) {
    return guarded(env, jboolean(false), [&] {
        const auto layout = frondImages::layout(deviceTypeNamed5(utf8(env, id).c_str()));
        return jboolean(layout.nand == frondImages::Companion::Required);
    });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_install(
    JNIEnv* env, jclass, jstring id, jstring folder, jboolean keep, jboolean nand, jboolean marker) {
    return guarded(env, jboolean(false), [&] {
        const auto type = deviceTypeNamed5(utf8(env, id).c_str());
        return jboolean(type != deviceTypeInvalid && frondImages::install(std::filesystem::u8path(utf8(env, folder)),
            frondImages::layout(type), ".new", keep, nand, marker));
    });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_recover(
    JNIEnv* env, jclass, jobjectArray targets) {
    return guarded(env, jboolean(false), [&] {
        std::vector<std::filesystem::path> paths;
        for (const auto& path : machineNames(env, targets)) paths.push_back(std::filesystem::u8path(path));
        return jboolean(frondImages::recover(paths));
    });
}

namespace {
using frondImages::RitaSet;
RitaSet::Family ritaFamily(JNIEnv* env, jstring cohort) {
    const auto name = utf8(env, cohort);
    if (name == "nokia-e90-flash") return RitaSet::Family::E90;
    return name == "nokia-s80-flash" ? RitaSet::Family::S80 : RitaSet::Family::PSeries;
}
}

extern "C" JNIEXPORT jlong JNICALL Java_com_rm_frond_FirmwareStore_ritaLimit(
    JNIEnv* env, jclass, jstring cohort) {
    return RitaSet::limit(ritaFamily(env, cohort));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_FirmwareStore_ritaActive(
    JNIEnv* env, jclass, jstring folder, jstring cohort) {
    return guarded(env, jstring(nullptr), [&] {
        const auto name = RitaSet::active(std::filesystem::u8path(utf8(env, folder)), ritaFamily(env, cohort));
        return name.empty() ? jstring(nullptr) : java(env, name);
    });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_ritaActivate(
    JNIEnv* env, jclass, jstring folder, jstring name, jstring cohort) {
    return guarded(env, jboolean(false), [&] {
        return jboolean(RitaSet::activate(std::filesystem::u8path(utf8(env, folder)), utf8(env, name), ritaFamily(env, cohort)));
    });
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_FirmwareStore_ritaRemove(
    JNIEnv* env, jclass, jstring folder) {
    return guarded(env, jboolean(false), [&] {
        return jboolean(RitaSet::remove(std::filesystem::u8path(utf8(env, folder))));
    });
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_MachineControl_nativeRequest(
    JNIEnv* env, jobject, jstring device, jint action, jboolean on, jstring value) {
    using namespace frondControl;
    if (action < 0 || action > int(Action::BatterySet)) return nullptr;
    const auto id = utf8(env, device);
    if (id.find('\0') != id.npos) return nullptr;
    const auto control = MachineControl(deviceTypeNamed5(id.c_str()));
    const auto request = control.request(Action(action), on, utf8(env, value));
    if (request.result == Result::Invalid) return env->NewStringUTF("");
    if (!request) return nullptr;
    // The argument may itself contain replay lines. Split only after the command.
    return java(env, std::string(request.destructive ? "!" : "+") + request.command + "\n" + request.argument);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_MachineControl_battery(
    JNIEnv* env, jobject, jstring mode, jint level, jboolean charging, jint host, jboolean plugged, jboolean canCharge) {
    return java(env, frondControl::MachineControl::battery(utf8(env, mode), level, charging, host, plugged, canCharge));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_MachineControl_externalPowerLabel(
    JNIEnv* env, jobject, jstring device) {
    return frondControl::MachineControl(deviceTypeNamed5(utf8(env, device).c_str())).externalPowerLabel();
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_MachineControl_batteryFlags(
    JNIEnv* env, jobject, jstring reply) {
    const auto state = frondControl::MachineControl::batteryState(utf8(env, reply));
    return (state.supported ? 1 : 0) | (state.charging ? 2 : 0);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_MachineControl_screenshotName(
    JNIEnv* env, jobject, jstring machine, jstring stamp) {
    const auto name = frondControl::MachineControl::screenshotName(utf8(env, machine), utf8(env, stamp));
    return name.empty() ? nullptr : java(env, name);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_ConnectionRoute_command(
    JNIEnv* env, jclass, jstring device, jstring port, jstring scheme, jboolean occupied) {
    using namespace frondConnection;
    const Connections connections(deviceTypeNamed5(utf8(env, device).c_str()));
    const auto name = utf8(env, port);
    for (auto part : deviceHardwareAll5) {
        if (name != deviceHardwareName5(part)) continue;
        const auto route = connections.route(part, utf8(env, scheme), occupied);
        if (route.result == Result::Ready) return env->NewStringUTF(route.command);
        break;
    }
    return nullptr;
}

// One link engine attachment per port in the emulator process.
static frondConnection::PortOwner* hubPort(JNIEnv* env, jstring key) {
    static frondConnection::PortOwner serial, infrared, bluetooth;
    const auto port = utf8(env, key);
    if (port == "ir") return &infrared;
    if (port == "serial") return &serial;
    if (port == "bt") return &bluetooth;
    return nullptr;
}

extern "C" JNIEXPORT jlong JNICALL Java_com_rm_frond_ConnectionRoute_claim(JNIEnv* env, jclass, jstring key) {
    auto* owner = hubPort(env, key);
    return owner ? owner->claim(0).generation : 0;
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_ConnectionRoute_current(
    JNIEnv* env, jclass, jstring key, jlong generation) {
    auto* owner = hubPort(env, key);
    return owner && owner->check(generation) == frondConnection::Result::Ready;
}

extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_ConnectionRoute_release(
    JNIEnv* env, jclass, jstring key, jlong generation) {
    if (auto* owner = hubPort(env, key)) owner->release(generation);
}

extern "C" JNIEXPORT jlong JNICALL Java_com_rm_frond_LocationSource_remaining(
    JNIEnv*, jobject, jdouble latitude, jdouble longitude, jlong sample, jlong now) {
    return frondLocation::remaining(latitude, longitude, sample, now, 15000);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_LocationSource_listen(
    JNIEnv*, jobject, jboolean host, jboolean foreground, jboolean permitted) {
    using namespace frondLocation;
    return listen(host ? Source::Host : Source::Off, foreground, permitted);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_LocationSource_argument(
    JNIEnv* env, jobject, jboolean host, jstring value) {
    using namespace frondLocation;
    const auto result = argument(host ? Source::Host : Source::Manual, utf8(env, value));
    return result.empty() ? nullptr : java(env, result);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_LocationSource_command(
    JNIEnv* env, jobject, jint receiver) {
    using namespace frondLocation;
    if (receiver < 0 || receiver > int(Receiver::Serial)) return nullptr;
    return java(env, command(Receiver(receiver)));
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_HostAudio_flags(JNIEnv* env, jobject, jstring device) {
    const frondAudio::HostAudio audio(deviceTypeNamed5(utf8(env, device).c_str()));
    return (audio.speaker ? 1 : 0) | (audio.microphone ? 2 : 0) | (audio.headphones ? 4 : 0) |
           (audio.refused ? 8 : 0) | (audio.lowLatency(false) ? 16 : 0);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_HostAudio_jack(JNIEnv* env, jobject, jstring device) {
    const frondAudio::HostAudio audio(deviceTypeNamed5(utf8(env, device).c_str()));
    return java(env, audio.jack(true));
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_HostAudio_option(JNIEnv* env, jobject, jboolean qualified) {
    return java(env, frondAudio::HostAudio::option(qualified));
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_HostAudio_speakerphone(JNIEnv*, jobject) {
    return frondAudio::HostAudio::speakerphone;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_HostSensors_temperatureArgument(JNIEnv* env, jobject, jstring value) {
    return java(env, frondSensors::temperatureArgument(utf8(env, value)));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_HostSensors_supports(JNIEnv* env, jobject, jstring id, jstring command) {
    return frondSensors::HostSensors(deviceTypeNamed5(utf8(env, id).c_str())).supports(utf8(env, command));
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_HostInput_flags(JNIEnv* env, jobject, jstring id) {
    const frondInput::HostInput input(deviceTypeNamed5(utf8(env, id).c_str()));
    return input.keyboard | (input.serialKeyboard << 1) | (input.infraredKeyboard << 2) |
           (input.gamepad << 3) | (input.analogue << 4) | (input.androidRemote << 5) | (input.menuKey << 6);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_rm_frond_HostInput_buttons(JNIEnv* env, jobject, jstring id) {
    const int type = deviceTypeNamed5(utf8(env, id).c_str());
    const auto* p = deviceProfile5(type);
    if (!p) return java(env, "");
    const frondInput::HostInput input(*p);
    // A null override keeps the frontend strip, including a customised layout.
    return input.layout ? java(env, input.layout) : nullptr;
}

extern "C" JNIEXPORT jint JNICALL Java_com_rm_frond_HostNotifications_flags(JNIEnv* env, jobject, jstring id) {
    const frondNotifications::HostNotifications profile(deviceTypeNamed5(utf8(env, id).c_str()));
    return (profile.colours << 1) | profile.motor();
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_HostNotifications_active(JNIEnv*, jobject, jboolean requested,
                                                                              jboolean enabled, jboolean foreground) {
    return frondNotifications::HostNotifications::active(requested, enabled, foreground);
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_HostNotifications_update(JNIEnv*, jobject, jlong last, jlong newest) {
    return frondNotifications::Incoming{last}.update(newest);
}
