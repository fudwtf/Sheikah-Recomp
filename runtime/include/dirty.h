#pragma once
#include <atomic>
#include <cstdint>

namespace dirty {
constexpr uint32_t kPageShift = 10, kBlockShift = 16;

extern std::atomic<uint32_t> epoch;
extern std::atomic<uint32_t> page_gen[1u << (32 - kPageShift)];
extern std::atomic<uint32_t> block_gen[1u << (32 - kBlockShift)];
extern const bool enabled;
extern const bool verify;

struct Stats {
    uint64_t pages_hashed, uploads, upload_bytes, drained_pages, node_full_checks;
    uint64_t index_hits, index_misses, index_bytes, index_stale;
    uint64_t textures_skipped, textures_hashed, textures_stale, textures_reloaded;
    uint64_t passes, buffer_stale;
    uint64_t up_pages, up_streamout, up_create, copies_streamout, copies_node;
    uint64_t streamout_direct, streamout_barriers, upload_flushes;
};
extern Stats stats;

void note_write(uint32_t addr, uint32_t size);
void note_line(uint32_t addr);

inline uint32_t begin_read() { return epoch.fetch_add(1) + 1; }

template <uint32_t Shift>
inline bool changed_since(const std::atomic<uint32_t>* gen, uint32_t addr, uint32_t size, uint32_t stamp) {
    if (!size) return false;
    for (uint32_t i = addr >> Shift, e = (addr + size - 1) >> Shift; i <= e; i++)
        if ((int32_t)(gen[i].load(std::memory_order_acquire) - stamp) >= 0) return true;
    return false;
}
inline bool pages_changed(uint32_t addr, uint32_t size, uint32_t stamp) {
    return changed_since<kPageShift>(page_gen, addr, size, stamp);
}
inline bool blocks_changed(uint32_t addr, uint32_t size, uint32_t stamp) {
    return changed_since<kBlockShift>(block_gen, addr, size, stamp);
}

void drain(void (*fn)(uint32_t addr, uint32_t size));
}
