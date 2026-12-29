#include "core/bridge.h"
#include "core/runtime.h"
#include <map>
bool probe_slot_run(uint32_t at, PPCSlotRun fn);
bool probe_slot_word(uint32_t at, uint32_t ins);
#define tweaks_start game_tweaks_start
#define ppc_slot_run probe_slot_run
#define ppc_slot_word probe_slot_word
#include "game/tweaks.cpp"
#undef tweaks_start
#undef ppc_slot_run
#undef ppc_slot_word
#include "probe.h"
bool ppc_is_overridden(uint32_t addr);
void ppc_override_function(uint32_t entry, void (*fn)(PPCContext&, uint32_t));
const PPCFuncEntry* ppc_func_containing(uint32_t addr);
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <vector>

namespace {
constexpr uint32_t kPlace = 0x60, kSpeed = 0xD0, kSpin = 0xE0, kMass = 0xCC;
double g_clock = 0;

struct Track {
    enum { Off, Waiting, Holding, Flying, Resting, Leaving, Finished } state = Off;
    ProbeLaunch launch;
    std::string name;
    std::vector<uint32_t> bodies;
    uint32_t world = 0;
    ProbeVec push, last;
    float time = 0, still = 0, leaving = 0;
};
std::vector<Track> g_tracks;
std::mutex g_track_lock;
std::set<uint32_t> g_seen;

ProbeVec vec(uint32_t at) { return {rdf32(at), rdf32(at + 4), rdf32(at + 8)}; }
void put(uint32_t at, ProbeVec v) { wrf32(at, v.x); wrf32(at + 4, v.y); wrf32(at + 8, v.z); }
float far(ProbeVec a, ProbeVec b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

std::string g_shots;

void follow_shot(uint32_t body) {
    if (g_shots.empty()) return;
    const ProbeVec at = vec(body + kPlace), v = vec(body + kSpeed);
    if (far(v, {}) < 8 || far(v, {}) > 500) return;
    probe_out("A %s %.5f %.5f %.4f %.4f %.4f %.4f %.4f %.4f %u %u", g_shots.c_str(), g_clock, g_pace.over1 / 30, at.x, at.y, at.z, v.x, v.y, v.z, body, rd8(body + 8));
}

struct Watch { std::string name; ProbeVec at; float reach; };
std::vector<Watch> g_watches;
std::mutex g_watch_lock;

void follow_watch(uint32_t body) {
    std::lock_guard lk(g_watch_lock);
    if (g_watches.empty()) return;
    const ProbeVec at = vec(body + kPlace), v = vec(body + kSpeed), s = vec(body + kSpin);
    for (const Watch& w : g_watches)
        if (far(at, w.at) < w.reach)
            probe_out("M %s %.5f %08X %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %u", w.name.c_str(), g_clock, body, at.x, at.y, at.z, v.x, v.y, v.z, s.x, s.y, s.z, rd8(body + 8));
}

ProbeVec g_kick_at, g_kick;
int g_kick_left = 0;

void kick(uint32_t body) {
    if (!g_kick_left || rd8(body + 8) != 7 || far(vec(body + kPlace), g_kick_at) > 2.5f) return;
    logf("probe: body %08X kicked, speed was %.2f %.2f %.2f", body, rdf32(body + kSpeed), rdf32(body + kSpeed + 4), rdf32(body + kSpeed + 8));
    put(body + kSpeed, g_kick);
    g_kick_left--;
}

std::map<uint32_t, ProbeTally> g_census;
std::mutex g_census_lock;
bool g_counting = false;

void count_body(uint32_t body) {
    if (!g_counting) return;
    std::lock_guard lk(g_census_lock);
    ProbeTally& t = g_census[body];
    t.kind = rd8(body + 8);
    t.add(g_clock, vec(body + kPlace), far(vec(body + kSpin), {}));
}

void notice(uint32_t body) {
    follow_shot(body);
    count_body(body);
    follow_watch(body);
    kick(body);
    std::lock_guard lk(g_track_lock);
    if (g_tracks.empty() || !g_seen.insert(body).second) return;
    const int kind = rd8(body + 8);
    const ProbeVec at = vec(body + kPlace);
    for (Track& t : g_tracks) {
        if ((t.state != Track::Waiting && t.state != Track::Holding) || far(at, t.launch.from) > 1.9f) continue;
        logf("probe: %s has body %08X of kind %d, 1/mass %.5f", t.name.c_str(), body, kind, rdf32(body + kMass));
        if (kind == 4 || kind == 7 || rdf32(body + kMass) <= 0) return;
        if (t.state == Track::Waiting) { t.state = Track::Holding; t.time = 0; t.push = {}; t.last = at; }
        t.bodies.push_back(body);
        return;
    }
}

void before_step() {
    std::lock_guard lk(g_track_lock);
    const bool all_done = std::all_of(g_tracks.begin(), g_tracks.end(), [](const Track& t) { return t.state >= Track::Leaving; });
    for (Track& t : g_tracks) {
        if (t.state != Track::Leaving || !all_done) t.leaving = 0;
        if (t.state == Track::Holding) {
            const bool go = t.time >= t.launch.hold;
            for (uint32_t b : t.bodies) {
                put(b + kSpeed, go ? t.launch.speed : t.push);
                put(b + kSpin, go ? t.launch.spin : ProbeVec{});
            }
            if (go) {
                const ProbeVec at = vec(t.bodies[0] + kPlace);
                t.state = Track::Flying;
                t.time = t.still = 0;
                probe_out("S %s 0 0 %.4f %.4f %.4f %.4f %.4f %.4f 0 0 0", t.name.c_str(), at.x, at.y, at.z, t.launch.speed.x, t.launch.speed.y, t.launch.speed.z);
            }
        } else if (t.state == Track::Leaving && all_done) {
            for (uint32_t b : t.bodies) put(b + kSpeed, {-150, 120, 0});
        }
    }
}

void follow(Track& t, uint32_t world) {
    const uint32_t b = t.bodies[0];
    const ProbeVec at = vec(b + kPlace), v = vec(b + kSpeed), w = vec(b + kSpin);
    if (!t.world && far(at, t.last) > 1e-6f) t.world = world;
    if (world != t.world) return;
    const float step = rdf32(world + 0x44);
    t.time += step;
    const ProbeVec moved = {at.x - t.last.x, at.y - t.last.y, at.z - t.last.z};
    t.last = at;
    if (t.state == Track::Holding) {
        const ProbeVec from = t.launch.from;
        const float pull = std::min(6.0f, 0.3f / step);
        const auto aim = [&](float push, float went, float left) { return std::clamp(left * pull + push - went / step, -3.0f, 3.0f); };
        t.push = {aim(t.push.x, moved.x, from.x - at.x), aim(t.push.y, moved.y, from.y - at.y), aim(t.push.z, moved.z, from.z - at.z)};
    } else if (t.state == Track::Flying) {
        const float speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), spin = std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z);
        probe_out("S %s %.5f %.5f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", t.name.c_str(), t.time, step, at.x, at.y, at.z, v.x, v.y, v.z, w.x, w.y, w.z);
        t.still = speed < 0.08f && spin < 0.15f ? t.still + step : 0;
        if (t.still > 0.3f || t.time > t.launch.seconds) {
            probe_out("E %s %s", t.name.c_str(), t.still > 0.3f ? "rest" : "time");
            t.state = Track::Leaving;
            t.time = 0;
        }
    } else if (t.state == Track::Leaving && (t.leaving += step) > 0.7f) t.state = Track::Finished;
}

void after_step(uint32_t world) {
    std::lock_guard lk(g_track_lock);
    for (Track& t : g_tracks)
        if (!t.bodies.empty() && t.state != Track::Finished) follow(t, world);
}

bool spun_moves(PPCContext& ctx) { notice(ctx.r[18]); ctx.r[6] = ctx.r[18] + 0x10; return false; }
bool loose_moves(PPCContext& ctx) { notice(ctx.r[18]); ctx.r[3] = ctx.r[25]; return false; }
bool step_begins(PPCContext& ctx) { before_step(); set(ctx, 1, rdf32(ctx.r[31] + 0x44)); return false; }
bool step_ended(PPCContext& ctx) { after_step(ctx.r[31]); ctx.r[5] = rd8(ctx.r[31] + 0x40); return false; }
bool our_spun_moves(PPCContext& ctx) { notice(ctx.r[18]); return on_spun_move(ctx); }
bool our_loose_moves(PPCContext& ctx) { notice(ctx.r[18]); return on_loose_move(ctx); }
bool our_step_begins(PPCContext& ctx) { before_step(); return on_world_step(ctx); }
bool our_step_ended(PPCContext& ctx) { after_step(ctx.r[31]); return on_world_stepped(ctx); }

bool our_hinge(PPCContext& ctx) {
    const uint32_t body = rd32(ctx.r[29] + 0x14), entity = rd32(body + 0x70);
    if (g_kick_left && entity && far(vec(entity + 0x120), g_kick_at) < 3) {
        logf("probe: hinged body %08X kicked at %.2f, speed was %.2f", body, rdf32(entity + 0x124), rdf32(entity + 0x1B4));
        put(entity + 0x1B0, g_kick);
        g_kick_left = 0;
    }
    return on_hinge_speed<0x03488BE0, true>(ctx);
}

bool frame_begins(PPCContext& ctx) {
    const bool left = on_frame(ctx);
    g_clock += g_pace.over1 / 30;
    return left;
}
}

double probe_clock() { return g_clock; }
float probe_frame_step() { return g_pace.over1 / 30; }

void probe_out(const char* fmt, ...) {
    static std::mutex lock;
    static FILE* f = fopen("trials.txt", "w");
    if (!f) return;
    std::lock_guard lk(lock);
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fflush(f);
}

void probe_kick(ProbeVec link, ProbeVec speed) { std::lock_guard lk(g_track_lock); g_kick_at = link; g_kick = speed; g_kick_left = 1; }
std::atomic<int> g_trace_phase{0};
std::mutex g_trace_lock;

void first_call(PPCContext& ctx, uint32_t addr) {
    const uint32_t off = addr - kPPCCodeBase;
    const uint8_t bit = (uint8_t)(1u << ((off >> 2) & 7));
    if (__atomic_fetch_and(&g_ppc_patched[off >> 5], (uint8_t)~bit, __ATOMIC_ACQ_REL) & bit)
        if (const int phase = g_trace_phase; phase > 1) {
            std::lock_guard lk(g_trace_lock);
            probe_out("F %d %08X from %08X", phase, addr, (uint32_t)ctx.lr);
        }
    const PPCFuncEntry* f = ppc_func_containing(addr);
    if (f && f->addr == addr) f->fn(ctx);
}

std::vector<uint32_t> hex_list(const char* name) {
    std::vector<uint32_t> v;
    for (const char* s = getenv(name); s && *s;) {
        char* end;
        v.push_back(strtoul(s, &end, 16));
        s = *end ? end + 1 : end;
    }
    return v;
}

int body_words(char* out, size_t size) {
    static const std::vector<uint32_t> bodies = hex_list("PROBE_BODIES");
    int n = 0;
    for (uint32_t b : bodies)
        if (const uint32_t e = rd32(b + 0x70)) {
            n += snprintf(out + n, size - n, " [%.5f %.4f]", rdf32(e + 0x124), rdf32(e + 0x1B4));
            const uint32_t joints = rd16(e + 0xAC) ? rd32(e + 0xA8) : 0, joint = joints ? rd32(joints) : 0, made = joint ? rd32(joint + 0xC) : 0;
            if (made >= 0x10000000 && made < 0x90000000) n += snprintf(out + n, size - n, " joint at %.5f %.5f %.5f arm %.5f", rdf32(made + 0x90), rdf32(made + 0x94), rdf32(made + 0x98), rdf32(made + 0x54));
        }
    return n;
}

void dump_once() {
    static std::atomic<bool> done{false};
    const char* what = getenv("PROBE_DUMP");
    if (!what || done.exchange(true)) return;
    const auto real = [](uint32_t at) { return at >= 0x10000000 && at < 0x90000000; };
    const auto text = [&](uint32_t at) {
        std::string s;
        for (; real(at) && s.size() < 40 && rd8(at) >= 32 && rd8(at) < 127; at++) s += (char)rd8(at);
        return s.size() > 3 ? " \"" + s + "\"" : std::string();
    };
    for (const char* s = what; *s;) {
        char* end;
        uint32_t at = strtoul(s, &end, 16);
        while (*end == '/') { const uint32_t step = strtoul(end + 1, &end, 16); at = real(at) ? rd32(at + step) : 0; }
        const uint32_t size = *end == ':' ? strtoul(end + 1, &end, 16) : 0x100;
        s = *end ? end + 1 : end;
        for (uint32_t i = 0; real(at) && i < size; i += 4) {
            const uint32_t w = rd32(at + i);
            if (w) probe_out("D %08X +%03X %08X %.5g%s%s", at, i, w, std::bit_cast<float>(w), text(w).c_str(), real(w) ? text(rd32(w)).c_str() : "");
        }
    }
}

void every_call(PPCContext& ctx, uint32_t addr) {
    const uint32_t self = ctx.r[3], from = (uint32_t)ctx.lr, given[] = {ctx.r[4], ctx.r[5]};
    const uint32_t off = addr - kPPCCodeBase;
    const uint8_t bit = (uint8_t)(1u << ((off >> 2) & 7));
    char bodies[400] = "";
    if (g_trace_phase > 1) dump_once();
    if (g_trace_phase > 1) body_words(bodies, sizeof bodies);
    __atomic_fetch_and(&g_ppc_patched[off >> 5], (uint8_t)~bit, __ATOMIC_ACQ_REL);
    ppc_func_containing(addr)->fn(ctx);
    __atomic_fetch_or(&g_ppc_patched[off >> 5], bit, __ATOMIC_ACQ_REL);
    static const std::vector<uint32_t> words = hex_list("PROBE_WORDS"), wanted = hex_list("PROBE_FROM");
    if (g_trace_phase < 2 || (!wanted.empty() && std::find(wanted.begin(), wanted.end(), from) == wanted.end())) return;
    char more[1200];
    int n = snprintf(more, sizeof more, "%s", bodies);
    if (n) n += snprintf(more + n, sizeof more - n, " then") + body_words(more + n + 5, sizeof more - n - 5);
    const auto real = [](uint32_t at) { return at >= 0x10000000 && at < 0x90000000; };
    for (uint32_t v : given)
        if (real(v)) n += snprintf(more + n, sizeof more - n, " (%.9g %.9g %.9g)", rdf32(v), rdf32(v + 4), rdf32(v + 8));
    if (self >= 0x10000000 && self < 0x90000000)
        for (uint32_t w : words) n += snprintf(more + n, sizeof more - n, " %X:%08X", w, rd32(self + w));
    std::lock_guard lk(g_trace_lock);
    probe_out("C %08X from %08X self %08X gives %08X %g%s", addr, from, self, ctx.r[3], ctx.f[1].ps0, more);
}

uint32_t sought() {
    static const std::vector<uint32_t> path = hex_list("PROBE_SEEK");
    uint32_t at = path[0];
    for (size_t i = 1; i < path.size(); i++) {
        if (at < 0x10000000 || at >= 0x90000000) return 0;
        at = i + 1 < path.size() ? rd32(at + path[i]) : at + path[i];
    }
    return at;
}

void seek_call(PPCContext& ctx, uint32_t addr) {
    const PPCFuncEntry* f = ppc_func_containing(addr);
    if (!f || f->addr != addr) return;
    if (g_trace_phase < 2) {
        const uint32_t at = addr - kPPCCodeBase;
        const uint8_t own = (uint8_t)(1u << ((at >> 2) & 7));
        __atomic_fetch_and(&g_ppc_patched[at >> 5], (uint8_t)~own, __ATOMIC_ACQ_REL);
        f->fn(ctx);
        __atomic_fetch_or(&g_ppc_patched[at >> 5], own, __ATOMIC_ACQ_REL);
        return;
    }
    static std::atomic<int> threads{0};
    thread_local int thread = threads++, depth = 0;
    static const bool seeking = getenv("PROBE_SEEK");
    const uint32_t off = addr - kPPCCodeBase, from = (uint32_t)ctx.lr, self = ctx.r[3], at = seeking ? sought() : 0, old = at ? rd32(at) : 0;
    const uint8_t bit = (uint8_t)(1u << ((off >> 2) & 7));
    __atomic_fetch_and(&g_ppc_patched[off >> 5], (uint8_t)~bit, __ATOMIC_ACQ_REL);
    static const char* const name = getenv("PROBE_SELF");
    const auto named = [&] {
        const auto real = [](uint32_t v) { return v >= 0x10000000 && v < 0x90000000 && !(v & 3); };
        const auto is = [&](uint32_t body) {
            if (!real(body) || !real(rd32(body + 0x64)) || rd32(body + 0x74) != 0x102CB6C8) return false;
            const uint32_t s = rd32(rd32(body + 0x64));
            for (int i = 0; name[i]; i++)
                if (s < 0x10000000 || s >= 0x90000000 || rd8(s + i) != (uint8_t)name[i]) return false;
            return true;
        };
        return name && real(self) && (is(self) || is(self - 0x70) || is(rd32(self + 0xC)));
    };
    if (named()) {
        char vector[80] = "";
        if (const uint32_t v = ctx.r[4]; v >= 0x10000000 && v < 0x90000000) snprintf(vector, sizeof vector, " (%.6g %.6g %.6g)", rdf32(v), rdf32(v + 4), rdf32(v + 8));
        std::lock_guard lk(g_trace_lock);
        probe_out("S %d.%d %08X from %08X self %08X f1 %.6g r4 %08X%s", thread, depth, addr, from, self, ctx.f[1].ps0, ctx.r[4], vector);
    }
    depth++;
    f->fn(ctx);
    depth--;
    __atomic_fetch_or(&g_ppc_patched[off >> 5], bit, __ATOMIC_ACQ_REL);
    const uint32_t now = at ? rd32(at) : 0;
    if (old == now) return;
    std::lock_guard lk(g_trace_lock);
    probe_out("W %d.%d %08X from %08X self %08X: %.6f to %.6f", thread, depth, addr, from, self, std::bit_cast<float>(old), std::bit_cast<float>(now));
}

void probe_trace(int phase) {
    g_trace_phase = phase;
    if (getenv("PROBE_SEEK") || getenv("PROBE_SELF")) {
        if (phase != 1) return;
        const std::vector<uint32_t> range = hex_list("PROBE_RANGE");
        const auto inside = [&](uint32_t at) {
            for (size_t k = 0; k + 1 < range.size(); k += 2)
                if (at >= range[k] && at < range[k + 1]) return true;
            return range.empty();
        };
        for (uint32_t i = 0; i < g_ppc_func_count; i++)
            if (const uint32_t at = g_ppc_funcs[i].addr; inside(at) && !ppc_is_overridden(at)) ppc_override_function(at, seek_call);
        return;
    }
    if (const std::vector<uint32_t> calls = hex_list("PROBE_CALLS"); !calls.empty()) {
        for (uint32_t at : calls) {
            const PPCFuncEntry* f = ppc_func_containing(at);
            if (phase == 1 && f && f->addr == at) ppc_override_function(at, every_call);
        }
        return;
    }
    if (phase != 1) return;
    for (uint32_t i = 0; i < g_ppc_func_count; i++)
        if (!ppc_is_overridden(g_ppc_funcs[i].addr)) ppc_override_function(g_ppc_funcs[i].addr, first_call);
}

void probe_watch(const std::string& name, ProbeVec at, float reach) {
    std::lock_guard lk(g_watch_lock);
    if (name.empty()) g_watches.clear();
    else g_watches.push_back({name, at, reach});
}

void ProbeTally::add(double now, ProbeVec at, double spin) {
    if (!seen++) { first = last = low = high = at; begun = ended = now; return; }
    const double passed = now - ended;
    if (passed < 1e-5) return;
    const ProbeVec v = {float((at.x - last.x) / passed), float((at.y - last.y) / passed), float((at.z - last.z) / passed)};
    path += far(at, last);
    turned += spin * passed;
    jolt += far(v, before);
    if (v.x * before.x + v.y * before.y + v.z * before.z < -1e-3f) reversals++;
    low = {std::min(low.x, at.x), std::min(low.y, at.y), std::min(low.z, at.z)};
    high = {std::max(high.x, at.x), std::max(high.y, at.y), std::max(high.z, at.z)};
    before = v;
    last = at;
    ended = now;
}

void probe_census(bool on) {
    std::lock_guard lk(g_census_lock);
    if (on) g_census.clear();
    else for (const auto& [body, t] : g_census) probe_tally("", "body", "-", body, t);
    g_counting = on;
}

void probe_tally(const std::string& tag, const char* kind, const std::string& name, uint32_t id, const ProbeTally& t) {
    const double time = t.ended - t.begun;
    if (time < 1 || (t.path < 0.02 && t.turned < 0.02)) return;
    probe_out("Z %s %s %08X %d %.3f %d %.4f %.4f %.4f %.4f %d %.2f %.2f %.2f", kind, name.c_str(), id, t.kind, time, t.seen, t.path, far(t.high, t.low), far(t.last, t.first), t.turned, t.reversals, t.last.x, t.last.y, t.last.z);
}

void probe_shots(const std::string& name) { std::lock_guard lk(g_track_lock); g_shots = name; }

void probe_expect(const std::string& name, const ProbeLaunch& launch) {
    std::lock_guard lk(g_track_lock);
    if (g_tracks.empty()) g_seen.clear();
    Track t;
    t.name = name;
    t.launch = launch;
    t.state = Track::Waiting;
    g_tracks.push_back(t);
}

bool probe_landed(bool late) {
    std::lock_guard lk(g_track_lock);
    for (Track& t : g_tracks) {
        if (late && t.state == Track::Waiting) { probe_out("X %s", t.name.c_str()); t.state = Track::Finished; }
        if (t.state != Track::Finished) return false;
    }
    return true;
}

void probe_clear() {
    std::lock_guard lk(g_track_lock);
    g_tracks.clear();
}

const bool g_real_pack = getenv("PROBE_PACK") != nullptr;
bool g_noting = false;
std::map<uint32_t, PPCSlotRun> g_our_runs;
std::map<uint32_t, uint32_t> g_our_words;

bool skipped(uint32_t at) {
    static const std::vector<uint32_t> out = hex_list("PROBE_SKIP");
    return std::find(out.begin(), out.end(), at) != out.end();
}

bool probe_slot_run(uint32_t at, PPCSlotRun fn) {
    if (skipped(at)) return true;
    if (!g_noting) return ppc_slot_run(at, fn);
    g_our_runs[at] = fn;
    return true;
}

bool probe_slot_word(uint32_t at, uint32_t ins) {
    if (!g_noting) return ppc_slot_word(at, ins);
    g_our_words[at] = ins;
    return true;
}

namespace {
struct Values {
    PPCContext& ctx;
    const PPCContext was;
    const uint32_t room = sys_alloc(0x10000, 32), mid = room + 0x4000;
    uint32_t seed = 1;
    std::map<uint32_t, uint32_t> spare;
    std::map<uint32_t, std::pair<long, long>> result;

    explicit Values(PPCContext& c) : ctx(c), was(c) {}

    uint32_t dice() { seed ^= seed << 13; seed ^= seed >> 17; return seed ^= seed << 5; }
    float between(float lo, float hi) { return lo + (hi - lo) * (dice() >> 8) / 16777216.0f; }

    static uint32_t slot(uint32_t at) { return (uint32_t)(std::lower_bound(g_ppc_slot_addrs, g_ppc_slot_addrs + g_ppc_slot_count, at) - g_ppc_slot_addrs); }

    bool ready(uint32_t at) {
        static constexpr uint32_t kSpare[] = {0x0335FD9C, 0x0335FDD4, 0x0335FE1C, 0x0335FE58, 0x0335FF10, 0x0335FF24, 0x033600A8, 0x033601F4,
                                              0x0336023C, 0x03360930, 0x03360DC0, 0x03361038, 0x03361F84, 0x034859A8, 0x034859C4, 0x0344AD78};
        const uint32_t ins = rd32(at);
        if (ins >> 26 != 18 || !(ins & 2) || spare.size() >= std::size(kSpare)) return false;
        const uint32_t use = kSpare[spare.size()];
        spare[at] = use;
        return ppc_slot_patch(use, ins | 1);
    }

    void theirs(uint32_t at) { ppc_slot_exec(ctx, slot(spare.at(at)), 0); }
    void ours(uint32_t at) { g_our_runs.at(at)(ctx); }

    void fill() {
        for (int i = 0; i < 32; i++) {
            if (i != 1 && i != 2 && i != 13) ctx.r[i] = mid;
            ctx.f[i].ps0 = ctx.f[i].ps1 = between(-40, 40);
        }
        for (uint32_t i = 0; i < 0x10000; i += 4) wrf32(room + i, between(-40, 40));
    }

    void note(uint32_t at, bool same, const char* what, double a, double b) {
        auto& [good, bad] = result[at];
        if (same) { good++; return; }
        if (!bad++) probe_out("V! %08X %s: pack %.9g, ours %.9g", at, what, a, b);
    }

    static bool alike(float a, float b) { return !memcmp(&a, &b, 4); }

    void function(uint32_t at, int reg, bool compared = false) {
        fill();
        if (reg == 30) { ctx.f[30].ps0 = ctx.f[30].ps1 = between(0.05f, 1.6f); ctx.f[1].ps0 = ctx.f[1].ps1 = between(0.1f, 3); }
        const PPCContext start = ctx;
        theirs(at);
        const float a = (float)ctx.f[reg].ps0;
        uint8_t flags[4];
        memcpy(flags, ctx.crb, 4);
        ctx = start;
        ours(at);
        note(at, alike(a, (float)ctx.f[reg].ps0), "result", a, ctx.f[reg].ps0);
        if (compared) note(at, !memcmp(flags, ctx.crb, 4), "comparison", flags[0], ((uint8_t*)ctx.crb)[0]);
    }

    void path_speed(int i) {
        constexpr uint32_t at = 0x0348BA3C;
        fill();
        const uint32_t frame = mid + 0x100;
        ctx.r[1] = frame;
        wr32(frame, frame + 0x100);
        wr32(frame + 0x100, frame + 0x200);
        wr32(frame + 0x204, i % 3 == 0 ? 0x0200FD00 : i % 3 == 1 ? 0x022ABC88 : dice());
        const PPCContext start = ctx;
        theirs(at);
        const float a = (float)ctx.f[25].ps0;
        ctx = start;
        ours(at);
        note(at, alike(a, get(ctx, 25)), "result", a, get(ctx, 25));
    }

    void turn_angle(uint32_t at, int i) {
        fill();
        const uint32_t turn = mid;
        const float small = i % 5 == 0 ? 0 : i % 5 == 1 ? 1e-6f : i % 5 == 2 ? 1e-3f : i % 5 == 3 ? 0.03f : 0.7f;
        for (int k = 0; k < 3; k++) wrf32(turn + 4 * k, between(-small, small));
        wr32(turn + 12, i % 2 ? 0x3F7FFCB9 - 40 + dice() % 80 : i % 4 ? 0x3F8001A3 - 40 + dice() % 80 : std::bit_cast<uint32_t>(between(-1, 1)));
        const PPCContext start = ctx;
        theirs(at);
        const uint32_t a = ctx.r[3], b = ctx.r[4];
        ctx = start;
        ours(at);
        note(at, a == ctx.r[3] && b == ctx.r[4], "angle", std::bit_cast<float>(a), std::bit_cast<float>(ctx.r[3]));
    }

    void buttons() {
        constexpr uint32_t at = 0x030BD694, kSize = 0x200;
        for (uint32_t i = 0; i < kSize; i += 4) wr32(mid + i, 0);
        const uint32_t pad = mid, keep = room;
        for (int i = 0; i < 32; i++) {
            wr16(pad + 40 + 2 * i, (uint16_t)(dice() % 40));
            wr16(pad + 104 + 2 * i, (uint16_t)(dice() % 1092));
            wr8(pad + 168 + i, (uint8_t)(dice() % 20));
            wr8(pad + 200 + i, (uint8_t)(dice() % 6));
        }
        for (uint32_t i = 232; i < 248; i += 4) wrf32(pad + i, between(0.1f, 0.9f));
        for (uint32_t i = 272; i < 296; i += 4) wrf32(pad + i, between(-1, 1));
        wr32(pad + 248, 32);
        wr32(pad + 252, dice() % 3 ? 16 : 0xFFFFFFFF);
        wr32(pad + 256, dice() % 3 ? 20 : 0xFFFFFFFF);
        wr32(pad + 268, dice());
        wr32(pad + 12, dice() % 8);
        const uint32_t held = dice(), touched = dice() % 2;
        memcpy(g_mem + keep, g_mem + pad, kSize);
        const PPCContext start = ctx;
        const auto begin = [&] { ctx = start; ctx.r[3] = pad; ctx.r[4] = held; ctx.r[5] = touched; };
        begin();
        theirs(at);
        memcpy(g_mem + keep + kSize, g_mem + pad, kSize);
        memcpy(g_mem + pad, g_mem + keep, kSize);
        begin();
        ours(at);
        ctx = start;
        for (uint32_t i = 0; i < kSize; i += 4)
            if (rd32(pad + i) != rd32(keep + kSize + i)) return note(at, false, ("memory +" + std::to_string(i)).c_str(), rd32(keep + kSize + i), rd32(pad + i));
        note(at, true, "", 0, 0);
    }

    struct Load { uint32_t at; int reg; uint32_t from; };

    void pace(uint32_t object, uint32_t ticks, const std::vector<Load>& loads) {
        constexpr uint32_t at = 0x031FA97C;
        ctx.r[30] = object;
        ctx.r[12] = ticks;
        const PPCContext start = ctx;
        theirs(at);
        ctx = start;
        ours(at);
        ctx = start;
        for (const Load& l : loads) {
            set(ctx, l.reg, -12345);
            ours(l.at);
            const float a = rdf32(l.from), b = get(ctx, l.reg);
            if (l.at == 0x02D90D8C) note(at, alike(a, b), "frame rate", a, b);
            note(l.at, alike(a, b), "value", a, b);
            ctx = start;
        }
    }

    void run() {
        g_noting = true;
        set_any_rate();
        g_noting = false;
        for (const auto& [at, ins] : g_our_words) note(at, rd32(at) == ins, "instruction", rd32(at), ins);
        note(0x1031E2C0, rdf32(0x1031E2C0) == 2, "number", rdf32(0x1031E2C0), 2);
        note(0x100775AC, rdf32(0x100775AC) == -999, "number", rdf32(0x100775AC), -999);
        std::vector<Load> loads;
        for (const auto& [at, fn] : g_our_runs) {
            const uint32_t ins = rd32(at);
            if (ins >> 26 != 48) continue;
            for (uint32_t lis = at - 4; lis >= at - 16; lis -= 4)
                if (const uint32_t high = rd32(lis); high >> 16 == (0x3C00 | (ins >> 16 & 31) << 5)) {
                    loads.push_back({at, (int)(ins >> 21 & 31), (high << 16) + (int16_t)ins});
                    note(lis, true, "", 0, 0);
                    break;
                }
        }
        std::set<uint32_t> calls;
        for (uint32_t at : {0x031FA97Cu, 0x02C6B8F8u, 0x02D5F760u, 0x034A804Cu, 0x0333D350u, 0x0348BA3Cu, 0x022AC944u, 0x0209FFC0u, 0x030BD694u, 0x031D2D2Cu, 0x031D3798u, 0x0348B888u, 0x0348B8B0u}) {
            if (!g_our_runs.count(at) || !ready(at)) probe_out("V! %08X cannot be run", at);
            else calls.insert(at);
        }
        if (calls.size() != 13) return;
        fill();
        const uint32_t object = sys_alloc(0x200, 32), steady = 62156250 / 30;
        for (uint32_t i = 0; i < 0x200; i += 4) wr32(object + i, 0);
        for (int i = 0; i < 16; i++) pace(object, steady, {});
        std::vector<uint32_t> ticks;
        for (int i = 0; i < 400; i++) ticks.push_back((uint32_t)(62156250 / between(12, 400)));
        int turn = -1;
        for (int k = 0; k < kFrames && turn < 0; k++) {
            for (int i = 0; i < 16; i++) pace(object, steady, {});
            g_recent_at = (g_recent_at + 1) % kFrames;
            const auto before = result;
            bool same = true;
            for (uint32_t t : ticks) {
                pace(object, t, {});
                for (const Load& l : loads)
                    if (l.at == 0x02D90D8C && !alike(rdf32(l.from), g_pace.fps30)) same = false;
            }
            result = before;
            if (same) turn = k;
        }
        probe_out("V order of the averaged frames %s", turn < 0 ? "never agrees" : "agrees");
        for (int i = 0; i < 20000; i++) {
            const float kind = between(0, 1);
            const float fps = kind < 0.2f ? 30 : kind < 0.4f ? 60 : kind < 0.6f ? 120 : kind < 0.8f ? 160 : between(5, 500);
            wrf32(object + 0xD0, i % 50 == 7 ? between(10, 200) : 0);
            pace(object, (uint32_t)(62156250 / (fps * between(0.97f, 1.03f))), loads);
            ctx = was;
            function(0x02C6B8F8, 13, true);
            function(0x02D5F760, 1);
            function(0x034A804C, 30);
            function(0x0333D350, 12);
            path_speed(i);
            ctx = was;
            turn_angle(0x0348B888, i);
            ctx = was;
            turn_angle(0x0348B8B0, i + 7);
            ctx = was;
            function(0x022AC944, 0);
            function(0x0209FFC0, 0);
            if (i % 4 == 0) { ctx = was; buttons(); }
            ctx = was;
        }
        wrf32(object + 0xD0, 0);
        const uint32_t text = room + 0x100;
        std::vector<Load> limit;
        for (const Load& l : loads) if (l.at == 0x02D90D8C) limit.push_back(l);
        for (int n = 0; n < 10000; n++) {
            fill();
            snprintf((char*)g_mem + text, 32, n % 97 ? "Demo%03d_%d" : "Elmo%03d_%d", n / 10, n % 10);
            wr32(mid + 8, text);
            wr32(mid + 0x274, 0x5000 + n);
            ctx.r[9] = 0x5000 + n;
            const PPCContext start = ctx;
            theirs(0x031D2D2C);
            ctx = start;
            ours(0x031D2D2C);
            ctx = was;
            pace(object, 62156250 / 25, limit);
            note(0x031D2D2C, alike(rdf32(limit[0].from), g_pace.fps30), "scene limit", rdf32(limit[0].from), g_pace.fps30);
            ctx = start;
            theirs(0x031D3798);
            const uint32_t left = ctx.r[11];
            ctx = start;
            ours(0x031D3798);
            note(0x031D3798, left == ctx.r[11], "register", left, ctx.r[11]);
            ctx = was;
            for (int i = 0; i < 2; i++) pace(object, 62156250 / 90, limit);
            note(0x031D3798, alike(rdf32(limit[0].from), g_pace.fps30), "after the scene", rdf32(limit[0].from), g_pace.fps30);
        }
        ctx = was;
        for (const auto& [at, r] : result) probe_out("V %08X %ld same, %ld different", at, r.first, r.second);
        for (const auto& [at, fn] : g_our_runs) if (!result.count(at)) probe_out("V? %08X ours, not compared", at);
        for (const auto& [at, use] : spare) ppc_slot_patch(use, 0);
    }
};

void compare_values(PPCContext& ctx) {
    const auto begun = std::chrono::steady_clock::now();
    Values(ctx).run();
    probe_out("V done in %.1f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count());
}
}

void probe_frame(PPCContext& ctx) {
    if (!g_real_pack) return;
    constexpr uint32_t kLoads = 0x02D90D88;
    const uint32_t high = rd32(kLoads), low = rd32(kLoads + 4);
    set_pace(rdf32((high << 16) + (int16_t)low));
    static bool told = false;
    if (!std::exchange(told, true)) logf("probe: the pack keeps its frame rate at %08X", (high << 16) + (int16_t)low);
    g_clock += g_pace.over1 / 30;
    static int frames = 0;
    if (getenv("PROBE_VALUES") && ++frames == 60) compare_values(ctx);
}

void tweaks_start(const Tweaks& t) {
    if (g_real_pack) {
        g_now = t;
        set_shape(t);
        for (uint32_t at : {0x03041118u, 0x03041174u, 0x03040A1Cu}) site(at, on_title_version);
        site(0x031696C4, on_master_flags);
        set_options(t);
        g_started = true;
    } else {
        game_tweaks_start(t);
        site(0x031FA97C, frame_begins);
    }
    if (getenv("PROBE_NO_TURN")) for (uint32_t at : {0x0348B888u, 0x0348B8B0u}) site(at, nullptr);
    site(0x037FFAE8, g_real_pack ? step_begins : our_step_begins);
    site(0x037FFAFC, g_real_pack ? step_ended : our_step_ended);
    if (!g_real_pack) site(0x034859A8, our_hinge);
    site(0x040CA654, g_real_pack ? spun_moves : our_spun_moves);
    site(0x040CA8E8, g_real_pack ? loose_moves : our_loose_moves);
}
