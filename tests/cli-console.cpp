// The core's console (core/src/common/Cli.cpp): stdin that runs out without a terminal leaves the machine
// running, and Stop returns while a command waits for a guest loop that has already gone.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <thread>
#include <unistd.h>

#include "Cli.h"

using namespace std::chrono_literals;

// Checks that run in every build, since some of them do the work (dup2, write).
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed: %s\n", #x); std::abort(); } } while (0)

int main() {
    alarm(20);  // a hang fails the test
    const int devnull = open("/dev/null", O_RDONLY);
    CHECK(devnull >= 0 && dup2(devnull, STDIN_FILENO) == STDIN_FILENO);
    close(devnull);
    CHECK(!isatty(STDIN_FILENO));

    // End of input from /dev/null: no quit for the guest loop to run.
    cli::Start({});
    for (int i = 0; i < 60; ++i) {
        CHECK(!cli::Execute(nullptr));
        std::this_thread::sleep_for(5ms);
    }
    cli::Stop();

    // A scripted command waits for a guest loop that never runs it; Stop still ends the console.
    char script[] = "/tmp/frond-cli-console-XXXXXX";
    const int fd = mkstemp(script);
    CHECK(fd >= 0 && write(fd, "help\n", 5) == 5);
    close(fd);
    cli::Start(std::string(script));
    std::this_thread::sleep_for(200ms);
    cli::Stop();
    unlink(script);

    std::puts("cli console: ok");
    return 0;
}
