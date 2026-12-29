#include "core/runtime.h"
#include "core/bridge.h"
#include "menu/bench.h"
#include "os/os.h"
#include "tls.h"
#include <array>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif

std::atomic<bool> g_quit{false};

namespace {
struct HostThread {
    uint32_t guest = 0;
    PPCContext ctx{};
    uint32_t entry = 0, argc = 0, argv = 0, stack_top = 0, stack_size = 0;
    int priority = 16;
    uint32_t affinity = 7;
    bool started = false, finished = false, detached = false;
    uint32_t exit_value = 0;
    uint32_t specific[16] = {};
    std::string name;
    const char* wait_kind = nullptr;
    uint32_t wait_key = 0;
    unsigned long host_tid = 0;
    uint64_t teb = 0;
};

std::mutex g_sched;
constexpr uint32_t kCvShards = 64;
std::condition_variable g_cvs[kCvShards];
constexpr uint32_t kAlarmKey = 0xFFFFFFF0u;
std::condition_variable& cv_for(uint32_t key) { return g_cvs[((key >> 3) ^ (key >> 11)) & (kCvShards - 1)]; }
void notify(uint32_t key) { cv_for(key).notify_all(); }
std::unordered_map<uint32_t, std::unique_ptr<HostThread>> g_threads;
HostThread* self() { return (HostThread*)fast_tls()->self; }

auto g_t0 = std::chrono::steady_clock::now();
uint64_t g_tick_base = 0;

void init_context(PPCContext& c, uint32_t stack_top, uint32_t core) {
    memset(&c, 0, sizeof c);
    c.r[1] = (stack_top - 0x20) & ~0xFu;
    wr32(c.r[1], 0);
    c.r[2] = g_rpx.sda2_base;
    c.r[13] = g_rpx.sda_base;
    c.gqr[2] = 0x00040004u;
    c.gqr[3] = 0x00050005u;
    c.gqr[4] = 0x00060006u;
    c.gqr[5] = 0x00070007u;
    c.core = core;
    c.reserve_addr = 0xFFFFFFFF;
}

uint32_t core_from_affinity(uint32_t aff) {
    if (aff & 2) return 1;
    if (aff & 1) return 0;
    if (aff & 4) return 2;
    return 1;
}

void write_thread_struct(HostThread& t) {
    memcpy(g_mem + t.guest, "OSContxt", 8);
    memcpy(g_mem + t.guest + 0x320, "tHrD", 4);
    wr32(t.guest + 0x32C, (uint32_t)t.priority);
    wr32(t.guest + 0x330, (uint32_t)t.priority);
}

void thread_main(HostThread* t) {
    recover_thread();
#ifdef __x86_64__
    _mm_setcsr(_mm_getcsr() | _MM_FLUSH_ZERO_ON);
#endif
    t->host_tid = os::thread_id();
    t->teb = thread_key();
    fast_tls()->self = t;
    fast_tls()->ctx = &t->ctx;
    guest_call(t->ctx, t->entry, {t->argc, t->argv});
    std::lock_guard lk(g_sched);
    t->exit_value = t->ctx.r[3];
    t->finished = true;
    notify(t->guest);
}

HostThread* thread_for(uint32_t guest) {
    auto it = g_threads.find(guest);
    return it == g_threads.end() ? nullptr : it->second.get();
}

template <typename Pred>
void wait_until(std::unique_lock<std::mutex>& lk, const char* kind, uint32_t key, Pred pred) {
    struct Mark {
        HostThread* t = self();
        Mark(const char* k, uint32_t key) { if (t) { t->wait_key = key; t->wait_kind = k; } }
        ~Mark() { if (t) t->wait_kind = nullptr; }
    } mark(kind, key);
    while (!pred()) {
        if (g_quit) { lk.unlock(); for (;;) std::this_thread::sleep_for(std::chrono::hours(1)); }
        cv_for(key).wait_for(lk, std::chrono::milliseconds(100));
    }
}
}

#ifdef _WIN32
unsigned long g_fast_tls_index = TlsAlloc();
FastTls* fast_tls_slow() {
    auto* t = (FastTls*)TlsGetValue(g_fast_tls_index);
    if (!t) TlsSetValue(g_fast_tls_index, t = new FastTls);
    return t;
}
#else
constinit thread_local FastTls g_fast_tls;
#endif

PPCContext* cur_ctx() { return fast_tls()->ctx; }

PPCContext* thread_guest_ctx() {
    if (PPCContext* c = fast_tls()->ctx) [[likely]] return c;
    thread_local PPCContext* host = nullptr;
    if (!host) {
        host = new PPCContext;
        const uint32_t size = 0x10000;
        uint32_t stack = sys_alloc(size, 0x100);
        init_context(*host, stack + size, 1);
    }
    return host;
}

namespace {
struct MsgQueue { uint32_t capacity = 0; std::deque<std::array<uint32_t, 4>> msgs; };

struct alignas(64) SyncObj {
    explicit SyncObj(uint32_t k) : key(k) {}
    const uint32_t key;
    std::atomic<uint32_t> seq{0};
    std::atomic<int> sleepers{0};
    std::atomic<bool> held{false};
    std::atomic<uint64_t> owner{0};
    int count = 0;
    std::atomic<bool> signaled{false};
    bool autoreset = false;
    int32_t sem = 0;
    uint32_t arrived = 0;
    std::unique_ptr<MsgQueue> queue;

    MsgQueue& messages() {
        if (!queue) queue = std::make_unique<MsgQueue>();
        return *queue;
    }
    void lock() {
        for (int n = 0; held.exchange(true, std::memory_order_acquire);)
            while (held.load(std::memory_order_relaxed))
                if (++n < 200) os::relax(); else os::yield();
    }
    void unlock() { held.store(false, std::memory_order_release); }
    void wake(bool all) {
        seq.fetch_add(1, std::memory_order_seq_cst);
        if (sleepers.load(std::memory_order_seq_cst)) all ? os::wake_all(&seq) : os::wake_one(&seq);
    }
};
static_assert(sizeof(SyncObj) == 64);

constexpr uint32_t kSyncCacheBits = 15;
std::atomic<SyncObj*> g_sync_cache[1u << kSyncCacheBits];
struct alignas(64) SyncShard {
    std::mutex m;
    std::unordered_map<uint32_t, SyncObj*> objects;
    SyncObj* spare = nullptr;
    int spares = 0;

    SyncObj* make(uint32_t key) {
        constexpr int kBlock = 1024;
        if (!spares) {
            spare = (SyncObj*)::operator new(sizeof(SyncObj) * kBlock, std::align_val_t(alignof(SyncObj)));
            spares = kBlock;
        }
        spares--;
        return new (spare++) SyncObj(key);
    }
} g_sync_shards[64];

SyncObj& sync_slow(uint32_t key, std::atomic<SyncObj*>& slot) {
    SyncShard& sh = g_sync_shards[(key * 0x9E3779B1u) >> 26];
    std::lock_guard lk(sh.m);
    SyncObj*& o = sh.objects[key];
    if (!o) o = sh.make(key);
    slot.store(o, std::memory_order_release);
    return *o;
}
SyncObj& sync_ref(uint32_t key) {
    std::atomic<SyncObj*>& slot = g_sync_cache[(key * 0x9E3779B1u) >> (32 - kSyncCacheBits)];
    SyncObj* o = slot.load(std::memory_order_acquire);
    if (o && o->key == key) [[likely]] return *o;
    return sync_slow(key, slot);
}

const uint64_t g_spin_cycles = [] {
    const char* e = getenv("SHEIKAH_SPIN_US");
    const double us = e ? atof(e) : 30.0;
    const uint64_t t0 = os::cycles();
    const auto c0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - c0 < std::chrono::milliseconds(2)) {}
    return (uint64_t)(us * (double)(os::cycles() - t0) / 2000.0);
}();

[[noreturn]] void park_forever() { for (;;) std::this_thread::sleep_for(std::chrono::hours(1)); }

void sync_sleep(SyncObj& o, uint32_t seen, uint64_t spin_until, unsigned timeout_ms = 100) {
    while (os::cycles() < spin_until) {
        if (o.seq.load(std::memory_order_acquire) != seen) return;
        os::relax();
    }
    o.sleepers.fetch_add(1, std::memory_order_seq_cst);
    os::wait_while(&o.seq, seen, timeout_ms);
    o.sleepers.fetch_sub(1, std::memory_order_relaxed);
    if (g_quit) park_forever();
}

struct WaitMark {
    HostThread* t = self();
    WaitMark(const char* kind, uint32_t key) { if (t) { t->wait_key = key; t->wait_kind = kind; } }
    ~WaitMark() { if (t) t->wait_kind = nullptr; }
};

template <typename Pred>
void sync_wait(SyncObj& o, const char* kind, Pred pred) {
    if (pred()) return;
    WaitMark mark(kind, o.key);
    const uint64_t spin_until = os::cycles() + g_spin_cycles;
    do {
        const uint32_t seen = o.seq.load(std::memory_order_seq_cst);
        o.unlock();
        sync_sleep(o, seen, spin_until);
        o.lock();
    } while (!pred());
}
}

void os_queue_sleep(uint32_t queue) {
    SyncObj& o = sync_ref(queue);
    const uint32_t gen = o.seq.load();
    WaitMark mark("thread queue", queue);
    const uint64_t spin_until = os::cycles() + g_spin_cycles;
    while (o.seq.load() == gen) sync_sleep(o, gen, spin_until);
}
void os_queue_wake(uint32_t queue) { sync_ref(queue).wake(true); }
HLE_FUNC(coreinit, OSSleepThread) { os_queue_sleep(ARG(0)); }
HLE_FUNC(coreinit, OSWakeupThread) { os_queue_wake(ARG(0)); }

uint64_t os_time_ticks() {
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_t0).count();
    return g_tick_base + (uint64_t)((__int128)ns * TIMER_CLOCK / 1000000000);
}

static std::atomic<int> g_profile_phase{-1};

#ifdef _WIN32
namespace {
struct ProfileData {
    struct Thread {
        std::map<std::pair<std::string, uint64_t>, uint32_t> ext;
        std::unordered_map<uint64_t, uint32_t> self, incl;
        uint32_t samples = 0;
    };
    std::map<std::string, Thread> threads;
    uint32_t samples = 0;
};

std::string host_thread_name(HANDLE h, unsigned long tid) {
    using GetDesc = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static auto get = (GetDesc)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    std::string name;
    PWSTR w = nullptr;
    if (get && SUCCEEDED(get(h, &w)) && w) {
        for (const wchar_t* c = w; *c; c++) name += *c < 128 ? (char)*c : '?';
        LocalFree(w);
    }
    return name.empty() ? "host " + std::to_string(tid) : name;
}

uint64_t thread_cpu_100ns(HANDLE h) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0;
    return ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
}

std::vector<unsigned long> process_threads() {
    std::vector<unsigned long> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 te{sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == GetCurrentProcessId()) out.push_back(te.th32ThreadID);
    CloseHandle(snap);
    return out;
}
}

std::vector<ThreadCpu> thread_cpu_list() {
    std::unordered_map<unsigned long, std::string> guest;
    {
        std::lock_guard lk(g_sched);
        for (auto& [a, t] : g_threads)
            if (t->host_tid) guest[t->host_tid] = t->name;
    }
    std::vector<ThreadCpu> out;
    for (unsigned long tid : process_threads()) {
        HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid);
        if (!h) continue;
        auto g = guest.find(tid);
        out.push_back({tid, g != guest.end() ? g->second : host_thread_name(h, tid), thread_cpu_100ns(h) / 1e7});
        CloseHandle(h);
    }
    return out;
}

void profile_window(bool on) {
    if (g_profile_phase < 0) return;
    g_profile_phase = on ? 1 : 2;
    while (!on && g_profile_phase != 3 && !g_quit) Sleep(10);
}

static void profiler_thread(double t0, double t1) {
    using clk = std::chrono::steady_clock;
    auto start = clk::now();
    auto secs = [&] { return std::chrono::duration<double>(clk::now() - start).count(); };
    const bool by_bench = t1 <= t0;
    while ((by_bench ? g_profile_phase < 1 : secs() < t0) && !g_quit) Sleep(by_bench ? 5 : 50);
    uint64_t base = (uint64_t)GetModuleHandleA(nullptr);
    auto* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    uint64_t image_end = base + nt->OptionalHeader.SizeOfImage;
    auto in_exe = [&](uint64_t a) { return a >= base && a < image_end; };
    std::unordered_map<uint64_t, std::string> mod_names;
    auto module_of = [&](uint64_t a) -> const std::string& {
        HMODULE m = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m);
        auto it = mod_names.find((uint64_t)m);
        if (it != mod_names.end()) return it->second;
        char path[MAX_PATH] = "?";
        if (m) GetModuleFileNameA(m, path, MAX_PATH);
        const char* slash = strrchr(path, 92);
        return mod_names[(uint64_t)m] = slash ? slash + 1 : path;
    };
    auto sample = [&](HANDLE h, const std::string& tname, ProfileData& d) {
        if (SuspendThread(h) == (DWORD)-1) return;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        const bool got = GetThreadContext(h, &c);
        uint64_t frames[12]; int nf = 0;
        while (got && nf < 12 && c.Rip) {
            uint64_t img = 0;
            frames[nf++] = c.Rip;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &img, nullptr);
            if (!fe) break;
            void* hd = nullptr; DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, c.Rip, fe, &c, &hd, &ef, nullptr);
        }
        ResumeThread(h);
        if (!nf) return;
        d.samples++;
        ProfileData::Thread& td = d.threads[tname];
        td.samples++;
        bool outside = !in_exe(frames[0]);
        const std::string* outside_mod = outside ? &module_of(frames[0]) : nullptr;
        if (!outside) td.self[frames[0] - base]++;
        for (int i = 0; i < nf; i++) {
            const uint64_t at = frames[i];
            if (!in_exe(at)) continue;
            if (outside) { td.ext[{*outside_mod, at - base}]++; outside = false; }
            if (std::find(frames, frames + i, at) == frames + i) td.incl[at - base]++;
        }
    };

    struct Known { HANDLE h = nullptr; std::string name; bool guest = false; uint64_t cpu0 = 0; };
    std::unordered_map<unsigned long, Known> known;
    const unsigned long me = GetCurrentThreadId();
    auto refresh = [&] {
        std::unordered_map<unsigned long, std::string> guest;
        {
            std::lock_guard lk(g_sched);
            for (auto& [a, t] : g_threads)
                if (t->host_tid) guest[t->host_tid] = t->name;
        }
        for (unsigned long tid : process_threads()) {
            if (tid == me) continue;
            Known& k = known[tid];
            if (!k.h) {
                k.h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
                if (!k.h) continue;
                k.cpu0 = thread_cpu_100ns(k.h);
            }
            auto g = guest.find(tid);
            k.guest = g != guest.end();
            k.name = k.guest ? g->second : host_thread_name(k.h, tid);
        }
    };
    refresh();
    auto wall0 = clk::now();
    auto last_refresh = clk::now();
    ProfileData game, host;
    std::map<std::string, uint32_t> waits;
    uint32_t rounds = 0;
    const char* only = getenv("SHEIKAH_PROFILE_ONLY");
    while ((by_bench ? g_profile_phase == 1 : secs() < t1) && !g_quit) {
        if (clk::now() - last_refresh > std::chrono::milliseconds(500)) { refresh(); last_refresh = clk::now(); }
        std::vector<std::pair<unsigned long, std::string>> running;
        {
            std::lock_guard lk(g_sched);
            for (auto& [a, t] : g_threads) {
                if (!t->started || t->finished || !t->host_tid) continue;
                if (const char* kind = t->wait_kind) {
                    char key[160];
                    snprintf(key, sizeof key, "%s | %s %08X | lr %08X", t->name.c_str(), kind, t->wait_key, t->ctx.lr);
                    waits[key]++;
                } else if (!only || t->name == only) {
                    running.emplace_back(t->host_tid, t->name);
                }
            }
        }
        for (auto& [tid, tname] : running) {
            auto it = known.find(tid);
            if (it != known.end() && it->second.h) sample(it->second.h, tname, game);
        }
        for (auto& [tid, k] : known)
            if (k.h && !k.guest) sample(k.h, k.name, host);
        rounds++;
        Sleep(1);
    }
    double wall = std::chrono::duration<double>(clk::now() - wall0).count();
    auto write = [&](const char* file, ProfileData& d, bool guest) {
        FILE* f = fopen(u8s(g_cfg.user_root / file).c_str(), "w");
        if (!f) return;
        fprintf(f, "# samples %u\n", d.samples);
        for (auto& [name, t] : d.threads) {
            fprintf(f, "T 0 %u %s\n", t.samples, name.c_str());
            for (auto& [o, n] : t.self) fprintf(f, "S %llX %u\n", (unsigned long long)o, n);
            for (auto& [o, n] : t.incl) fprintf(f, "I %llX %u\n", (unsigned long long)o, n);
            for (auto& [k, n] : t.ext) fprintf(f, "X %llX %u %s\n", (unsigned long long)k.second, n, k.first.c_str());
        }
        if (guest)
            for (auto& [k, n] : waits) fprintf(f, "W 0 %u %s\n", n * 1000 / std::max(rounds, 1u), k.c_str());
        for (auto& [tid, k] : known)
            if (k.h && k.guest == guest) {
                double busy = (thread_cpu_100ns(k.h) - k.cpu0) / 1e7 / wall * 100.0;
                if (busy >= 0.5) fprintf(f, "C 0 %.0f %s\n", busy * 10, k.name.c_str());
            }
        fclose(f);
    };
    write("profile.txt", game, true);
    write("profile_host.txt", host, false);
    for (auto& [tid, k] : known) if (k.h) CloseHandle(k.h);
    logf("profile: %u game and %u host samples written to profile.txt and profile_host.txt", game.samples, host.samples);
    g_profile_phase = 3;
}

#else
std::vector<ThreadCpu> thread_cpu_list() {
    std::vector<ThreadCpu> out;
#ifdef __linux__
    std::unordered_map<unsigned long, std::string> guest;
    {
        std::lock_guard lk(g_sched);
        for (auto& [a, t] : g_threads)
            if (t->host_tid) guest[t->host_tid] = t->name;
    }
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/proc/self/task", ec)) {
        std::string line;
        std::ifstream f(e.path() / "stat");
        std::getline(f, line);
        const size_t from = line.find('('), to = line.rfind(')');
        if (from == std::string::npos || to == std::string::npos) continue;
        unsigned long long user = 0, kernel = 0;
        sscanf(line.c_str() + to + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &user, &kernel);
        const unsigned long tid = strtoul(e.path().filename().c_str(), nullptr, 10);
        const auto g = guest.find(tid);
        out.push_back({tid, g != guest.end() ? g->second : line.substr(from + 1, to - from - 1), (double)(user + kernel) / (double)sysconf(_SC_CLK_TCK)});
    }
#endif
    return out;
}

void profile_window(bool) {}
static void profiler_thread(double, double) { logf("profile: only available on Windows"); }
#endif

void threads_init() {
    if (const char* p = getenv("SHEIKAH_PROFILE")) {
        double a = 0, b = 0;
        if (!strcmp(p, "bench")) g_profile_phase = 0;
        if (g_profile_phase == 0 || (sscanf(p, "%lf,%lf", &a, &b) == 2 && b > a)) std::thread(profiler_thread, a, b).detach();
    }
    time_t now = time(nullptr);
    const time_t y2000 = 946684800;
    g_tick_base = (uint64_t)(now - y2000) * TIMER_CLOCK;
}

void run_main_thread() {
    auto t = std::make_unique<HostThread>();
    t->guest = sys_alloc(0x6A0, 8);
    t->stack_size = std::max<uint32_t>(g_rpx.stack_size, 0x40000);
    uint32_t stack = sys_alloc(t->stack_size, 0x100);
    t->stack_top = stack + t->stack_size;
    t->entry = g_rpx.entry;
    t->affinity = 2;
    t->name = "main";
    t->started = true;
    init_context(t->ctx, t->stack_top, 1);
    t->ctx.thread = t->guest;
    write_thread_struct(*t);
    HostThread* raw = t.get();
    {
        std::lock_guard lk(g_sched);
        g_threads[t->guest] = std::move(t);
    }
    uint32_t argv = sys_alloc(8);
    wr32(argv, guest_strdup("U-King.rpx"));
    raw->argc = 1;
    raw->argv = argv;
    logf("os: starting main thread at %08X", raw->entry);
    thread_main(raw);
    logf("os: main thread returned %08X", raw->exit_value);
}

HLE_FUNC(coreinit, OSCreateThread) {
    std::lock_guard lk(g_sched);
    auto t = std::make_unique<HostThread>();
    t->guest = ARG(0);
    t->entry = ARG(1);
    t->argc = ARG(2);
    t->argv = ARG(3);
    t->stack_top = ARG(4);
    t->stack_size = ARG(5);
    t->priority = (int)ARG(6);
    t->affinity = ARG(7) & 7 ? ARG(7) & 7 : 7;
    t->detached = ARG(7) & 8;
    memset(g_mem + t->guest, 0, 0x6A0);
    write_thread_struct(*t);
    g_threads[t->guest] = std::move(t);
    RET(1);
}

HLE_FUNC(coreinit, OSCreateThreadType) { hle_coreinit_OSCreateThread(ctx); }

HLE_FUNC(coreinit, OSResumeThread) {
    std::lock_guard lk(g_sched);
    HostThread* t = thread_for(ARG(0));
    if (!t) RET(0);
    if (!t->started) {
        t->started = true;
        init_context(t->ctx, t->stack_top, core_from_affinity(t->affinity));
        t->ctx.thread = t->guest;
        os::start_thread([](void* p) { thread_main((HostThread*)p); }, t);
        RET(1);
    }
    RET(0);
}

HLE_FUNC(coreinit, OSJoinThread) {
    std::unique_lock lk(g_sched);
    HostThread* t = thread_for(ARG(0));
    if (!t) RET(0);
    wait_until(lk, "join", ARG(0), [&] { return t->finished; });
    if (ARG(1)) wr32(ARG(1), t->exit_value);
    RET(1);
}

HLE_FUNC(coreinit, OSGetCurrentThread) { RET(ctx.thread); }
HLE_FUNC(coreinit, OSGetCoreId) { RET(ctx.core); }
HLE_FUNC(coreinit, OSYieldThread) { std::this_thread::yield(); }
HLE_FUNC(coreinit, OSGetStackPointer) { RET(ctx.r[1]); }

HLE_FUNC(coreinit, OSSetThreadName) {
    std::lock_guard lk(g_sched);
    if (HostThread* t = thread_for(ARG(0))) {
        t->name = guest_str(ARG(1), 64);
        wr32(ARG(0) + 0x5C0, ARG(1));
        logf("os: thread %08X named \"%s\"", ARG(0), t->name.c_str());
    }
}

HLE_FUNC(coreinit, OSSetThreadPriority) {
    std::lock_guard lk(g_sched);
    if (HostThread* t = thread_for(ARG(0))) { t->priority = (int)ARG(1); write_thread_struct(*t); }
    RET(1);
}
HLE_FUNC(coreinit, OSGetThreadPriority) {
    std::lock_guard lk(g_sched);
    HostThread* t = thread_for(ARG(0));
    RET(t ? t->priority : 16);
}
HLE_FUNC(coreinit, OSSetThreadAffinity) {
    std::lock_guard lk(g_sched);
    if (HostThread* t = thread_for(ARG(0))) t->affinity = ARG(1) & 7;
    RET(1);
}
HLE_FUNC(coreinit, OSGetThreadAffinity) {
    std::lock_guard lk(g_sched);
    HostThread* t = thread_for(ARG(0));
    RET(t ? t->affinity : 7);
}
HLE_FUNC(coreinit, OSSetThreadSpecific) {
    if (HostThread* t = self(); t && ARG(0) < 16) t->specific[ARG(0)] = ARG(1);
}
HLE_FUNC(coreinit, OSGetThreadSpecific) {
    HostThread* t = self();
    RET(t && ARG(0) < 16 ? t->specific[ARG(0)] : 0);
}
HLE_FUNC(coreinit, OSBlockThreadsOnExit) {}
HLE_FUNC(coreinit, OSInitThreadQueue) { wr32(ARG(0), 0); wr32(ARG(0) + 4, 0); }

HLE_FUNC(coreinit, OSSleepTicks) {
    uint64_t ticks = ARG64(ctx, 3);
    WaitMark mark("sleep", (uint32_t)ticks);
    os::precise_sleep((uint64_t)((__int128)ticks * 1000000000 / TIMER_CLOCK));
}

namespace {
bool mutex_try_acquire(SyncObj& o, uint64_t me) {
    uint64_t expected = 0;
    if (o.owner.compare_exchange_strong(expected, me, std::memory_order_seq_cst)) {
        o.count = 1;
        return true;
    }
    if (expected != me) return false;
    o.count++;
    return true;
}

void mutex_lock(uint32_t m) {
    SyncObj& o = sync_ref(m);
    const uint64_t me = thread_key();
    if (mutex_try_acquire(o, me)) [[likely]] return;
    WaitMark mark("mutex", m);
    const uint64_t spin_until = os::cycles() + g_spin_cycles;
    while (os::cycles() < spin_until) {
        if (!o.owner.load(std::memory_order_relaxed) && mutex_try_acquire(o, me)) return;
        os::relax();
    }
    for (;;) {
        o.sleepers.fetch_add(1, std::memory_order_seq_cst);
        const uint32_t seen = o.seq.load(std::memory_order_seq_cst);
        const bool got = mutex_try_acquire(o, me);
        if (!got) os::wait_while(&o.seq, seen, 100);
        o.sleepers.fetch_sub(1, std::memory_order_relaxed);
        if (got) return;
        if (g_quit) park_forever();
    }
}
bool mutex_trylock(uint32_t m) { return mutex_try_acquire(sync_ref(m), thread_key()); }
void mutex_unlock(uint32_t m) {
    SyncObj& o = sync_ref(m);
    if (o.owner.load(std::memory_order_relaxed) != thread_key()) return;
    if (--o.count > 0) return;
    o.count = 0;
    o.owner.store(0, std::memory_order_seq_cst);
    if (o.sleepers.load(std::memory_order_seq_cst)) o.wake(false);
}
void mutex_init(uint32_t m, const char* tag) {
    SyncObj& o = sync_ref(m);
    o.count = 0;
    o.owner.store(0, std::memory_order_seq_cst);
    memcpy(g_mem + m, tag, 4);
}
}

HLE_FUNC(coreinit, OSInitMutex) { mutex_init(ARG(0), "mUtx"); }
HLE_FUNC(coreinit, OSLockMutex) { mutex_lock(ARG(0)); }
HLE_FUNC(coreinit, OSUnlockMutex) { mutex_unlock(ARG(0)); }
HLE_FUNC(coreinit, OSFastMutex_Init) { mutex_init(ARG(0), "fMtx"); }
HLE_FUNC(coreinit, OSFastMutex_Lock) { mutex_lock(ARG(0)); }
HLE_FUNC(coreinit, OSFastMutex_Unlock) { mutex_unlock(ARG(0)); }
HLE_FUNC(coreinit, OSFastMutex_TryLock) { RET(mutex_trylock(ARG(0))); }

static const uint32_t kGhsGlobalLock = 0xFFFFFF00u;
HLE_FUNC(coreinit, __ghsLock) { mutex_lock(kGhsGlobalLock); }
HLE_FUNC(coreinit, __ghsUnlock) { mutex_unlock(kGhsGlobalLock); }
HLE_FUNC(coreinit, __ghs_mtx_init) {}
HLE_FUNC(coreinit, __ghs_mtx_dst) {}
HLE_FUNC(coreinit, __ghs_mtx_lock) { mutex_lock(ARG(0)); }
HLE_FUNC(coreinit, __ghs_mtx_unlock) { mutex_unlock(ARG(0)); }
HLE_FUNC(coreinit, __ghs_flock_file) { mutex_lock(0xFFFFFE00u + (ARG(0) & 0xFF)); }
HLE_FUNC(coreinit, __ghs_funlock_file) { mutex_unlock(0xFFFFFE00u + (ARG(0) & 0xFF)); }
HLE_FUNC(coreinit, __ghs_flock_ptr) { RET(0); }
HLE_FUNC(coreinit, __gh_set_errno) {}

HLE_FUNC(coreinit, OSInitEvent) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.signaled = ARG(1) != 0;
    o.autoreset = ARG(2) == 1;
    memcpy(g_mem + ARG(0), "eVnT", 4);
}
HLE_FUNC(coreinit, OSSignalEvent) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    if (o.signaled) return;
    o.signaled = true;
    o.wake(!o.autoreset);
}
HLE_FUNC(coreinit, OSResetEvent) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.signaled = false;
}
HLE_FUNC(coreinit, OSWaitEvent) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    sync_wait(o, "event", [&] { return o.signaled.load(); });
    if (o.autoreset) o.signaled = false;
}
HLE_FUNC(coreinit, OSWaitEventWithTimeout) {
    uint64_t ticks = ARG64(ctx, 5);
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::nanoseconds((uint64_t)((__int128)ticks * 1000000000 / TIMER_CLOCK));
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    if (!o.signaled) {
        WaitMark mark("event (timed)", ARG(0));
        const uint64_t spin_until = os::cycles() + g_spin_cycles;
        while (!o.signaled) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) RET(0);
            const uint32_t seen = o.seq.load(std::memory_order_seq_cst);
            o.unlock();
            sync_sleep(o, seen, spin_until, (unsigned long)std::min<long long>(left, 100));
            o.lock();
        }
    }
    if (o.autoreset) o.signaled = false;
    RET(1);
}

HLE_FUNC(coreinit, OSInitSemaphore) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.sem = (int32_t)ARG(1);
    memcpy(g_mem + ARG(0), "sPhr", 4);
}
HLE_FUNC(coreinit, OSWaitSemaphore) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    sync_wait(o, "semaphore", [&] { return o.sem > 0; });
    RET(o.sem--);
}
HLE_FUNC(coreinit, OSSignalSemaphore) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    int32_t prev = o.sem++;
    o.wake(false);
    RET(prev);
}
HLE_FUNC(coreinit, OSGetSemaphoreCount) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    RET(o.sem);
}

HLE_FUNC(coreinit, OSInitRendezvous) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.arrived = 0;
}
HLE_FUNC(coreinit, OSWaitRendezvous) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.arrived |= 1u << ctx.core;
    o.wake(true);
    uint32_t mask = ARG(1);
    sync_wait(o, "rendezvous", [&] { return (o.arrived & mask) == mask; });
}

HLE_FUNC(coreinit, OSInitMessageQueue) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    o.messages() = MsgQueue{ARG(2), {}};
    memcpy(g_mem + ARG(0), "mSgQ", 4);
}
HLE_FUNC(coreinit, OSSendMessage) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    MsgQueue& q = o.messages();
    if (q.msgs.size() >= q.capacity) {
        if (!(ARG(2) & 1)) RET(0);
        sync_wait(o, "msgq send", [&] { return q.msgs.size() < q.capacity; });
    }
    std::array<uint32_t, 4> m{rd32(ARG(1)), rd32(ARG(1) + 4), rd32(ARG(1) + 8), rd32(ARG(1) + 12)};
    if (ARG(2) & 2) q.msgs.push_front(m); else q.msgs.push_back(m);
    o.wake(true);
    RET(1);
}
HLE_FUNC(coreinit, OSReceiveMessage) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    MsgQueue& q = o.messages();
    if (q.msgs.empty()) {
        if (!(ARG(2) & 1)) RET(0);
        sync_wait(o, "msgq recv", [&] { return !q.msgs.empty(); });
    }
    bool was_full = q.msgs.size() >= q.capacity;
    auto m = q.msgs.front();
    q.msgs.pop_front();
    for (int i = 0; i < 4; i++) wr32(ARG(1) + i * 4, m[i]);
    if (was_full) o.wake(true);
    RET(1);
}
HLE_FUNC(coreinit, OSPeekMessage) {
    SyncObj& o = sync_ref(ARG(0));
    std::lock_guard lk(o);
    MsgQueue& q = o.messages();
    if (q.msgs.empty()) RET(0);
    for (int i = 0; i < 4; i++) wr32(ARG(1) + i * 4, q.msgs.front()[i]);
    RET(1);
}

namespace {
struct Alarm {
    uint64_t fire = 0, period = 0;
    uint32_t callback = 0, user_data = 0;
    bool armed = false;
};
std::map<uint32_t, Alarm> g_alarms;
std::thread g_alarm_thread;
std::once_flag g_alarm_once;

void alarm_loop() {
    PPCContext c;
    uint32_t stack = sys_alloc(0x10000, 0x100);
    init_context(c, stack + 0x10000, 2);
    uint32_t os_context = sys_alloc(0x320, 8);
    fast_tls()->ctx = &c;
    for (;;) {
        uint32_t due = 0, cb = 0;
        {
            std::unique_lock lk(g_sched);
            uint64_t now = os_time_ticks();
            uint64_t next = UINT64_MAX;
            for (auto& [addr, a] : g_alarms) {
                if (!a.armed) continue;
                if (a.fire <= now) {
                    due = addr; cb = a.callback;
                    if (a.period) a.fire += a.period; else a.armed = false;
                    if (a.period && a.fire < now) a.fire = now + a.period;
                    break;
                }
                next = std::min(next, a.fire);
            }
            if (!due) {
                uint64_t wait = next == UINT64_MAX ? TIMER_CLOCK / 100 : next - now;
                cv_for(kAlarmKey).wait_for(lk, std::chrono::nanoseconds(std::min<uint64_t>(
                                      (uint64_t)((__int128)wait * 1000000000 / TIMER_CLOCK), 10000000)));
                continue;
            }
        }
        if (cb) guest_call(c, cb, {due, os_context});
    }
}
void ensure_alarm_thread() {
    std::call_once(g_alarm_once, [] { g_alarm_thread = std::thread(alarm_loop); g_alarm_thread.detach(); });
}
}

HLE_FUNC(coreinit, OSCreateAlarm) {
    std::lock_guard lk(g_sched);
    g_alarms[ARG(0)] = {};
    memcpy(g_mem + ARG(0), "aLrM", 4);
}
HLE_FUNC(coreinit, OSSetAlarm) {
    ensure_alarm_thread();
    std::lock_guard lk(g_sched);
    Alarm& a = g_alarms[ARG(0)];
    a.fire = os_time_ticks() + ARG64(ctx, 5);
    a.period = 0;
    a.callback = ARG(4);
    a.armed = true;
    notify(kAlarmKey);
    RET(1);
}
HLE_FUNC(coreinit, OSSetPeriodicAlarm) {
    ensure_alarm_thread();
    std::lock_guard lk(g_sched);
    Alarm& a = g_alarms[ARG(0)];
    a.fire = ARG64(ctx, 5);
    a.period = ARG64(ctx, 7);
    a.callback = ARG(6);
    a.armed = true;
    notify(kAlarmKey);
    RET(1);
}
HLE_FUNC(coreinit, OSCancelAlarm) {
    std::lock_guard lk(g_sched);
    g_alarms[ARG(0)].armed = false;
    RET(1);
}
HLE_FUNC(coreinit, OSSetAlarmUserData) {
    std::lock_guard lk(g_sched);
    g_alarms[ARG(0)].user_data = ARG(1);
}
HLE_FUNC(coreinit, OSGetAlarmUserData) {
    std::lock_guard lk(g_sched);
    RET(g_alarms[ARG(0)].user_data);
}

HLE_FUNC(coreinit, OSGetTime) { RET64(ctx, os_time_ticks()); }
HLE_FUNC(coreinit, OSGetSystemTime) { RET64(ctx, os_time_ticks()); }

HLE_FUNC(coreinit, OSTicksToCalendarTime) {
    uint64_t ticks = ARG64(ctx, 3);
    uint32_t out = ARG(2);
    uint64_t total_us = (uint64_t)((__int128)ticks * 1000000 / TIMER_CLOCK);
    time_t secs = (time_t)(total_us / 1000000) + 946684800;
    struct tm tmv;
    os::local_time(secs, tmv);
    int32_t v[10] = {tmv.tm_sec, tmv.tm_min, tmv.tm_hour, tmv.tm_mday, tmv.tm_mon, tmv.tm_year + 1900,
                     tmv.tm_wday, tmv.tm_yday, (int32_t)(total_us / 1000 % 1000), (int32_t)(total_us % 1000)};
    for (int i = 0; i < 10; i++) wr32(out + i * 4, (uint32_t)v[i]);
}

HLE_FUNC(coreinit, OSGetSystemInfo) {
    static uint32_t info = 0;
    if (!info) {
        info = sys_alloc(0x20);
        wr32(info + 0, 248625000);
        wr32(info + 4, 1243125000);
        wr64(info + 8, 0);
        wr32(info + 0x10, 0x80000);
        wr32(info + 0x14, 0x200000);
        wr32(info + 0x18, 0x80000);
    }
    RET(info);
}

void threads_dump() {
    std::lock_guard lk(g_sched);
    logf("---- %zu guest threads ----", g_threads.size());
    for (auto& [addr, t] : g_threads) {
        if (!t->started) continue;
        std::string extra;
        if (t->wait_kind && !strcmp(t->wait_kind, "mutex")) {
            const uint64_t key = sync_ref(t->wait_key).owner.load();
            HostThread* owner = nullptr;
            for (auto& [a, o] : g_threads)
                if (key && o->teb == key) owner = o.get();
            if (owner)
                extra = " owned by \"" + owner->name + "\"";
        }
        logf("thread %08X \"%s\" core %u: %s%s %08X%s lr=%08X", addr, t->name.c_str(), t->ctx.core,
             t->finished ? "finished" : t->wait_kind ? "waiting on " : "running",
             t->wait_kind && !t->finished ? t->wait_kind : "", t->wait_key, extra.c_str(), t->ctx.lr);
        if (!t->finished) {
            uint32_t sp = t->ctx.r[1];
            std::string chain;
            for (int i = 0; i < 16 && sp && sp < 0xFFFFFFF0u; i++) {
                uint32_t next = rd32(sp);
                if (!next || next <= sp) break;
                char b[16];
                snprintf(b, sizeof b, " %08X", rd32(next + 4));
                chain += b;
                sp = next;
            }
            logf("    stack:%s", chain.c_str());
#ifdef _WIN32
            if (!t->wait_kind && t->host_tid) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, t->host_tid);
                if (h) {
                    std::string rips;
                    for (int i = 0; i < 12; i++) {
                        if (SuspendThread(h) != (DWORD)-1) {
                            CONTEXT c{};
                            c.ContextFlags = CONTEXT_CONTROL;
                            const bool known = GetThreadContext(h, &c);
                            ResumeThread(h);
                            if (known) {
                                char b[24];
                                snprintf(b, sizeof b, " %llX", (unsigned long long)(c.Rip - (uint64_t)GetModuleHandleA(nullptr)));
                                rips += b;
                            }
                        }
                        Sleep(15);
                    }
                    CloseHandle(h);
                    logf("    host pc (exe offset):%s  guest r3=%08X r4=%08X r5=%08X", rips.c_str(), t->ctx.r[3], t->ctx.r[4], t->ctx.r[5]);
                }
            }
#endif
        }
    }
}
