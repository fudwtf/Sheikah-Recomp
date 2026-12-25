#include "runtime.h"
#include "bridge.h"
#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>
#include <string>
#include "os/os.h"

namespace {
bool read_guest(uint32_t at, void* to, size_t size) {
    return at >= 0x10000000 && at < 0xF8000000 && os::read_own(g_mem + at, to, size);
}

std::string text_at(uint32_t at) {
    char text[64]{};
    if (!read_guest(at, text, sizeof text)) return {};
    const size_t length = strnlen(text, sizeof text);
    const bool plain = length > 4 && length < sizeof text && std::all_of(text, text + length, [](char c) { return c > 32 && c < 127; });
    return plain ? std::string(text, length) : std::string();
}

void names_near(const PPCContext& ctx) {
    std::vector<std::string> found;
    auto look = [&](uint32_t from, size_t count) {
        std::vector<uint32_t> words(count);
        if (!read_guest(from, words.data(), count * 4)) return;
        for (uint32_t w : words)
            if (std::string t = text_at(__builtin_bswap32(w)); !t.empty() && std::find(found.begin(), found.end(), t) == found.end() && found.size() < 48) found.push_back(std::move(t));
    };
    look(ctx.r[1], 0x500);
    for (int i = 14; i < 32; i++) look(ctx.r[i], 0x20);
    std::string line;
    for (const auto& t : found) line += " " + t;
    if (!line.empty()) logf("names nearby:%s", line.c_str());
}
}

void ppc_backtrace(PPCContext& ctx) {
    uint32_t sp = ctx.r[1];
    logf("guest backtrace (thread %08X):", ctx.thread);
    for (int i = 0; i < 24 && sp && sp < 0xFFFFFFF0u; i++) {
        uint32_t next = rd32(sp);
        if (!next || next <= sp) break;
        logf("  #%02d sp=%08X lr=%08X", i, next, rd32(next + 4));
        sp = next;
    }
    names_near(ctx);
}

namespace {
struct FnSlot { uint32_t addr; PPCFunc fn; };
FnSlot* g_fn_table = nullptr;
uint32_t g_fn_mask = 0;

inline uint32_t fn_hash(uint32_t addr) { return ((addr >> 2) * 0x9E3779B1u) >> 7; }
}

void ppc_build_call_table() {
    if (g_fn_table) return;
    uint32_t cap = 1;
    while (cap < g_ppc_func_count * 2u) cap <<= 1;
    auto* t = new FnSlot[cap]();
    for (uint32_t i = 0; i < g_ppc_func_count; i++) {
        uint32_t a = g_ppc_funcs[i].addr;
        uint32_t h = fn_hash(a) & (cap - 1);
        while (t[h].addr) h = (h + 1) & (cap - 1);
        t[h] = {a, g_ppc_funcs[i].fn};
    }
    g_fn_mask = cap - 1;
    g_fn_table = t;
    logf("ppc: indirect-call table with %u functions (%u slots)", g_ppc_func_count, cap);
}

void ppc_call_indirect(PPCContext& ctx, uint32_t addr) {
    if (g_fn_table) [[likely]] {
        for (uint32_t h = fn_hash(addr) & g_fn_mask;; h = (h + 1) & g_fn_mask) {
            const FnSlot& s = g_fn_table[h];
            if (!s.addr) break;
            if (s.addr == addr) { s.fn(ctx); return; }
        }
    } else {
        const PPCFuncEntry* b = g_ppc_funcs;
        const PPCFuncEntry* e = g_ppc_funcs + g_ppc_func_count;
        const PPCFuncEntry* it = std::lower_bound(b, e, addr, [](const PPCFuncEntry& f, uint32_t a) { return f.addr < a; });
        if (it != e && it->addr == addr) { it->fn(ctx); return; }
    }
    if (hle_dispatch_addr(ctx, addr)) return;
    if (recover_first((uint64_t)addr << 32 | ctx.lr)) {
        logf("warning: call to unknown address %08X skipped (lr=%08X r3=%08X)", addr, ctx.lr, ctx.r[3]);
        ppc_backtrace(ctx);
    }
    ctx.r[3] = 0;
}

void ppc_call_indirect_cached(PPCContext& ctx, uint32_t addr, uint64_t* cache) {
    if (g_fn_table) [[likely]] {
        for (uint32_t h = fn_hash(addr) & g_fn_mask;; h = (h + 1) & g_fn_mask) {
            const FnSlot& s = g_fn_table[h];
            if (!s.addr) break;
            if (s.addr == addr) {
                const intptr_t off = (intptr_t)(uintptr_t)s.fn - (intptr_t)PPC_NEAR;
                if (off != 0 && off == (intptr_t)(int32_t)off) {
                    uint64_t* way = __atomic_load_n(&cache[0], __ATOMIC_RELAXED) ? &cache[1] : &cache[0];
                    __atomic_store_n(way, (uint64_t)addr << 32 | (uint32_t)(int32_t)off, __ATOMIC_RELAXED);
                }
                s.fn(ctx);
                return;
            }
        }
    }
    ppc_call_indirect(ctx, addr);
}

namespace {
enum SlotKind : uint8_t { kSlotAdd, kSlotOrImm, kSlotOr, kSlotFmr, kSlotFadds, kSlotFmuls, kSlotLoad, kSlotStore, kSlotMflr, kSlotCall, kSlotCmpImm, kSlotRun };
struct SlotOp {
    SlotKind kind;
    uint8_t op, d, a, b;
    uint32_t imm, pc;
    PPCSlotHook before;
    PPCSlotRun run;
    bool operator==(const SlotOp&) const = default;
};
struct SlotLayers {
    uint32_t patch = 0, word = 0, original = 0;
    PPCSlotHook before = nullptr;
    PPCSlotRun run = nullptr;
    std::vector<std::unique_ptr<SlotOp>> made;
};
std::unique_ptr<SlotLayers[]> g_slot_layers;
std::unique_ptr<std::atomic<const SlotOp*>[]> g_slot_ops;
std::mutex g_slot_mtx;
bool (*g_slot_call)(PPCContext&, uint32_t, uint32_t) = nullptr;

int slot_index(uint32_t addr) {
    const uint32_t* end = g_ppc_slot_addrs + g_ppc_slot_count;
    const uint32_t* it = std::lower_bound(g_ppc_slot_addrs, end, addr);
    return it != end && *it == addr ? (int)(it - g_ppc_slot_addrs) : -1;
}

bool slot_decode(uint32_t addr, uint32_t ins, SlotOp& s) {
    const uint32_t op = ins >> 26, d = (ins >> 21) & 31, a = (ins >> 16) & 31, b = (ins >> 11) & 31;
    const uint32_t simm = (uint32_t)(int32_t)(int16_t)(ins & 0xFFFF), uimm = ins & 0xFFFF;
    s = {kSlotAdd, (uint8_t)op, (uint8_t)d, (uint8_t)a, (uint8_t)b, 0, addr, nullptr, nullptr};
    if (op == 14 || op == 15) s.imm = op == 14 ? simm : uimm << 16;
    else if (op == 11 && !(d & 3)) { s.kind = kSlotCmpImm; s.imm = simm; }
    else if (op == 24 || op == 25) { s.kind = kSlotOrImm; s.imm = op == 24 ? uimm : uimm << 16; }
    else if (op == 31 && ((ins >> 1) & 0x3FF) == 444 && !(ins & 1)) s.kind = kSlotOr;
    else if ((ins & 0xFC1FFFFF) == 0x7C0802A6) s.kind = kSlotMflr;
    else if (op == 63 && ((ins >> 1) & 0x3FF) == 72 && !(ins & 1)) s.kind = kSlotFmr;
    else if (op == 59 && ((ins >> 1) & 0x3FF) == 21 && !(ins & 1)) s.kind = kSlotFadds;
    else if (op == 59 && (ins & 0xF83F) == 0x32) { s.kind = kSlotFmuls; s.imm = (ins >> 6) & 31; }
    else if ((op >= 32 && op <= 45) || (op >= 48 && op <= 55)) {
        const bool store = op == 36 || op == 37 || op == 38 || op == 39 || op == 44 || op == 45 || op >= 52;
        if ((op & 1) && a == 0) return false;
        s.kind = store ? kSlotStore : kSlotLoad;
        s.imm = simm;
    } else if (op == 18 && (ins & 1)) {
        const uint32_t li = (uint32_t)((int32_t)((ins & 0x03FFFFFC) << 6) >> 6);
        s.kind = kSlotCall;
        s.imm = (ins & 2) ? li : addr + li;
    } else return false;
    return true;
}

bool slot_refresh(int k) {
    SlotLayers& l = g_slot_layers[k];
    const uint32_t addr = g_ppc_slot_addrs[k];
    SlotOp op{};
    if (l.patch) {
        if (!slot_decode(addr, l.patch, op)) return false;
    } else if (l.run) {
        op.kind = kSlotRun;
        op.pc = addr;
        op.run = l.run;
    } else if (l.word) {
        if (!slot_decode(addr, l.word, op)) return false;
    } else if (l.before) {
        if (!slot_decode(addr, l.original, op)) return false;
    } else {
        __atomic_store_n(&g_ppc_slot_on[k], 0, __ATOMIC_RELEASE);
        return true;
    }
    op.before = l.before;
    const SlotOp* use = nullptr;
    for (auto& m : l.made)
        if (*m == op) use = m.get();
    if (!use) use = l.made.emplace_back(std::make_unique<SlotOp>(op)).get();
    g_slot_ops[k].store(use, std::memory_order_release);
    __atomic_store_n(&g_ppc_slot_on[k], 1, __ATOMIC_RELEASE);
    return true;
}

template <class F> bool slot_change(uint32_t addr, F&& change) {
    const int k = slot_index(addr);
    if (k < 0) return false;
    std::lock_guard lk(g_slot_mtx);
    if (!g_slot_layers) {
        g_slot_layers = std::make_unique<SlotLayers[]>(g_ppc_slot_count);
        g_slot_ops = std::make_unique<std::atomic<const SlotOp*>[]>(g_ppc_slot_count);
    }
    change(g_slot_layers[k]);
    return slot_refresh(k);
}
}

void ppc_set_slot_call(bool (*fn)(PPCContext&, uint32_t, uint32_t)) { g_slot_call = fn; }

bool ppc_slot_patch(uint32_t addr, uint32_t ins) {
    if (slot_change(addr, [&](SlotLayers& l) { l.patch = ins; })) return true;
    slot_change(addr, [](SlotLayers& l) { l.patch = 0; });
    return false;
}

bool ppc_slot_word(uint32_t addr, uint32_t ins) {
    return slot_change(addr, [&](SlotLayers& l) { l.word = ins; });
}

bool ppc_slot_run(uint32_t addr, PPCSlotRun fn) {
    return slot_change(addr, [&](SlotLayers& l) { l.run = fn; });
}

bool ppc_slot_hook(uint32_t addr, uint32_t original, PPCSlotHook fn) {
    return slot_change(addr, [&](SlotLayers& l) { l.before = fn; l.original = original; });
}

bool ppc_slot_active(uint32_t addr) {
    const int k = slot_index(addr);
    return k >= 0 && __atomic_load_n(&g_ppc_slot_on[k], __ATOMIC_ACQUIRE);
}

PPCSlotResult ppc_slot_interpret(PPCContext& ctx, uint32_t addr) {
    const int k = slot_index(addr);
    const SlotOp* s = k < 0 ? nullptr : g_slot_ops[k].load(std::memory_order_acquire);
    if (!s) return PPCSlotResult::InMemory;
    if (g_slot_layers[k].patch || !(s->run || g_slot_layers[k].word)) {
        if (s->before) s->before(ctx);
        return PPCSlotResult::InMemory;
    }
    return ppc_slot_exec(ctx, (uint32_t)k, 0) ? PPCSlotResult::Leave : PPCSlotResult::Next;
}

bool ppc_slot_exec(PPCContext& ctx, uint32_t k, uint32_t ret) {
    const SlotOp& s = *g_slot_ops[k].load(std::memory_order_acquire);
    if (s.before) s.before(ctx);
    switch (s.kind) {
    case kSlotRun: return s.run(ctx);
    case kSlotAdd: ctx.r[s.d] = (s.a ? ctx.r[s.a] : 0u) + s.imm; return false;
    case kSlotOrImm: ctx.r[s.a] = ctx.r[s.d] | s.imm; return false;
    case kSlotOr: ctx.r[s.a] = ctx.r[s.d] | ctx.r[s.b]; return false;
    case kSlotMflr: ctx.r[s.d] = ctx.lr; return false;
    case kSlotFmr: ctx.f[s.d].ps0 = ctx.f[s.b].ps0; return false;
    case kSlotCmpImm: ctx.cmp_s(s.d >> 2, (int32_t)ctx.r[s.a], (int32_t)s.imm); return false;
    case kSlotFadds: ctx.f[s.d].ps0 = ctx.f[s.d].ps1 = (double)(float)(ctx.f[s.a].ps0 + ctx.f[s.b].ps0); return false;
    case kSlotFmuls: ctx.f[s.d].ps0 = ctx.f[s.d].ps1 = (double)(float)(ctx.f[s.a].ps0 * round25(ctx.f[s.imm].ps0)); return false;
    case kSlotCall: ctx.lr = s.pc + 4; return g_slot_call(ctx, s.imm, ret);
    case kSlotLoad: case kSlotStore: break;
    }
    const uint32_t ea = (s.a ? ctx.r[s.a] : 0u) + s.imm;
    const uint32_t r = s.d;
    switch (s.op & ~1u) {
    case 32: ctx.r[r] = rd32(ea); break;
    case 34: ctx.r[r] = rd8(ea); break;
    case 36: wr32(ea, ctx.r[r]); break;
    case 38: wr8(ea, (uint8_t)ctx.r[r]); break;
    case 40: ctx.r[r] = rd16(ea); break;
    case 42: ctx.r[r] = (uint32_t)(int32_t)(int16_t)rd16(ea); break;
    case 44: wr16(ea, (uint16_t)ctx.r[r]); break;
    case 48: ctx.f[r].ps0 = ctx.f[r].ps1 = rdf32d(ea); break;
    case 50: ctx.f[r].ps0 = rdf64(ea); break;
    case 52: wrf32d(ea, ctx.f[r].ps0); break;
    case 54: wrf64(ea, ctx.f[r].ps0); break;
    }
    if (s.op & 1) ctx.r[s.a] = ea;
    return false;
}

void ppc_syscall(PPCContext& ctx, uint32_t pc) {
    logf("syscall at %08X (r0=%08X) ignored", pc, ctx.r[0]);
}

void ppc_tw(PPCContext& ctx, uint32_t to, uint32_t a, uint32_t b, uint32_t pc) {
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    bool trap = ((to & 16) && sa < sb) || ((to & 8) && sa > sb) || ((to & 4) && a == b) ||
                ((to & 2) && a < b) || ((to & 1) && a > b);
    if (!trap || !recover_first(pc)) return;
    logf("warning: guest trap at %08X passed (lr=%08X)", pc, ctx.lr);
    ppc_backtrace(ctx);
}

void ppc_rfi(PPCContext& ctx) {
    if (recover_first(ctx.lr)) logf("warning: rfi in user code passed (lr=%08X)", ctx.lr);
}

void ppc_unimplemented(PPCContext& ctx, uint32_t pc, uint32_t ins) {
    ppc_backtrace(ctx);
    fatalf("unimplemented instruction %08X at %08X (lr=%08X)", ins, pc, ctx.lr);
}

uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr) {
    switch (spr) {
        case 1007: return ctx.core;
        case 1008: case 1009: case 920: return 0;
        default: return 0;
    }
}
void ppc_mtspr(PPCContext&, uint32_t, uint32_t) {}

uint32_t ppc_mftb(int upper) {
    uint64_t t = os_time_ticks();
    return upper ? (uint32_t)(t >> 32) : (uint32_t)t;
}

void ppc_stwcx(PPCContext& ctx, uint32_t ea, uint32_t v) {
    bool ok = false;
    if (ctx.reserve_addr == ea) {
        uint32_t expect = __builtin_bswap32(ctx.reserve_val), desired = __builtin_bswap32(v);
        ok = __atomic_compare_exchange_n((uint32_t*)(g_mem + ea), &expect, desired, false,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    ctx.reserve_addr = 0xFFFFFFFF;
    ctx.crb[0] = 0; ctx.crb[1] = 0; ctx.crb[2] = ok; ctx.crb[3] = ctx.so;
}

void ppc_lswi(PPCContext& ctx, uint32_t rd, uint32_t ea, uint32_t n) {
    uint32_t r = rd - 1, shift = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (i % 4 == 0) { r = (r + 1) & 31; ctx.r[r] = 0; shift = 24; }
        ctx.r[r] |= (uint32_t)rd8(ea + i) << shift;
        shift -= 8;
    }
}
void ppc_stswi(PPCContext& ctx, uint32_t rs, uint32_t ea, uint32_t n) {
    uint32_t r = rs - 1, shift = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (i % 4 == 0) { r = (r + 1) & 31; shift = 24; }
        wr8(ea + i, (uint8_t)(ctx.r[r] >> shift));
        shift -= 8;
    }
}

double ppc_fctiw(PPCContext& ctx, double v, int truncate) {
    int32_t i;
    if (std::isnan(v)) i = INT32_MIN;
    else if (v >= 2147483647.0) i = INT32_MAX;
    else if (v <= -2147483648.0) i = INT32_MIN;
    else if (truncate) i = (int32_t)v;
    else {
        switch (ctx.fpscr & 3) {
            case 0: i = (int32_t)std::nearbyint(v); break;
            case 1: i = (int32_t)v; break;
            case 2: i = (int32_t)std::ceil(v); break;
            default: i = (int32_t)std::floor(v); break;
        }
    }
    return bitsf64(0xFFF8000000000000ull | (uint32_t)i);
}

namespace {
struct PsqScales {
    double pow2[64];
    double inv[64];
    PsqScales() {
        for (int i = 0; i < 64; i++) {
            int s = i & 0x20 ? i - 64 : i;
            pow2[i] = std::ldexp(1.0, s);
            inv[i] = std::ldexp(1.0, -s);
        }
    }
};
const PsqScales g_psq;

template <typename T>
inline T clampq(double v) {
    if (!(v > (double)std::numeric_limits<T>::min())) return v != v ? 0 : std::numeric_limits<T>::min();
    if (v >= (double)std::numeric_limits<T>::max()) return std::numeric_limits<T>::max();
    return (T)v;
}

inline double ps_load_one(uint32_t ea, uint32_t type, double inv, uint32_t& size) {
    switch (type) {
        case 4: size = 1; return (double)rd8(ea) * inv;
        case 5: size = 2; return (double)rd16(ea) * inv;
        case 6: size = 1; return (double)(int8_t)rd8(ea) * inv;
        case 7: size = 2; return (double)(int16_t)rd16(ea) * inv;
        default: size = 4; return rdf32d(ea);
    }
}

inline uint32_t ps_store_one(uint32_t ea, uint32_t type, double scale, double v) {
    switch (type) {
        case 4: wr8(ea, clampq<uint8_t>(v * scale)); return 1;
        case 5: wr16(ea, clampq<uint16_t>(v * scale)); return 2;
        case 6: wr8(ea, (uint8_t)clampq<int8_t>(v * scale)); return 1;
        case 7: wr16(ea, (uint16_t)clampq<int16_t>(v * scale)); return 2;
        default: wrf32d(ea, v); return 4;
    }
}
}

void ppc_psq_load_q(PPCContext& ctx, uint32_t ea, uint32_t fd, uint32_t w, uint32_t gqr) {
    uint32_t q = ctx.gqr[gqr];
    uint32_t type = (q >> 16) & 7;
    double inv = g_psq.inv[(q >> 24) & 0x3F];
    uint32_t sz;
    ctx.f[fd].ps0 = ps_load_one(ea, type, inv, sz);
    ctx.f[fd].ps1 = w ? 1.0 : ps_load_one(ea + sz, type, inv, sz);
}

void ppc_psq_store_q(PPCContext& ctx, uint32_t ea, uint32_t fs, uint32_t w, uint32_t gqr) {
    uint32_t q = ctx.gqr[gqr];
    uint32_t type = q & 7;
    double scale = g_psq.pow2[(q >> 8) & 0x3F];
    uint32_t sz = ps_store_one(ea, type, scale, ctx.f[fs].ps0);
    if (!w) ps_store_one(ea + sz, type, scale, ctx.f[fs].ps1);
}

void ppc_psq_load_qs(PPCContext& ctx, uint32_t ea, float* out, uint32_t w, uint32_t gqr) {
    const uint32_t q = ctx.gqr[gqr], type = (q >> 16) & 7;
    const double inv = g_psq.inv[(q >> 24) & 0x3F];
    uint32_t sz;
    out[0] = (float)ps_load_one(ea, type, inv, sz);
    out[1] = w ? 1.0f : (float)ps_load_one(ea + sz, type, inv, sz);
}

void ppc_psq_store_qs(PPCContext& ctx, uint32_t ea, double a, double b, uint32_t w, uint32_t gqr) {
    const uint32_t q = ctx.gqr[gqr], type = q & 7;
    const double scale = g_psq.pow2[(q >> 8) & 0x3F];
    const uint32_t sz = ps_store_one(ea, type, scale, a);
    if (!w) ps_store_one(ea + sz, type, scale, b);
}

double fres_espresso(double input);
double frsqrte_espresso(double input);

double ppc_frsqrte(double input) { return frsqrte_espresso(input); }
double ppc_fres(double input) { return fres_espresso(input); }

#ifndef PPC_SEPARATE_GAME
uint8_t g_ppc_patched[kPPCPatchedSize];
#endif
namespace {
void (*g_patched_fn)(PPCContext&, uint32_t) = nullptr;
}

const PPCFuncEntry* ppc_func_containing(uint32_t addr) {
    const PPCFuncEntry* b = g_ppc_funcs;
    const PPCFuncEntry* e = g_ppc_funcs + g_ppc_func_count;
    const PPCFuncEntry* it = std::upper_bound(b, e, addr, [](uint32_t a, const PPCFuncEntry& f) { return a < f.addr; });
    return it == b ? nullptr : it - 1;
}

bool ppc_is_overridden(uint32_t addr) {
    uint32_t off = addr - kPPCCodeBase;
    return off < kPPCCodeLimit - kPPCCodeBase && (g_ppc_patched[off >> 5] >> ((off >> 2) & 7) & 1);
}

PPCFunc ppc_native_entry(uint32_t addr) {
    if (!ppc_is_overridden(addr)) {
        const PPCFuncEntry* f = ppc_func_containing(addr);
        if (f && f->addr == addr) return f->fn;
    }
    return nullptr;
}

void ppc_override_function(uint32_t entry, void (*fn)(PPCContext&, uint32_t)) {
    uint32_t off = entry - kPPCCodeBase;
    if (off >= kPPCCodeLimit - kPPCCodeBase) return;
    g_patched_fn = fn;
    __atomic_fetch_or(&g_ppc_patched[off >> 5], (uint8_t)(1u << ((off >> 2) & 7)), __ATOMIC_RELEASE);
}

void ppc_run_patched(PPCContext& ctx, uint32_t addr) {
    if (!ppc_is_overridden(addr)) {
        const PPCFuncEntry* f = ppc_func_containing(addr);
        if (f && f->addr == addr) { f->fn(ctx); return; }
    }
    g_patched_fn(ctx, addr);
}
