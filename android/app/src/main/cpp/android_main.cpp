// Android entry point. SDL calls SDL_main on its own thread with the arguments from
// FrondActivity.getArguments(). This sends stdout and stderr to logcat and to files/core.log,
// moves the process into app storage and runs the desktop front end's main().
#include <SDL.h>
#include "Camera.h"
#include <android/log.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

// libmain.so only: libmain68k.so has no input trace.
#if __has_include("input_trace.h")
#define FROND_HAS_INPUT_TRACE 1
#include "input_trace.h"
#endif
#if __has_include("SdlEventHandler.h")
#define FROND_HAS_SDL_EVENTS 1
#include "SdlEventHandler.h"
#endif

int frond_core_main(int argc, char** argv);
// libmain68k.so only (WebFetcherJni.cpp): the Treo Blazer's web fetcher.
extern "C" void frondInstallWebFetcher() __attribute__((weak));

#define LOG(...) logFormat(__VA_ARGS__)

namespace {
    int stdioPipe[2] = {-1, -1};
    std::thread stdioThread;

    // The core's output for this run, for the app's log screen. Started fresh on each run; past
    // LOG_LIMIT bytes it moves to core.log.1, so the two files hold at most twice that.
    constexpr long LOG_LIMIT = 256 * 1024;
    std::mutex logMutex;
    std::string logPath;
    FILE* logFile = nullptr;

    void openLog(const std::string& folder) {
        std::lock_guard<std::mutex> lock(logMutex);
        logPath = folder + "/core.log";
        std::remove((logPath + ".1").c_str());
        logFile = std::fopen(logPath.c_str(), "w");
    }

    // One line to logcat and the log file. Called from the stdio thread and SDL's thread.
    void logLine(const char* text) {
        __android_log_write(ANDROID_LOG_INFO, "Frond", text);
        std::lock_guard<std::mutex> lock(logMutex);
        if (!logFile) return;
        std::fputs(text, logFile);
        std::fputc('\n', logFile);
        std::fflush(logFile);
        if (std::ftell(logFile) < LOG_LIMIT) return;
        std::fclose(logFile);
        std::rename(logPath.c_str(), (logPath + ".1").c_str());
        logFile = std::fopen(logPath.c_str(), "w");
    }

    __attribute__((format(printf, 1, 2))) void logFormat(const char* format, ...) {
        char text[2048];
        va_list args;
        va_start(args, format);
        std::vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        logLine(text);
    }

    // Android drops stdout and stderr, so copy each line of both to logcat.
    void redirectStdio() {
        if (stdioPipe[0] >= 0 || pipe(stdioPipe) != 0) return;
        setvbuf(stdout, nullptr, _IOLBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        dup2(stdioPipe[1], STDOUT_FILENO);
        dup2(stdioPipe[1], STDERR_FILENO);
        stdioThread = std::thread([] {
            std::string line;
            char buffer[512];
            ssize_t got;
            while ((got = read(stdioPipe[0], buffer, sizeof(buffer))) > 0) {
                for (ssize_t i = 0; i < got; ++i) {
                    if (buffer[i] != '\n') {
                        line += buffer[i];
                        continue;
                    }
                    logLine(line.c_str());
                    line.clear();
                }
            }
        });
        stdioThread.detach();
    }

    // The core has no notion of app storage: give it a cwd, HOME and TMPDIR there.
    void enterAppStorage() {
        const char* files = SDL_AndroidGetInternalStoragePath();
        if (!files) {
            LOG("no internal storage path: %s", SDL_GetError());
            return;
        }
        const std::string home = files;
        openLog(home);
        const std::string tmp = home + "/tmp";
        mkdir(tmp.c_str(), 0700);
        if (chdir(home.c_str()) != 0) LOG("chdir %s failed", home.c_str());
        setenv("HOME", home.c_str(), 1);
        setenv("TMPDIR", tmp.c_str(), 1);
        LOG("storage: cwd and HOME %s, TMPDIR %s", home.c_str(), tmp.c_str());
    }
}  // namespace

extern "C" int SDL_main(int argc, char** argv) {
    enterAppStorage();
    redirectStdio();
    std::string line;
    for (int i = 1; i < argc; ++i) line += std::string(" ") + argv[i];
    LOG("starting core:%s", line.c_str());
    if (frondInstallWebFetcher) frondInstallWebFetcher();
    const int status = frond_core_main(argc, argv);
    std::fflush(stdout);
    LOG("core exited with %d", status);
    return status;
}

// Controller presses from FrondActivity, on the Android UI thread. They go into SDL's queue as key
// events with no scancode, so the core's SdlEventHandler maps them by keycode alone to the Palm's
// hardware buttons and never to the infrared keyboard. SDL_PushEvent is thread-safe.
extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_PalmButtons_push(JNIEnv*, jclass, jint keycode, jboolean down) {
    SDL_Event event{};
    event.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.timestamp = SDL_GetTicks();
    event.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    event.key.keysym.scancode = SDL_SCANCODE_UNKNOWN;
    event.key.keysym.sym = keycode;
    SDL_PushEvent(&event);
}

// The same for the keys the core maps to the CLIE game controller while it's plugged in: the scancode is set so
// SdlEventHandler maps it with clieGamepadHostKey.
extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_PalmButtons_pushScancode(JNIEnv*, jclass, jint scancode, jboolean down) {
    SDL_Event event{};
    event.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.timestamp = SDL_GetTicks();
    event.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    event.key.keysym.scancode = SDL_Scancode(scancode);
    event.key.keysym.sym = SDL_GetKeyFromScancode(SDL_Scancode(scancode));
    event.key.keysym.mod = KMOD_RESERVED;  // SdlEventHandler drops these while the pad is detached
    SDL_PushEvent(&event);
}

// The Zodiac's game controllers from FrondActivity (ZodiacPad.kt), on the Android UI thread. They go
// into SDL's queue as game controller events for SdlEventHandler, which maps them as the desktop does.
// which is the Android input device id.
extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_ZodiacPad_pushButton(JNIEnv*, jclass, jint which, jint button, jboolean down) {
    SDL_Event event{};
    event.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    event.cbutton.timestamp = SDL_GetTicks();
    event.cbutton.which = which;
    event.cbutton.button = Uint8(button);
    event.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    SDL_PushEvent(&event);
}

extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_ZodiacPad_pushAxis(JNIEnv*, jclass, jint which, jint axis, jint value) {
    SDL_Event event{};
    event.type = SDL_CONTROLLERAXISMOTION;
    event.caxis.timestamp = SDL_GetTicks();
    event.caxis.which = which;
    event.caxis.axis = Uint8(axis);
    event.caxis.value = Sint16(value);
    SDL_PushEvent(&event);
}

#ifdef FROND_HAS_SDL_EVENTS
// SDL reports a cancelled Android touch as FINGERUP. Queue the cancellation before it.
extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_FrondActivity_cancelSliderTouch(JNIEnv*, jobject) {
    SDL_Event event{};
    event.type = SDL_USEREVENT;
    event.user.code = SdlEventHandler::sliderTouchCancelled;
    SDL_PushEvent(&event);
}
#endif

#ifdef FROND_HAS_INPUT_TRACE
// Input trace (input_trace.h), from InputTrace.kt on the UI thread: an Android input event as the activity
// got it, with its own time (CLOCK_MONOTONIC, the trace's host clock), and Choreographer's frame times.
extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_InputTrace_nativeOn(JNIEnv*, jclass) { return inputTrace::on; }

extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_InputTrace_nativeEvent(JNIEnv* env, jclass, jstring kind, jlong eventUsec,
                                                                          jint action, jint a, jint b, jint history, jlong oldestUsec) {
    if (!inputTrace::on) return;
    const char* name = env->GetStringUTFChars(kind, nullptr);
    char text[160];
    std::snprintf(text, sizeof text, "%s %d %d %d event=%lld history=%d oldest=%lld", name, int(action), int(a), int(b),
                  (long long)eventUsec, int(history), (long long)oldestUsec);
    env->ReleaseStringUTFChars(kind, name);
    inputTrace::note("android", false, text);
}

extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_InputTrace_nativeFrame(JNIEnv*, jclass, jlong frameUsec) {
    if (!inputTrace::on) return;
    char text[48];
    std::snprintf(text, sizeof text, "%lld", (long long)frameUsec);
    inputTrace::note("vsync", false, text);
}
#endif

// The core's guest thread, when the guest changes its LED or vibrate motor (AttentionState.h): tells
// FrondActivity, which drives a controller's or the phone's vibrator. The LED itself is in the core's button bar.
void frondGuestAttentionChanged(int ledColour, bool vibrate, bool lamp) {
    auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return;
    jclass type = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(type, "onGuestAttention", "(IZZ)V");
    if (method) env->CallVoidMethod(activity, method, jint(ledColour), jboolean(vibrate), jboolean(lamp));
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(activity);
}

// The core's guest thread, when the Treo lid opens or closes: tells FrondActivity, which updates the lid row.
void frondTreoLidChanged(bool open) {
    auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return;
    jclass type = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(type, "onTreoLid", "(Z)V");
    if (method) env->CallVoidMethod(activity, method, jboolean(open));
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(activity);
}

// Tells FrondActivity when the Zodiac or Zaurus turns its screen. The activity can turn to match
// when Orientation is Follow the program. 1 is portrait, 2 landscape, 3 reverse portrait, 4 reverse landscape.
void frondGuestOrientationChanged(int orientation) {
    auto* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!env || !activity) return;
    jclass type = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(type, "onGuestOrientation", "(I)V");
    if (method) env->CallVoidMethod(activity, method, jint(orientation));
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(activity);
}


// Camera2 and the selected SDL core run in this process. Copy before the producer reuses the buffer.
extern "C" JNIEXPORT jboolean JNICALL Java_com_rm_frond_CameraFrames_publish(
    JNIEnv* env, jobject, jlong id, jobject buffer, jint format, jint width, jint height,
    jint rotation, jint flags, jint size) {
    if (size <= 0 || env->GetDirectBufferCapacity(buffer) < size) return false;
    return frondCamera::live.publish(id, frondCamera::Format(format), width, height, rotation, flags,
        static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer)), size);
}

extern "C" JNIEXPORT void JNICALL Java_com_rm_frond_CameraFrames_stop(JNIEnv*, jobject, jlong id) {
    frondCamera::live.stop(id);
}
