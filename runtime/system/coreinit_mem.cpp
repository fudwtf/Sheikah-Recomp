#include "core/runtime.h"
#include "dirty.h"
#include <map>
#include <mutex>
#include <unordered_map>

namespace {
constexpr uint32_t kHeapHeader = 0x40;

struct ExpHeap {
    uint32_t start, end;
    std::map<uint32_t, uint32_t> free;
    std::map<uint32_t, uint32_t> used;
};
struct FrmHeap { uint32_t start, end, head, tail; };

std::recursive_mutex g_heap_mtx;
std::unordered_map<uint32_t, ExpHeap> g_exp;
std::unordered_map<uint32_t, FrmHeap> g_frm;
uint32_t g_default_heap = 0, g_mem1_heap = 0, g_fg_heap = 0;

uint32_t exp_alloc(ExpHeap& h, uint32_t size, int32_t align) {
    if (!size) size = 1;
    size = (size + 3) & ~3u;
    bool from_tail = align < 0;
    uint32_t al = (uint32_t)(align < 0 ? -align : align);
    if (al < 4) al = 4;
    auto take = [&](std::map<uint32_t, uint32_t>::iterator it, uint32_t ptr) {
        uint32_t bstart = it->first, blen = it->second;
        h.free.erase(it);
        if (ptr > bstart) h.free[bstart] = ptr - bstart;
        if (ptr + size < bstart + blen) h.free[ptr + size] = bstart + blen - (ptr + size);
        h.used[ptr] = size;
        return ptr;
    };
    if (!from_tail) {
        for (auto it = h.free.begin(); it != h.free.end(); ++it) {
            uint32_t ptr = (it->first + al - 1) & ~(al - 1);
            if ((uint64_t)ptr + size <= (uint64_t)it->first + it->second) return take(it, ptr);
        }
    } else {
        for (auto it = h.free.rbegin(); it != h.free.rend(); ++it) {
            uint64_t endp = (uint64_t)it->first + it->second;
            if (endp < size) continue;
            uint32_t ptr = (uint32_t)((endp - size) & ~(uint64_t)(al - 1));
            if (ptr >= it->first) return take(std::prev(it.base()), ptr);
        }
    }
    return 0;
}

void exp_free(ExpHeap& h, uint32_t ptr) {
    auto it = h.used.find(ptr);
    if (it == h.used.end()) return;
    uint32_t start = ptr, len = it->second;
    h.used.erase(it);
    auto next = h.free.lower_bound(start);
    if (next != h.free.end() && next->first == start + len) { len += next->second; h.free.erase(next); }
    auto prev = h.free.lower_bound(start);
    if (prev != h.free.begin()) {
        --prev;
        if (prev->first + prev->second == start) { start = prev->first; len += prev->second; h.free.erase(prev); }
    }
    h.free[start] = len;
}

uint32_t exp_create(uint32_t start, uint32_t size) {
    uint32_t s = (start + 3) & ~3u;
    ExpHeap h;
    h.start = s;
    h.end = start + size;
    h.free[s + kHeapHeader] = h.end - (s + kHeapHeader);
    memcpy(g_mem + s, "EXPH", 4);
    wr32(s + 0x18, s + kHeapHeader);
    wr32(s + 0x1C, h.end);
    g_exp[s] = std::move(h);
    return s;
}

uint32_t frm_create(uint32_t start, uint32_t size) {
    uint32_t s = (start + 3) & ~3u;
    g_frm[s] = FrmHeap{s, start + size, s + kHeapHeader, start + size};
    memcpy(g_mem + s, "FRMH", 4);
    return s;
}

uint32_t heap_alloc_impl(uint32_t heap, uint32_t size, int32_t align);
uint32_t heap_alloc(uint32_t heap, uint32_t size, int32_t align) {
    uint32_t p = heap_alloc_impl(heap, size, align);
    if (!p && heap && size) logf("mem: heap %08X failed to allocate %u bytes (align %d)", heap, size, align);
    if (size >= 0x100000u) logf("mem: heap %08X alloc %08X bytes -> %08X", heap, size, p);
    return p;
}
uint32_t heap_alloc_impl(uint32_t heap, uint32_t size, int32_t align) {
    std::lock_guard lk(g_heap_mtx);
    if (auto it = g_exp.find(heap); it != g_exp.end()) return exp_alloc(it->second, size, align);
    if (auto it = g_frm.find(heap); it != g_frm.end()) {
        FrmHeap& f = it->second;
        uint32_t al = (uint32_t)(align < 0 ? -align : align);
        if (al < 4) al = 4;
        if (align >= 0) {
            uint32_t p = (f.head + al - 1) & ~(al - 1);
            if (p + size > f.tail) return 0;
            f.head = p + size;
            return p;
        }
        uint32_t p = (f.tail - size) & ~(al - 1);
        if (p < f.head) return 0;
        f.tail = p;
        return p;
    }
    if (heap) logf("mem: alloc from unknown heap %08X", heap);
    return 0;
}

void heap_free(uint32_t heap, uint32_t ptr) {
    std::lock_guard lk(g_heap_mtx);
    if (auto it = g_exp.find(heap); it != g_exp.end()) exp_free(it->second, ptr);
}

void ensure_default_heaps() {
    std::lock_guard lk(g_heap_mtx);
    if (g_default_heap) return;
    g_default_heap = exp_create(g_mem2_base, g_mem2_end - g_mem2_base);
    g_mem1_heap = frm_create(MEM1_BASE, MEM1_SIZE);
    g_fg_heap = frm_create(0xE0000000u - 0x04000000u, 0x04000000u);
    logf("mem: default heap %08X-%08X (%u MiB)", g_mem2_base, g_mem2_end, (g_mem2_end - g_mem2_base) >> 20);
}
}

HLE_FUNC(coreinit, MEMCreateExpHeapEx) {
    std::lock_guard lk(g_heap_mtx);
    logf("mem: create exp heap %08X size %08X (lr=%08X)", ARG(0), ARG(1), ctx.lr);
    RET(exp_create(ARG(0), ARG(1)));
}
HLE_FUNC(coreinit, MEMDestroyExpHeap) {
    std::lock_guard lk(g_heap_mtx);
    g_exp.erase(ARG(0));
    RET(ARG(0));
}
HLE_FUNC(coreinit, MEMAllocFromExpHeapEx) { RET(heap_alloc(ARG(0), ARG(1), (int32_t)ARG(2))); }
HLE_FUNC(coreinit, MEMFreeToExpHeap) { heap_free(ARG(0), ARG(1)); }
HLE_FUNC(coreinit, MEMGetAllocatableSizeForExpHeapEx) {
    std::lock_guard lk(g_heap_mtx);
    auto it = g_exp.find(ARG(0));
    if (it == g_exp.end()) RET(0);
    uint32_t al = (uint32_t)std::abs((int32_t)ARG(1));
    if (al < 4) al = 4;
    uint32_t best = 0;
    for (auto& [a, len] : it->second.free) {
        uint32_t p = (a + al - 1) & ~(al - 1);
        if (p < a + len) best = std::max(best, (a + len - p) & ~3u);
    }
    RET(best);
}
HLE_FUNC(coreinit, MEMGetTotalFreeSizeForExpHeap) {
    std::lock_guard lk(g_heap_mtx);
    auto it = g_exp.find(ARG(0));
    uint32_t total = 0;
    if (it != g_exp.end())
        for (auto& [a, len] : it->second.free) total += len;
    RET(total);
}

HLE_FUNC(coreinit, MEMCreateFrmHeapEx) {
    std::lock_guard lk(g_heap_mtx);
    logf("mem: create frm heap %08X size %08X (lr=%08X)", ARG(0), ARG(1), ctx.lr);
    RET(frm_create(ARG(0), ARG(1)));
}
HLE_FUNC(coreinit, MEMDestroyFrmHeap) {
    std::lock_guard lk(g_heap_mtx);
    g_frm.erase(ARG(0));
    RET(ARG(0));
}
HLE_FUNC(coreinit, MEMAllocFromFrmHeapEx) { RET(heap_alloc(ARG(0), ARG(1), (int32_t)ARG(2))); }
HLE_FUNC(coreinit, MEMGetAllocatableSizeForFrmHeapEx) {
    std::lock_guard lk(g_heap_mtx);
    auto it = g_frm.find(ARG(0));
    if (it == g_frm.end()) RET(0);
    uint32_t al = std::max<uint32_t>(4, (uint32_t)std::abs((int32_t)ARG(1)));
    uint32_t p = (it->second.head + al - 1) & ~(al - 1);
    RET(p < it->second.tail ? it->second.tail - p : 0);
}

HLE_FUNC(coreinit, MEMGetBaseHeapHandle) {
    ensure_default_heaps();
    switch (ARG(0)) {
        case 0: RET(g_mem1_heap);
        case 1: RET(g_default_heap);
        case 2: RET(g_fg_heap);
        default: RET(0);
    }
}

static void default_alloc(PPCContext& ctx) { ensure_default_heaps(); RET(heap_alloc(g_default_heap, ARG(0), 0x40)); }
static void default_alloc_ex(PPCContext& ctx) { ensure_default_heaps(); RET(heap_alloc(g_default_heap, ARG(0), (int32_t)ARG(1))); }
static void default_free(PPCContext& ctx) { heap_free(g_default_heap, ARG(0)); }
HLE_FUNC(coreinit, data_MEMAllocFromDefaultHeap) { default_alloc(ctx); }
HLE_FUNC(coreinit, data_MEMAllocFromDefaultHeapEx) { default_alloc_ex(ctx); }
HLE_FUNC(coreinit, data_MEMFreeToDefaultHeap) { default_free(ctx); }

namespace { uint32_t g_exp_allocator_funcs = 0; }
static void allocator_exp_alloc(PPCContext& ctx) {
    uint32_t a = ARG(0);
    RET(heap_alloc(rd32(a + 4), ARG(1), (int32_t)rd32(a + 8)));
}
static void allocator_exp_free(PPCContext& ctx) { heap_free(rd32(ARG(0) + 4), ARG(1)); }

HLE_FUNC(coreinit, MEMInitAllocatorForExpHeap) {
    if (!g_exp_allocator_funcs) {
        g_exp_allocator_funcs = sys_alloc(8);
        wr32(g_exp_allocator_funcs, hle_make_thunk("allocator_exp_alloc", allocator_exp_alloc));
        wr32(g_exp_allocator_funcs + 4, hle_make_thunk("allocator_exp_free", allocator_exp_free));
    }
    wr32(ARG(0), g_exp_allocator_funcs);
    wr32(ARG(0) + 4, ARG(1));
    wr32(ARG(0) + 8, ARG(2));
    wr32(ARG(0) + 12, 0);
}
HLE_FUNC(coreinit, MEMAllocFromAllocator) {
    uint32_t funcs = rd32(ARG(0));
    RET(guest_call(ctx, rd32(funcs), {ARG(0), ARG(1)}));
}
HLE_FUNC(coreinit, MEMFreeToAllocator) {
    uint32_t funcs = rd32(ARG(0));
    guest_call(ctx, rd32(funcs + 4), {ARG(0), ARG(1)});
}

HLE_FUNC(coreinit, OSGetMemBound) {
    uint32_t base = 0, size = 0;
    if (ARG(0) == 1) { base = MEM1_BASE; size = MEM1_SIZE; }
    else if (ARG(0) == 2) { base = g_mem2_base; size = g_mem2_end - g_mem2_base; }
    if (ARG(1)) wr32(ARG(1), base);
    if (ARG(2)) wr32(ARG(2), size);
    logf("mem: OSGetMemBound(%u) -> %08X size %08X (lr=%08X)", ARG(0), base, size, ctx.lr);
    RET(0);
}
HLE_FUNC(coreinit, OSIsAddressValid) { RET(ARG(0) >= 0x01000000u); }
HLE_FUNC(coreinit, OSIsAddressRangeDCValid) { RET(1); }
namespace { std::atomic<bool> g_overlay{false}; }
HLE_FUNC(coreinit, OSEnableOverlayArena) {
    g_overlay = true;
    if (ARG(1)) wr32(ARG(1), 0xA0000000u);
    if (ARG(2)) wr32(ARG(2), g_overlay_size);
    RET(0);
}
HLE_FUNC(coreinit, OSIsEnabledOverlayArena) { RET(g_overlay ? 1 : 0); }

HLE_FUNC(coreinit, memcpy) { memmove(g_mem + ARG(0), g_mem + ARG(1), ARG(2)); dirty::note_write(ARG(0), ARG(2)); }
HLE_FUNC(coreinit, memmove) { memmove(g_mem + ARG(0), g_mem + ARG(1), ARG(2)); dirty::note_write(ARG(0), ARG(2)); }
HLE_FUNC(coreinit, memset) { memset(g_mem + ARG(0), (int)(ARG(1) & 0xFF), ARG(2)); dirty::note_write(ARG(0), ARG(2)); }
HLE_FUNC(coreinit, OSBlockMove) { memmove(g_mem + ARG(0), g_mem + ARG(1), ARG(2)); dirty::note_write(ARG(0), ARG(2)); }
HLE_FUNC(coreinit, OSBlockSet) { memset(g_mem + ARG(0), (int)(ARG(1) & 0xFF), ARG(2)); dirty::note_write(ARG(0), ARG(2)); }

void ppc_flush_line(uint32_t ea) { dirty::note_line(ea); }
HLE_FUNC(coreinit, DCFlushRange) { dirty::note_write(ARG(0), ARG(1)); }
HLE_FUNC(coreinit, DCFlushRangeNoSync) { dirty::note_write(ARG(0), ARG(1)); }
HLE_FUNC(coreinit, DCInvalidateRange) { dirty::note_write(ARG(0), ARG(1)); }
HLE_FUNC(coreinit, DCZeroRange) {
    memset(g_mem + (ARG(0) & ~31u), 0, (ARG(1) + (ARG(0) & 31) + 31) & ~31u);
    dirty::note_write(ARG(0), ARG(1));
}
HLE_FUNC(coreinit, OSCoherencyBarrier) {}
HLE_FUNC(coreinit, OSMemoryBarrier) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
