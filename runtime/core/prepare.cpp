#include "cemu/prepare.h"
#include "runtime.h"
#include "menu/ui.h"
#include "os/os.h"
#include <atomic>
#include <mutex>

namespace {
constexpr uint32_t kMagic = 0x52505253, kSlots = 64, kSuspects = 128, kGiveUp = 3;

struct Record {
    uint32_t magic, stops;
    uint64_t device;
    uint64_t busy[kSlots];
    struct { uint64_t id; uint32_t times, pad; } suspects[kSuspects];
};

Record* g_record = nullptr;
std::mutex g_mtx;
std::atomic<bool> g_active{false}, g_skip{false}, g_all{false};

fs::path driver_cache() { return g_cfg.user_root / "cache" / "shaderCache" / "driver" / "vk"; }

void suspect(uint64_t id) {
    auto* least = &g_record->suspects[0];
    for (auto& s : g_record->suspects) {
        if (s.id == id) { s.times++; return; }
        if (s.times < least->times) least = &s;
    }
    *least = {id, 1, 0};
}
}

void prepare_open() {
    const fs::path file = g_cfg.user_root / "cache" / "preparing.bin";
    g_record = (Record*)os::map_shared(file, sizeof(Record));
    if (!g_record) return;
    if (g_record->magic != kMagic) {
        memset(g_record, 0, sizeof *g_record);
        g_record->magic = kMagic;
    }
    bool stopped = false;
    for (uint64_t& id : g_record->busy)
        if (id) suspect(id), id = 0, stopped = true;
    if (!stopped) return;
    g_record->stops++;
    logf("shaders: the last preparation was cut short (%u in a row)", g_record->stops);
    if (g_record->stops == 2) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator(driver_cache(), ec)) fs::remove(e.path(), ec);
        logf("shaders: the driver's cache is made again");
    }
}

void prepare_device(uint64_t id) {
    if (!g_record || g_record->device == id) return;
    if (g_record->device) logf("shaders: another graphics card or driver, everything is prepared again");
    memset(g_record->suspects, 0, sizeof g_record->suspects);
    g_record->stops = 0;
    g_record->device = id;
}

bool prepare_allowed() { return !g_record || g_record->stops < kGiveUp; }

int prepare_begin(uint64_t id) {
    if (!g_record) return 0;
    std::lock_guard lk(g_mtx);
    for (auto& s : g_record->suspects)
        if (s.id == id && s.times >= 2) return -1;
    for (uint32_t i = 0; i < kSlots; i++)
        if (!g_record->busy[i]) {
            g_record->busy[i] = id;
            return (int)i + 1;
        }
    return 0;
}

void prepare_end(int slot) {
    if (slot <= 0 || !g_record) return;
    std::lock_guard lk(g_mtx);
    g_record->busy[slot - 1] = 0;
}

void prepare_leave() {
    if (g_record) memset(g_record->busy, 0, sizeof g_record->busy);
}

void prepare_active(bool on) { g_active = on && !g_cfg.prepare_only; }
bool prepare_is_active() { return g_active; }
void prepare_skip() {
    if (g_active && !g_skip.exchange(true)) logf("shaders: the rest is prepared while you play");
}
bool prepare_skipped() { return g_skip; }

void prepare_everything_now() { g_all = true; }
bool prepare_only() { return g_cfg.prepare_only; }
bool prepare_everything() { return settings().precompile || g_all || g_cfg.prepare_only; }

void prepare_finished() {
    if (g_record) g_record->stops = 0;
    if (g_cfg.prepare_only) {
        logf("shaders: all prepared");
        platform_request_quit();
    }
}
