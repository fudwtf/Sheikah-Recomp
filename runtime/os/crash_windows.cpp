#ifdef _WIN32
#include "core/runtime.h"
#include "crash.h"

#include <atomic>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

namespace {
constexpr DWORD kStopped = 0xE0534852;

std::wstring g_log, g_kept;
}

static constexpr size_t kReserve = 0x100000000ull + 0x10000;

static LONG CALLBACK commit_on_fault(PEXCEPTION_POINTERS ep) {
    auto* rec = ep->ExceptionRecord;
    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    auto addr = (uint8_t*)rec->ExceptionInformation[1];
    if (addr < g_mem || addr >= g_mem + kReserve) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0xFFFF;
    if (!VirtualAlloc((void*)page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
        return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static LONG WINAPI log_crash(PEXCEPTION_POINTERS ep) {
    if (ep->ExceptionRecord->ExceptionCode == 0x20474343 && !(ep->ExceptionRecord->ExceptionFlags & EXCEPTION_NONCONTINUABLE)) return EXCEPTION_CONTINUE_EXECUTION;
    static std::atomic<bool> once{false};
    if (once.exchange(true)) {
        Sleep(5000);
        TerminateProcess(GetCurrentProcess(), ep->ExceptionRecord->ExceptionCode);
    }
    auto* rec = ep->ExceptionRecord;
    auto* c = ep->ContextRecord;
    auto describe = [](uint64_t a) {
        HMODULE mod = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)a, &mod) && mod) {
            GetModuleFileNameA(mod, name, sizeof name);
            const char* base = strrchr(name, 92);
            logf("  %016llX  %s+%llX", (unsigned long long)a, base ? base + 1 : name,
                 (unsigned long long)(a - (uint64_t)mod));
            return true;
        }
        return false;
    };
    logf("CRASH: exception %08lX at %016llX (thread %lu)", rec->ExceptionCode,
         (unsigned long long)rec->ExceptionAddress, GetCurrentThreadId());
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2)
        logf("  %s %016llX (guest %08llX)", rec->ExceptionInformation[0] ? "writing" : "reading",
             (unsigned long long)rec->ExceptionInformation[1],
             (unsigned long long)(rec->ExceptionInformation[1] - (uint64_t)g_mem));
    describe(c->Rip);
    uint64_t* sp = (uint64_t*)c->Rsp;
    int shown = 0;
    for (int i = 0; i < 512 && shown < 24; i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
        uint64_t v = sp[i];
        if (v > 0x10000 && VirtualQuery((void*)v, &mbi, sizeof mbi) && mbi.Type == MEM_IMAGE &&
            (mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE | PAGE_EXECUTE_READWRITE)))
            shown += describe(v);
    }
    if (PPCContext* ctx = cur_ctx()) {
        logf("  guest lr=%08X ctr=%08X r3=%08X r12=%08X", ctx->lr, ctx->ctr, ctx->r[3], ctx->r[12]);
        ppc_backtrace(*ctx);
    }
    crash_keep_log();
    TerminateProcess(GetCurrentProcess(), rec->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

void mem_init() {
    SetUnhandledExceptionFilter(log_crash);
    if (VirtualAlloc(g_mem, kReserve, MEM_RESERVE, PAGE_NOACCESS) != g_mem)
        fatalf("could not reserve 4 GiB of address space for the guest at %p", (void*)g_mem);
    AddVectoredExceptionHandler(1, commit_on_fault);
    VirtualAlloc(g_mem, 0x10000, MEM_COMMIT, PAGE_READWRITE);
}

void mem_commit(uint32_t addr, uint32_t size) {
    if (!size) return;
    uintptr_t start = (uintptr_t)(g_mem + addr) & ~(uintptr_t)0xFFFF;
    uintptr_t end = ((uintptr_t)(g_mem + addr) + size + 0xFFFF) & ~(uintptr_t)0xFFFF;
    VirtualAlloc((void*)start, end - start, MEM_COMMIT, PAGE_READWRITE);
}

bool crash_debugged() { return IsDebuggerPresent(); }

void crash_end(int code) {
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    for (;;) Sleep(INFINITE);
}

void crash_stop() {
    crash_keep_log();
    crash_end((int)kStopped);
}

uint64_t crash_place(void* address) { return (uint64_t)address - (uint64_t)GetModuleHandleW(nullptr); }

void recover_thread() {
    ULONG room = 64 * 1024;
    SetThreadStackGuarantee(&room);
}

void crash_open() {
    g_log = (g_cfg.user_root / "runtime.log").wstring();
    g_kept = (g_cfg.user_root / "crash.log").wstring();
}

void crash_keep_log() {
    if (!g_log.empty()) CopyFileW(g_log.c_str(), g_kept.c_str(), FALSE);
}

void crash_test_heap() { RaiseException(0xC0000374, EXCEPTION_NONCONTINUABLE, 0, nullptr); }
void crash_test_fail() { __fastfail(FAST_FAIL_FATAL_APP_EXIT); }

void crash_test_hang(unsigned long keep) {
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{sizeof e};
    for (BOOL more = Thread32First(all, &e); more; more = Thread32Next(all, &e))
        if (e.th32OwnerProcessID == GetCurrentProcessId() && e.th32ThreadID != GetCurrentThreadId() && e.th32ThreadID != keep)
            if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, e.th32ThreadID)) SuspendThread(h);
}
#endif
