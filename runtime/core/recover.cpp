#include "runtime.h"
#include "menu/ui.h"
#include "os/crash.h"
#include "os/os.h"
#include "words.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <set>
#include <thread>

void latte_stats(uint32_t* flips, uint32_t* draws);

namespace {
constexpr int kFrozen = 40, kLeaving = 20;

std::atomic<unsigned long> g_guard_thread{0};

void guard() {
    g_guard_thread = os::thread_id();
    uint32_t before = 0;
    int still = 0, leaving = 0;
    for (;;) {
        const auto t = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (std::chrono::steady_clock::now() - t > std::chrono::seconds(3) || crash_debugged()) continue;
        if (g_quit) {
            if (++leaving < kLeaving) continue;
            logf("exit: something did not finish, closing anyway");
            platform_relaunch_if_asked();
            exit_process(0);
        }
        uint32_t frames = 0, draws = 0;
        latte_stats(&frames, &draws);
        if (!boot_loading_done() || !frames || frames != before || !platform_window_shown()) {
            before = frames;
            still = 0;
            continue;
        }
        if (++still != kFrozen) continue;
        logf("no picture for %d seconds, the game is frozen", kFrozen);
        std::thread(threads_dump).detach();
    }
}
}

void recover_start() {
    crash_open();
    if (g_cfg.headless || g_cfg.prepare_only || g_cfg.seconds > 0 || crash_debugged()) return;
    recover_thread();
    std::thread(guard).detach();
}

void recover_stop(const char* why) {
    crash_keep_log();
    if (!g_cfg.headless && !getenv("SHEIKAH_HIDDEN")) os::message(tr(why), true);
    crash_stop();
}

void recover_uncaught() {
    std::string what = "unknown";
    if (const std::exception_ptr e = std::current_exception()) {
        try { std::rethrow_exception(e); }
        catch (const std::exception& x) { what = x.what(); }
        catch (...) {}
    }
    logf("CRASH: %s", what.c_str());
    recover_stop(what.c_str());
}

bool recover_first(uint64_t place) {
    static std::mutex mtx;
    static std::set<uint64_t> seen;
    std::lock_guard lk(mtx);
    return seen.size() < 64 && seen.insert(place).second;
}

void recover_assert(void* place) {
    if (recover_first((uint64_t)place))
        logf("warning: a check failed at +%llX, going on", (unsigned long long)crash_place(place));
}

void recover_test(const std::string& kind) {
    logf("crash: test \"%s\"", kind.c_str());
    if (kind == "read") {
        *(volatile int*)8 = 1;
    } else if (kind == "throw") {
        throw std::runtime_error("test");
    } else if (kind == "heap") {
        crash_test_heap();
    } else if (kind == "fail") {
        crash_test_fail();
    } else if (kind == "stack") {
        std::thread([] {
            recover_thread();
            struct Deep { static int go(int n) { volatile char b[4096]; b[n & 4095] = (char)n; return go(n + 1) + b[n & 4095]; } };
            Deep::go(0);
        }).join();
    } else if (kind == "hang") {
        crash_test_hang(g_guard_thread);
    }
}
