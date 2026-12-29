#ifndef _WIN32
#include "core/runtime.h"
#include "crash.h"
#include "os.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <fstream>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#else
#include <sys/syscall.h>
#include <ucontext.h>
#endif

namespace {
constexpr int kStopped = 134;
constexpr size_t kReserve = 0x100000000ull + 0x10000, kSignalStack = 256 * 1024;
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};

std::string g_log, g_kept;

const char* signal_name(int s) {
    switch (s) {
        case SIGSEGV: return "SIGSEGV";
        case SIGBUS: return "SIGBUS";
        case SIGILL: return "SIGILL";
        case SIGFPE: return "SIGFPE";
        case SIGTRAP: return "SIGTRAP";
        case SIGABRT: return "SIGABRT";
    }
    return "signal";
}

uint64_t place_of(void* context) {
    const auto* c = (const ucontext_t*)context;
#if defined(__APPLE__) && defined(__aarch64__)
    return (uint64_t)__darwin_arm_thread_state64_get_pc(c->uc_mcontext->__ss);
#elif defined(__APPLE__)
    return c->uc_mcontext->__ss.__rip;
#elif defined(__aarch64__)
    return c->uc_mcontext.pc;
#else
    return (uint64_t)c->uc_mcontext.gregs[REG_RIP];
#endif
}

void describe(uint64_t a) {
    Dl_info in{};
    if (!dladdr((void*)a, &in) || !in.dli_fname) {
        logf("  %016llX", (unsigned long long)a);
        return;
    }
    const char* name = strrchr(in.dli_fname, '/');
    logf("  %016llX  %s+%llX", (unsigned long long)a, name ? name + 1 : in.dli_fname, (unsigned long long)(a - (uint64_t)in.dli_fbase));
}

void on_crash(int s, siginfo_t* about, void* context) {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) for (;;) pause();
    signal(SIGALRM, SIG_DFL);
    alarm(5);
    const uint64_t at = place_of(context), touched = (uint64_t)about->si_addr;
    logf("CRASH: %s at %016llX (thread %lu)", signal_name(s), (unsigned long long)at, os::thread_id());
    if (s == SIGSEGV || s == SIGBUS)
        logf("  address %016llX (guest %08llX)", (unsigned long long)touched, (unsigned long long)(touched - (uint64_t)g_mem));
    describe(at);
    void* calls[48];
    const int n = backtrace(calls, (int)std::size(calls));
    for (int i = 1; i < n; i++)
        if ((uint64_t)calls[i] != at) describe((uint64_t)calls[i]);
    if (PPCContext* ctx = cur_ctx()) {
        logf("  guest lr=%08X ctr=%08X r3=%08X r12=%08X", ctx->lr, ctx->ctr, ctx->r[3], ctx->r[12]);
        ppc_backtrace(*ctx);
    }
    crash_keep_log();
    _exit(kStopped);
}

void catch_crashes() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    void* ready[1];
    backtrace(ready, 1);
    struct sigaction act{};
    act.sa_sigaction = on_crash;
    act.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&act.sa_mask);
    for (const int s : kSignals) sigaddset(&act.sa_mask, s);
    for (const int s : kSignals) sigaction(s, &act, nullptr);
}

struct SignalStack {
    void* at = MAP_FAILED;

    void use() {
        if (at != MAP_FAILED) return;
        at = mmap(nullptr, kSignalStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (at == MAP_FAILED) return;
        stack_t s{};
        s.ss_sp = at;
        s.ss_size = kSignalStack;
        if (sigaltstack(&s, nullptr)) {
            munmap(at, kSignalStack);
            at = MAP_FAILED;
        }
    }
    ~SignalStack() {
        if (at == MAP_FAILED) return;
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        off.ss_size = kSignalStack;
        if (!sigaltstack(&off, nullptr)) munmap(at, kSignalStack);
        at = MAP_FAILED;
    }
};
thread_local SignalStack t_stack;

}

void mem_init() {
    catch_crashes();
#ifdef MAP_FIXED_NOREPLACE
    constexpr int kFixed = MAP_FIXED_NOREPLACE;
#else
    constexpr int kFixed = 0;
#endif
    void* got = mmap(g_mem, kReserve, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | kFixed, -1, 0);
    if (got == (void*)g_mem) return;
    const int why = errno;
    if (got != MAP_FAILED) munmap(got, kReserve);
    fatalf("could not reserve 4 GiB of address space for the guest at %p (%s)", (void*)g_mem, got == MAP_FAILED ? strerror(why) : "the place is taken");
}

void mem_commit(uint32_t, uint32_t) {}

bool crash_debugged() {
#ifdef __APPLE__
    kinfo_proc about{};
    size_t n = sizeof about;
    int what[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    return !sysctl(what, 4, &about, &n, nullptr, 0) && (about.kp_proc.p_flag & P_TRACED);
#else
    std::ifstream f("/proc/self/status");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("TracerPid:", 0) == 0) return atoi(line.c_str() + 10) != 0;
    return false;
#endif
}

void crash_end(int code) { _exit(code); }

void crash_stop() {
    crash_keep_log();
    _exit(kStopped);
}

uint64_t crash_place(void* address) {
    Dl_info in{};
    return dladdr(address, &in) ? (uint64_t)address - (uint64_t)in.dli_fbase : (uint64_t)address;
}

void recover_thread() {
    catch_crashes();
    t_stack.use();
}

void crash_open() {
    g_log = (g_cfg.user_root / "runtime.log").string();
    g_kept = (g_cfg.user_root / "crash.log").string();
}

void crash_keep_log() {
    if (g_log.empty()) return;
    const int from = open(g_log.c_str(), O_RDONLY | O_CLOEXEC), to = open(g_kept.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    char part[4096];
    for (ssize_t n; from >= 0 && to >= 0 && (n = read(from, part, sizeof part)) > 0;)
        if (write(to, part, (size_t)n) != n) break;
    if (from >= 0) close(from);
    if (to >= 0) close(to);
}

void crash_test_heap() { abort(); }
void crash_test_fail() { __builtin_trap(); }

#ifdef __APPLE__
void crash_test_hang(unsigned long keep) {
    thread_act_array_t all = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &all, &count) != KERN_SUCCESS) return;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        thread_identifier_info_data_t about{};
        mach_msg_type_number_t n = THREAD_IDENTIFIER_INFO_COUNT;
        if (thread_info(all[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&about, &n) == KERN_SUCCESS && about.thread_id != keep && about.thread_id != os::thread_id())
            thread_suspend(all[i]);
    }
}
#else
void crash_test_hang(unsigned long keep) {
    struct sigaction stop{};
    stop.sa_handler = [](int) { for (;;) pause(); };
    sigfillset(&stop.sa_mask);
    sigaction(SIGUSR2, &stop, nullptr);
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc/self/task", ec)) {
        const unsigned long id = strtoul(e.path().filename().c_str(), nullptr, 10);
        if (id && id != keep && id != os::thread_id()) syscall(SYS_tgkill, getpid(), (pid_t)id, SIGUSR2);
    }
}
#endif
#endif
