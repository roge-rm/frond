// The Device Emulator's folder share over the Storage Access Framework: a DocumentTree whose calls go to
// ShareDocuments.kt. Mounted on SDL's thread, used on the emulation thread, which SDL attaches to the VM on its first
// call. Class and method references are cached at mount, since FindClass on a natively attached thread can't see the
// app's classes. That thread never returns to Java, so every call runs inside its own local frame.
#include <SDL.h>
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include "device_emulator_folder_doc.h"

namespace {
using deviceEmulator::DocEntry;
using deviceEmulator::DocFile;
using deviceEmulator::DocumentTree;
using deviceEmulator::FolderFs;
using Status = FolderFs::Status;

constexpr Status ok = 0, accessDenied = 5, genFailure = 31, diskFull = 112;
constexpr jint lostFlag = 0x10000;  // ShareDocuments.LOST
constexpr uint64_t epochTicks = 116444736000000000ull;  // 1970-01-01 as FILETIME.

struct Methods {
    jclass type = nullptr;  // Global reference to ShareDocuments.
    jmethodID root, list, create, rename, move, remove, open, space;
    jclass string, object;  // Global references for the out arrays.
};
Methods methods;

// On SDL's thread. False if ShareDocuments isn't there.
bool cacheMethods(JNIEnv* env) {
    if (methods.type) return true;
    jclass type = env->FindClass("com/rm/frond/ShareDocuments");
    jclass string = env->FindClass("java/lang/String");
    jclass object = env->FindClass("java/lang/Object");
    if (!type || !string || !object) {
        env->ExceptionClear();
        return false;
    }
    Methods m;
    m.root = env->GetStaticMethodID(type, "root", "(Ljava/lang/String;[Ljava/lang/String;)I");
    m.list = env->GetStaticMethodID(type, "list", "(Ljava/lang/String;Ljava/lang/String;Z[Ljava/lang/Object;)I");
    m.create = env->GetStaticMethodID(type, "create",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Z[Ljava/lang/Object;)I");
    m.rename = env->GetStaticMethodID(type, "rename",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;)I");
    m.move = env->GetStaticMethodID(type, "move",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;)I");
    m.remove = env->GetStaticMethodID(type, "remove", "(Ljava/lang/String;Ljava/lang/String;)I");
    m.open = env->GetStaticMethodID(type, "open", "(Ljava/lang/String;Ljava/lang/String;Z[I)I");
    m.space = env->GetStaticMethodID(type, "space", "(Ljava/lang/String;[J)I");
    if (env->ExceptionCheck() || !m.root || !m.list || !m.create || !m.rename || !m.move || !m.remove || !m.open ||
        !m.space) {
        env->ExceptionClear();
        return false;
    }
    m.type = static_cast<jclass>(env->NewGlobalRef(type));
    m.string = static_cast<jclass>(env->NewGlobalRef(string));
    m.object = static_cast<jclass>(env->NewGlobalRef(object));
    methods = m;
    return true;
}

// A local frame for one call; everything made inside it is freed when it ends.
class Frame {
   public:
    Frame() : env_(static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv())) {
        if (env_ && env_->PushLocalFrame(16) != 0) {
            env_->ExceptionClear();
            env_ = nullptr;
        }
    }
    ~Frame() {
        if (env_) env_->PopLocalFrame(nullptr);
    }
    JNIEnv* env() const { return env_; }

   private:
    JNIEnv* env_;
};

std::string utf(JNIEnv* env, jstring text) {
    if (!text) return {};
    const char* chars = env->GetStringUTFChars(text, nullptr);
    if (!chars) return {};
    std::string result(chars);
    env->ReleaseStringUTFChars(text, chars);
    return result;
}

std::u16string utf16(JNIEnv* env, jstring text) {
    if (!text) return {};
    const jsize length = env->GetStringLength(text);
    std::u16string result(size_t(length), u'\0');
    env->GetStringRegion(text, 0, length, reinterpret_cast<jchar*>(result.data()));
    return result;
}

uint64_t ticks(jlong ms) { return ms > 0 ? uint64_t(ms) * 10000 + epochTicks : 0; }

Status errnoStatus(int error) {
    switch (error) {
        case ENOSPC:
        case EDQUOT: return diskFull;
        case EACCES:
        case EPERM:
        case EROFS: return accessDenied;
        default: return genFailure;
    }
}

// A document's own file descriptor; closed with it.
class FdFile final : public DocFile {
   public:
    explicit FdFile(int fd) : fd_(fd) {}
    ~FdFile() override { close(fd_); }

    Status read(uint64_t at, uint8_t* data, uint32_t& count) override {
        uint32_t done = 0;
        while (done < count) {
            const ssize_t n = pread(fd_, data + done, count - done, off_t(at + done));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                count = done;
                return errnoStatus(errno);
            }
            if (n == 0) break;
            done += uint32_t(n);
        }
        count = done;
        return ok;
    }
    Status write(uint64_t at, const uint8_t* data, uint32_t& count) override {
        uint32_t done = 0;
        while (done < count) {
            const ssize_t n = pwrite(fd_, data + done, count - done, off_t(at + done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                count = done;
                return n < 0 ? errnoStatus(errno) : diskFull;
            }
            done += uint32_t(n);
        }
        return ok;
    }
    Status resize(uint64_t size) override { return ftruncate(fd_, off_t(size)) == 0 ? ok : errnoStatus(errno); }
    Status size(uint64_t& size) override {
        struct stat info {};
        if (fstat(fd_, &info) != 0) return errnoStatus(errno);
        size = uint64_t(info.st_size);
        return ok;
    }
    Status listed(uint64_t& size, uint64_t& modified) override {
        struct stat info {};
        if (fstat(fd_, &info) != 0) return errnoStatus(errno);
        if (info.st_nlink == 0) return genFailure;  // Deleted, so its name may be another file.
        size = uint64_t(info.st_size);
        modified = ticks(jlong(info.st_mtim.tv_sec) * 1000 + info.st_mtim.tv_nsec / 1000000);
        return ok;
    }
    Status setModified(uint64_t modified) override {
        if (modified < epochTicks) return genFailure;
        const uint64_t since = modified - epochTicks;
        timespec times[2] = {{0, UTIME_OMIT}, {time_t(since / 10000000), long(since % 10000000 * 100)}};
        return futimens(fd_, times) == 0 ? ok : errnoStatus(errno);
    }

   private:
    const int fd_;
};

class SafDocumentTree final : public DocumentTree {
   public:
    SafDocumentTree(std::string uri, std::string rootId) : uri_(std::move(uri)), rootId_(std::move(rootId)) {}

    Status root(std::string& id) override {
        id = rootId_;
        return ok;
    }

    Status list(const std::string& dir, std::vector<DocEntry>& entries) override {
        const auto started = std::chrono::steady_clock::now();
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jobjectArray out = env->NewObjectArray(3, methods.object, nullptr);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.list, tree(env),
            env->NewStringUTF(dir.c_str()), jboolean(dir == rootId_), out));
        if (status != ok) return status;
        auto names = static_cast<jobjectArray>(env->GetObjectArrayElement(out, 0));
        auto ids = static_cast<jobjectArray>(env->GetObjectArrayElement(out, 1));
        auto info = static_cast<jlongArray>(env->GetObjectArrayElement(out, 2));
        if (!names || !ids || !info) return failed(env);
        const jsize count = env->GetArrayLength(names);
        if (env->GetArrayLength(ids) != count || env->GetArrayLength(info) != count * 3) return genFailure;
        std::vector<jlong> numbers(size_t(count) * 3);
        if (count) env->GetLongArrayRegion(info, 0, count * 3, numbers.data());
        entries.clear();
        entries.reserve(size_t(count));
        for (jsize i = 0; i < count; ++i) {
            // Two strings per entry would fill the frame; each pair is freed as it's read.
            auto name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
            auto id = static_cast<jstring>(env->GetObjectArrayElement(ids, i));
            DocEntry entry;
            entry.name = utf16(env, name);
            entry.id = utf(env, id);
            entry.directory = numbers[size_t(i) * 3] != 0;
            entry.size = entry.directory ? 0 : uint64_t(std::max<jlong>(numbers[size_t(i) * 3 + 1], 0));
            entry.modified = ticks(numbers[size_t(i) * 3 + 2]);
            entries.push_back(std::move(entry));
            env->DeleteLocalRef(name);
            env->DeleteLocalRef(id);
        }
        if (env->ExceptionCheck()) return failed(env);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        if (ms > 250)
            __android_log_print(ANDROID_LOG_INFO, "Frond", "Folder share: listing %d entries took %lld ms",
                                int(count), static_cast<long long>(ms));
        return ok;
    }

    Status create(const std::string& parent, std::u16string_view name, bool directory, DocEntry& entry) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jobjectArray out = env->NewObjectArray(2, methods.object, nullptr);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.create, tree(env),
            env->NewStringUTF(parent.c_str()), string16(env, name), jboolean(directory), out));
        if (status != ok) return status;
        auto id = static_cast<jstring>(env->GetObjectArrayElement(out, 0));
        auto info = static_cast<jlongArray>(env->GetObjectArrayElement(out, 1));
        if (!id || !info || env->GetArrayLength(info) != 3) return failed(env);
        jlong numbers[3];
        env->GetLongArrayRegion(info, 0, 3, numbers);
        entry.name.assign(name);
        entry.id = utf(env, id);
        entry.directory = numbers[0] != 0;
        entry.size = entry.directory ? 0 : uint64_t(std::max<jlong>(numbers[1], 0));
        entry.modified = ticks(numbers[2]);
        return ok;
    }

    Status rename(const std::string& id, std::u16string_view name, std::string& newId) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jobjectArray out = env->NewObjectArray(1, methods.string, nullptr);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.rename, tree(env),
            env->NewStringUTF(id.c_str()), string16(env, name), out));
        if (status != ok) return status;
        return firstString(env, out, newId);
    }

    Status move(const std::string& id, const std::string& from, const std::string& to, std::string& newId) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jobjectArray out = env->NewObjectArray(1, methods.string, nullptr);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.move, tree(env),
            env->NewStringUTF(id.c_str()), env->NewStringUTF(from.c_str()), env->NewStringUTF(to.c_str()), out));
        if (status != ok) return status;
        return firstString(env, out, newId);
    }

    Status remove(const std::string& id) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        return call(env, env->CallStaticIntMethod(methods.type, methods.remove, tree(env),
            env->NewStringUTF(id.c_str())));
    }

    // Only a seekable regular file will do: pipes and sockets from other providers are refused.
    Status open(const std::string& id, bool write, std::unique_ptr<DocFile>& file) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jintArray out = env->NewIntArray(1);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.open, tree(env),
            env->NewStringUTF(id.c_str()), jboolean(write), out));
        if (status != ok) return status;
        jint fd = -1;
        env->GetIntArrayRegion(out, 0, 1, &fd);
        if (fd < 0) return genFailure;
        struct stat info {};
        if (lseek(fd, 0, SEEK_CUR) == -1 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
            close(fd);
            return accessDenied;
        }
        file = std::make_unique<FdFile>(fd);
        return ok;
    }

    Status space(FolderFs::Space& space) override {
        Frame frame;
        JNIEnv* env = frame.env();
        if (!env) return genFailure;
        jlongArray out = env->NewLongArray(2);
        if (!out) return failed(env);
        const Status status = call(env, env->CallStaticIntMethod(methods.type, methods.space, tree(env), out));
        if (status != ok) return status;
        jlong bytes[2];
        env->GetLongArrayRegion(out, 0, 2, bytes);
        space.available = space.free = uint64_t(std::max<jlong>(bytes[0], 0));
        space.capacity = uint64_t(std::max<jlong>(bytes[1], 0));
        return ok;
    }

    bool lost() const override { return lost_.load(std::memory_order_relaxed); }

   private:
    jstring tree(JNIEnv* env) const { return env->NewStringUTF(uri_.c_str()); }
    static jstring string16(JNIEnv* env, std::u16string_view text) {
        return env->NewString(reinterpret_cast<const jchar*>(text.data()), jsize(text.size()));
    }
    static Status failed(JNIEnv* env) {
        env->ExceptionClear();
        return genFailure;
    }
    // A status from ShareDocuments, noting when the tree has gone.
    Status call(JNIEnv* env, jint result) {
        if (env->ExceptionCheck()) return failed(env);
        if (result & lostFlag) lost_.store(true, std::memory_order_relaxed);
        return Status(result & ~lostFlag);
    }
    static Status firstString(JNIEnv* env, jobjectArray out, std::string& value) {
        auto text = static_cast<jstring>(env->GetObjectArrayElement(out, 0));
        if (!text) return failed(env);
        value = utf(env, text);
        return ok;
    }

    const std::string uri_;
    const std::string rootId_;
    std::atomic<bool> lost_{false};
};
}  // namespace

// On SDL's thread when the machine starts. Null with why set when the tree can't be reached.
std::unique_ptr<deviceEmulator::DocumentTree> androidShareTree(const std::string& uri, std::string& why) {
    auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env || !cacheMethods(env)) {
        why = "the app's document access isn't there";
        return nullptr;
    }
    Frame frame;
    if (!frame.env()) {
        why = "out of memory";
        return nullptr;
    }
    jobjectArray out = env->NewObjectArray(1, methods.string, nullptr);
    if (!out) {
        env->ExceptionClear();
        why = "out of memory";
        return nullptr;
    }
    const jint result = env->CallStaticIntMethod(methods.type, methods.root, env->NewStringUTF(uri.c_str()), out);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        why = "the folder can't be read";
        return nullptr;
    }
    const Status status = Status(result & ~lostFlag);
    auto id = static_cast<jstring>(env->GetObjectArrayElement(out, 0));
    if (status != ok || !id) {
        why = status == accessDenied ? "access was withdrawn"
            : status == 21 ? "the folder was removed"
                           : "the folder can't be read";
        return nullptr;
    }
    return std::make_unique<SafDocumentTree>(uri, utf(env, id));
}
