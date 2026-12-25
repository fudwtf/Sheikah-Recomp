#include "runtime.h"
#include <map>
#include <mutex>

uint32_t g_mem2_base = 0;
uint32_t g_mem2_end = 0x50000000u;
uint32_t g_overlay_size = 0x1C000000u;

void mem_set_ram_mappings(uint32_t mem2_end, uint32_t overlay_end) {
    if (mem2_end > g_mem2_end) g_mem2_end = std::min(mem2_end, 0xA0000000u);
    if (overlay_end > 0xA0000000u + g_overlay_size) g_overlay_size = std::min(overlay_end, 0xC0000000u) - 0xA0000000u;
}

static std::mutex s_alloc_mtx;
static std::map<uint32_t, uint32_t> s_free = {{SYS_ARENA_BASE, SYS_ARENA_SIZE}};

uint32_t sys_alloc(uint32_t size, uint32_t align) {
    if (align < 16) align = 16;
    size = (size + 15) & ~15u;
    std::lock_guard lk(s_alloc_mtx);
    for (auto it = s_free.begin(); it != s_free.end(); ++it) {
        uint32_t start = it->first, len = it->second;
        uint32_t a = (start + align - 1) & ~(align - 1);
        if (a + size > start + len) continue;
        s_free.erase(it);
        if (a > start) s_free[start] = a - start;
        if (a + size < start + len) s_free[a + size] = start + len - (a + size);
        memset(g_mem + a, 0, size);
        return a;
    }
    fatalf("sys_alloc: out of runtime arena (%u bytes)", size);
}

uint32_t guest_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    uint32_t a = sys_alloc((uint32_t)n);
    memcpy(g_mem + a, s, n);
    return a;
}

std::string guest_str(uint32_t addr, size_t max) {
    if (!addr) return {};
    std::string s;
    for (size_t i = 0; i < max; i++) {
        char c = (char)g_mem[addr + i];
        if (!c) break;
        s.push_back(c);
    }
    return s;
}
