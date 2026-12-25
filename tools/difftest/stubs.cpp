#include "runtime.h"
#include <cstdarg>
void logf(const char* fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }
void fatalf(const char* fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); exit(2); }
bool hle_dispatch_addr(PPCContext&, uint32_t) { return false; }
const PPCFuncEntry g_ppc_funcs[1] = {};
const uint32_t g_ppc_func_count = 0;
uint64_t os_time_ticks() { return 0; }
extern "C" { void* g_gdbstub = nullptr; }
const uint32_t g_ppc_slot_addrs[1] = {};
const uint32_t g_ppc_slot_count = 0;
uint8_t g_ppc_slot_on[1];
bool recover_first(uint64_t) { return true; }
void recover_assert(void*) {}
namespace os { bool read_own(const void* from, void* to, size_t size) { memcpy(to, from, size); return true; } }
