#pragma once
#include <cstdint>

struct PPCContext;

struct FastTls {
    PPCContext* ctx = nullptr;
    void* self = nullptr;
    void* cpu = nullptr;
    PPCContext* cpu_ctx = nullptr;
    int cpu_depth = 0;
    void* cpu_pool[16] = {};
};

#ifdef _WIN32
extern unsigned long g_fast_tls_index;
FastTls* fast_tls_slow();

static __attribute__((always_inline)) inline uint64_t teb_word(uint32_t offset) {
    uint64_t v;
    __asm__("movq %%gs:(%1), %0" : "=r"(v) : "r"((uint64_t)offset));
    return v;
}
static __attribute__((always_inline)) inline FastTls* fast_tls() {
    if (g_fast_tls_index < 64) [[likely]]
        if (auto* t = (FastTls*)teb_word(0x1480 + 8 * (uint32_t)g_fast_tls_index)) [[likely]] return t;
    return fast_tls_slow();
}
static __attribute__((always_inline)) inline uint64_t thread_key() { return teb_word(0x30); }
#else
extern constinit thread_local FastTls g_fast_tls;
static __attribute__((always_inline)) inline FastTls* fast_tls() { return &g_fast_tls; }
static __attribute__((always_inline)) inline uint64_t thread_key() { return (uint64_t)&g_fast_tls; }
#endif
