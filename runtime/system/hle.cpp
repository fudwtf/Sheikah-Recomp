#include "core/runtime.h"
#include "core/bridge.h"
#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace {
struct HleEntry {
    HleFunc fn = nullptr;
    HleFuncEx fx = nullptr;
    void* user = nullptr;
    explicit operator bool() const { return fn || fx; }
    void operator()(PPCContext& ctx) const { if (fx) fx(ctx, user); else fn(ctx); }
};
std::unordered_map<std::string, HleEntry>& registry() {
    static std::unordered_map<std::string, HleEntry> r;
    return r;
}
std::vector<HleEntry> s_bound;
std::vector<std::string> s_names;
std::unordered_map<uint32_t, uint32_t> s_import_by_addr;
constexpr uint32_t kMaxThunks = 0x10000;
HleEntry s_thunks[kMaxThunks];
std::atomic<uint32_t> s_thunk_count{0};
std::mutex s_thunk_mtx;

void missing(PPCContext& ctx, uint32_t idx) {
    static std::mutex m;
    static std::set<uint32_t> seen;
    {
        std::lock_guard lk(m);
        if (!seen.insert(idx).second) { ctx.r[3] = 0; return; }
    }
    logf("hle: unimplemented %s (r3=%08X r4=%08X r5=%08X lr=%08X) -> 0", s_names[idx].c_str(),
         ctx.r[3], ctx.r[4], ctx.r[5], ctx.lr);
    ctx.r[3] = 0;
}
}

HleRegistrar::HleRegistrar(const char* lib, const char* name, HleFunc fn) {
    registry()[std::string(lib) + "." + name] = HleEntry{fn, nullptr, nullptr};
}

void hle_register_ex(const char* lib, const char* name, HleFuncEx fn, void* user) {
    registry()[std::string(lib) + "." + name] = HleEntry{nullptr, fn, user};
}

static uint32_t make_thunk(const char* name, HleEntry e) {
    std::lock_guard lk(s_thunk_mtx);
    uint32_t i = s_thunk_count.load(std::memory_order_relaxed);
    for (uint32_t j = 0; j < i; j++)
        if (s_thunks[j].fn == e.fn && s_thunks[j].fx == e.fx && s_thunks[j].user == e.user)
            return HLE_THUNK_BASE + j * 4;
    if (i >= kMaxThunks) fatalf("hle: out of thunk slots (%s)", name);
    s_thunks[i] = e;
    s_thunk_count.store(i + 1, std::memory_order_release);
    return HLE_THUNK_BASE + i * 4;
}
uint32_t hle_make_thunk(const char* name, HleFunc fn) { return make_thunk(name, HleEntry{fn, nullptr, nullptr}); }
uint32_t hle_make_thunk_ex(const char* name, HleFuncEx fn, void* user) {
    return make_thunk(name, HleEntry{nullptr, fn, user});
}

static HleEntry find(const char* lib, const char* name) {
    auto it = registry().find(std::string(lib) + "." + name);
    return it == registry().end() ? HleEntry{} : it->second;
}

uint32_t hle_thunk_for(const char* lib, const char* name) {
    HleEntry e = find(lib, name);
    return e ? make_thunk(name, e) : 0;
}

uint32_t hle_call(const char* lib, const char* name, std::initializer_list<uint32_t> args, uint32_t* r4) {
    HleEntry e = find(lib, name);
    if (!e) {
        logf("hle_call: %s.%s not registered", lib, name);
        return 0;
    }
    PPCContext ctx = *thread_guest_ctx();
    int i = 0;
    for (uint32_t a : args) ctx.r[3 + i++] = a;
    e(ctx);
    if (r4) *r4 = ctx.r[4];
    return ctx.r[3];
}

void ppc_build_call_table();

void hle_init() {
    ppc_build_call_table();
    s_bound.resize(g_ppc_import_count);
    s_names.resize(g_ppc_import_count);
    size_t bound = 0, data = 0;
    const bool list_imports = getenv("SHEIKAH_LIST_IMPORTS") != nullptr;
    for (uint32_t i = 0; i < g_ppc_import_count; i++) {
        const PPCImportEntry& imp = g_ppc_imports[i];
        s_names[i] = std::string(imp.lib) + "." + imp.name;
        if (imp.is_data) {
            data++;
            continue;
        }
        s_import_by_addr[imp.addr] = i;
        s_bound[i] = find(imp.lib, imp.name);
        if (s_bound[i]) bound++;
        if (list_imports)
            logf("import %s.%s -> %s", imp.lib, imp.name,
                 !s_bound[i] ? "MISSING" : s_bound[i].fx ? "cemu" : "sheikah");
    }
    for (uint32_t i = 0; i < g_ppc_import_count; i++) {
        const PPCImportEntry& imp = g_ppc_imports[i];
        if (!imp.is_data) continue;
        std::string n = imp.name;
        uint32_t value = 0;
        if (HleEntry e = find("coreinit", ("data_" + n).c_str())) value = make_thunk(imp.name, e);
        else if (n == "__gh_FOPEN_MAX") value = 20;
        wr32(imp.addr, value);
    }
    logf("hle: %zu/%zu function imports implemented, %zu data imports", bound,
         (size_t)g_ppc_import_count - data, data);
}

void ppc_call_import(PPCContext& ctx, uint32_t index) {
    if (g_cfg.trace_hle) logf("hle> %s(%08X, %08X, %08X)", s_names[index].c_str(), ctx.r[3], ctx.r[4], ctx.r[5]);
    if (const HleEntry& e = s_bound[index]) e(ctx);
    else missing(ctx, index);
}

bool hle_is_dispatch_addr(uint32_t addr) {
    if (s_import_by_addr.count(addr)) return true;
    return addr >= HLE_THUNK_BASE && addr < HLE_THUNK_BASE + kMaxThunks * 4 &&
           (addr - HLE_THUNK_BASE) / 4 < s_thunk_count.load(std::memory_order_acquire);
}

bool hle_dispatch_addr(PPCContext& ctx, uint32_t addr) {
    auto it = s_import_by_addr.find(addr);
    if (it != s_import_by_addr.end()) { ppc_call_import(ctx, it->second); return true; }
    if (addr >= HLE_THUNK_BASE && addr < HLE_THUNK_BASE + kMaxThunks * 4) {
        uint32_t i = (addr - HLE_THUNK_BASE) / 4;
        if (i >= s_thunk_count.load(std::memory_order_acquire)) return false;
        s_thunks[i](ctx);
        return true;
    }
    return false;
}

uint32_t guest_call(PPCContext& ctx, uint32_t addr, std::initializer_list<uint32_t> args) {
    uint32_t saved_lr = ctx.lr;
    int i = 0;
    for (uint32_t a : args) ctx.r[3 + i++] = a;
    ppc_call_indirect(ctx, addr);
    ctx.lr = saved_lr;
    return ctx.r[3];
}
