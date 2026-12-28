// SPDX-License-Identifier: BSL-1.0
//
// No signal may be lost, however early it comes. The test runs itself as the process that gets it:
//   interrupt_test at-once | soon | wait
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "check.h"
#include "interrupt.h"

namespace {

constexpr double kWait = 5;  // seconds; it is lost if it has not come by then

int child(const char *how, int number) {
    std::thread sender;
    if (std::strcmp(how, "soon") == 0)
        sender = std::thread([number] { kill(getpid(), number); });
    Interrupt interrupt;
    if (std::strcmp(how, "at-once") == 0) kill(getpid(), number);
    const bool came = interrupt.wait(kWait);
    if (sender.joinable()) sender.join();
    return came ? 0 : 1;
}

// Whether the child ended by the signal: before there is an Interrupt the signal just kills it.
bool ends(const char *program, const char *how, int number, int microseconds) {
    char signal_text[12];
    std::snprintf(signal_text, sizeof signal_text, "%d", number);
    char *arguments[] = {const_cast<char *>(program), const_cast<char *>(how), signal_text, nullptr};
    char *environment[] = {nullptr};
    pid_t process = 0;
    CHECK(posix_spawn(&process, program, nullptr, nullptr, arguments, environment) == 0);
    if (std::strcmp(how, "wait") == 0) {
        usleep(static_cast<useconds_t>(microseconds));
        CHECK(kill(process, number) == 0);
    }
    int status = 0;
    CHECK(waitpid(process, &status, 0) == process);
    const bool killed = WIFSIGNALED(status) && WTERMSIG(status) == number;
    return killed ? std::strcmp(how, "at-once") != 0 : WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc == 3) return child(argv[1], std::atoi(argv[2]));
    std::atomic<int> next{0}, lost{0};
    std::vector<std::thread> threads;
    constexpr int kRounds = 300;
    for (int i = 0; i < 4; i++)
        threads.emplace_back([&] {
            for (int round = next++; round < kRounds; round = next++) {
                const char *const how = round % 3 == 0 ? "at-once" : round % 3 == 1 ? "soon" : "wait";
                // Up to well after the start of the process.
                if (!ends(argv[0], how, round % 2 ? SIGTERM : SIGINT, round * 400)) {
                    std::fprintf(stderr, "lost: %s, round %d\n", how, round);
                    lost++;
                }
            }
        });
    for (std::thread &thread : threads) thread.join();
    std::printf("%d of %d signals lost\n", lost.load(), kRounds);
    CHECK(lost == 0);
    return 0;
}
