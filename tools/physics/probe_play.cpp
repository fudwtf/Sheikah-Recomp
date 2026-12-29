#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define play_tick game_play_tick
#include "game/play.cpp"
#undef play_tick
#include "input/keymouse.h"
#include "probe.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_scancode.h>
#include <map>
#include <sstream>
#include <thread>

std::string console_run(const std::string& line);
void console_developer();

bool platform_screenshot(const char* path);

namespace {
struct Trial {
    enum { Rate, Object, Wait, Link, Say } kind = Say;
    std::string name, actor;
    int fps = 0, every = 0;
    float lo = 0, hi = 0, hitch = 0, up = 2;
    ProbeLaunch launch;
    std::vector<std::pair<double, std::string>> acts;
};

std::vector<Trial> read_trials() {
    std::vector<Trial> out;
    std::ifstream in(getenv("SHEIKAH_TRIALS") ? getenv("SHEIKAH_TRIALS") : "trials.in");
    for (std::string line; std::getline(in, line);) {
        std::istringstream s(line);
        std::string what;
        Trial t;
        s >> what >> t.name;
        if (what == "rate") { t.kind = Trial::Rate; s >> t.fps >> t.lo >> t.hi >> t.hitch >> t.every; }
        else if (what == "object") {
            ProbeLaunch& l = t.launch;
            t.kind = Trial::Object;
            s >> t.actor >> l.from.x >> l.from.y >> l.from.z >> l.speed.x >> l.speed.y >> l.speed.z >> l.spin.x >> l.spin.y >> l.spin.z >> l.seconds;
        } else if (what == "wait") {
            t.kind = Trial::Wait;
        } else if (what == "link") {
            t.kind = Trial::Link;
            s >> t.launch.seconds;
            std::string all, one;
            std::getline(s, all);
            std::istringstream acts(all);
            while (std::getline(acts, one, ';'))
                if (const size_t colon = one.find(':'); colon != std::string::npos) t.acts.emplace_back(atof(one.c_str()), one.substr(colon + 1));
        } else if (what == "say") {
            std::getline(s, t.actor);
            t.actor = t.name + t.actor;
        } else continue;
        out.push_back(t);
    }
    return out;
}

bool make_actor(PPCContext& ctx, const std::string& actor, ProbeVec place) {
    constexpr uint32_t kCreator = 0x1047C2B8, kHeapHolder = 0x10463F6C, kCreate = 0x037B5E8C, kPackInit = 0x031F9818, kPackAdd = 0x031F9870;
    constexpr uint32_t kPackEnd = 0x10072D20, kPlaceName = 0x10072ED4, kTurnName = 0x10072EE0;
    const uint32_t creator = rd32(kCreator), holder = rd32(kHeapHolder);
    if (!creator || !holder || actor.size() > 60) return false;
    static const uint32_t mem = sys_alloc(0x200);
    const uint32_t pack = mem, where = mem + 0xD0, spin = mem + 0xE0, ref = mem + 0xF0, text = mem + 0x100;
    guest::Saved keep(ctx);
    memset(g_mem + mem, 0, 0x200);
    wr32(pack + 0xC8, kPackEnd);
    guest_call(ctx, kPackInit, {pack + 4});
    wrf32(where, place.x);
    wrf32(where + 4, place.y);
    wrf32(where + 8, place.z);
    wrf32(spin + 4, 0.4f);
    strcpy((char*)g_mem + text, actor.c_str());
    auto add = [&](uint32_t name, uint32_t data) {
        wr32(ref, name);
        wr32(ref + 4, guest::kTextTable);
        guest_call(ctx, kPackAdd, {pack + 4, data, ref, 12, 4});
    };
    add(kPlaceName, where);
    add(kTurnName, spin);
    return guest_call(ctx, kCreate, {creator, text, rd32(holder + 0x10), 0, pack, 0, 1}) & 0xFF;
}

struct Actor { std::string name; ProbeTally tally; ProbeVec ahead; };
std::map<uint32_t, Actor> g_actors;
std::string g_actor_part;
bool g_actor_lines = false;
uint32_t g_name_at = 0, g_name_far = 0, g_name_table = 0;

bool find_name_layout() {
    const uint32_t link = guest::player();
    if (!link) return false;
    for (uint32_t o = 0; o < 0x400 && !g_name_at; o += 4) {
        const uint32_t text = rd32(link + o);
        if (text > link && text < link + 0x400 && !strcmp((const char*)g_mem + text, "GameROMPlayer")) { g_name_at = o; g_name_far = text - link - o; g_name_table = rd32(link + o + 4); }
    }
    return g_name_at != 0;
}

void find_actors(const std::string& part) {
    g_actors.clear();
    g_actor_part = part;
    if (!g_name_at && !find_name_layout()) { logf("probe: Link's name was not found"); return; }
    const uint32_t table = __builtin_bswap32(g_name_table);
    for (uint64_t page = 0x10000000; page < g_mem2_end;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(g_mem + page, &m, sizeof m)) break;
        const uint64_t end = std::min<uint64_t>((uint64_t)((uint8_t*)m.BaseAddress - g_mem) + m.RegionSize, g_mem2_end);
        if (m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            for (uint64_t x = page; x + 0x20 < end; x += 4) {
                if (*(const uint32_t*)(g_mem + x + 4) != table || rd32((uint32_t)x) != x + g_name_far || x < g_name_at) continue;
                const uint32_t a = (uint32_t)x - g_name_at;
                const char* name = (const char*)g_mem + x + g_name_far;
                const size_t size = strnlen(name, 64);
                if (size < 3 || size > 62 || !std::all_of(name, name + size, [](char c) { return isalnum((unsigned char)c) || c == '_'; })) continue;
                if (!part.empty() && !strstr(name, part.c_str())) continue;
                g_actors[a].name = name;
            }
        page = end;
    }
    logf("probe: %d actors with %s", (int)g_actors.size(), part.c_str());
}

void follow_actors(double now) {
    for (auto& [a, one] : g_actors) {
        if (rd32(a + g_name_at) != a + g_name_at + g_name_far || strcmp((const char*)g_mem + a + g_name_at + g_name_far, one.name.c_str())) continue;
        const Vec at = actor_position(a);
        const uint32_t m = a + guest::kActorMatrix;
        const ProbeVec ahead = {rdf32(m + 8), rdf32(m + 24), rdf32(m + 40)};
        if (!std::isfinite(at.x + at.y + at.z + ahead.x + ahead.y + ahead.z)) continue;
        const double before = one.tally.ended, turn = 2 * std::asin(std::min(std::hypot(ahead.x - one.ahead.x, ahead.y - one.ahead.y, ahead.z - one.ahead.z) / 2, 1.0f));
        one.tally.add(now, {at.x, at.y, at.z}, one.tally.seen && now > before ? turn / (now - before) : 0);
        one.ahead = ahead;
        if (g_actor_lines) probe_out("N %s %08X %.5f %.4f %.4f %.4f %.4f %.4f %.4f", one.name.c_str(), a, now, at.x, at.y, at.z, ahead.x, ahead.y, ahead.z);
    }
}

struct Pacer {
    const Trial* now = nullptr;
    uint32_t seed = 12345;
    int count = 0;
    Clock::time_point last = Clock::now();
    void wait() {
        if (now && now->hi > 0) {
            seed = seed * 1664525u + 1013904223u;
            float want = now->lo + (now->hi - now->lo) * ((seed >> 8) & 0xFFFF) / 65535.f;
            if (now->every && ++count % now->every == 0) want = now->hitch;
            const auto till = last + std::chrono::microseconds((int)(want * 1000));
            std::this_thread::sleep_until(till - std::chrono::microseconds(1500));
            while (Clock::now() < till) {}
        }
        last = Clock::now();
    }
} g_pacer;

void run_trials(PPCContext& ctx) {
    static const std::vector<Trial> trials = read_trials();
    static size_t next = 0, act = 0;
    static double ready = 0, since = 0;
    static bool begun = false, running = false;
    static ProbeVec base;
    const double t = probe_clock();
    const PlayStatus s = play_status();
    if (next >= trials.size()) return;
    if (!begun) {
        if (!s.in_world || !s.in_control) ready = t + 4;
        if (t < ready) return;
        begun = true;
        console_developer();
        base = {s.x, s.y, s.z};
        probe_out("BASE %.3f %.3f %.3f", s.x, s.y, s.z);
        ready = t;
    }
    if (t < ready) return;
    const Trial& now = trials[next];
    auto done = [&](double rest) { running = false; next++; ready = t + rest; if (next == trials.size()) { probe_out("END"); platform_request_quit(); } };
    if (now.kind == Trial::Rate) {
        settings().fps_limit = now.fps;
        settings_changed();
        g_pacer.now = &now;
        probe_out("RATE %s", now.name.c_str());
        return done(2);
    }
    if (!running && (!s.in_control || s.traveling)) { ready = t + 1; return; }
    if (now.kind == Trial::Say) {
        if (now.actor == "arrive") {
            static double asked = 0, calm = 0;
            if (!asked) asked = t;
            if (s.entering || t - asked < 3) calm = 0;
            else if (!calm) calm = t;
            if (t - asked < 60 && (!calm || t - calm < 2)) return;
            probe_out("AT %s %.1f %.1f %.1f after %.1f", s.stage.c_str(), s.x, s.y, s.z, t - asked);
            asked = calm = 0;
        } else if (now.actor == "base") {
            base = {s.x, s.y, s.z};
            probe_out("BASE %.3f %.3f %.3f", s.x, s.y, s.z);
        } else logf("probe: %s -> %s", now.actor.c_str(), console_run(now.actor).substr(0, 80).c_str());
        return done(1);
    }
    if (now.kind == Trial::Object) {
        ProbeLaunch l = now.launch;
        l.from = {base.x + l.from.x, base.y + l.from.y, base.z + l.from.z};
        probe_expect(now.name, l);
        probe_out("T %s", now.name.c_str());
        if (!make_actor(ctx, now.actor, l.from)) logf("probe: %s was refused", now.actor.c_str());
        return done(0);
    }
    if (!running) {
        running = true;
        since = t;
        act = 0;
        if (now.kind == Trial::Link) {
            dev_actor_move(ctx, guest::player(), base.x, base.y + 0.02f, base.z);
            since = t + 1;
        }
        return;
    }
    const double at = t - since;
    follow_actors(t);
    if (now.kind == Trial::Wait) {
        if (probe_landed(at > 4)) { probe_clear(); done(0.2); }
        return;
    }
    if (at < 0) return;
    static Clock::time_point real;
    static double game = 0;
    if (!act && at < probe_frame_step() * 1.5) {
        probe_out("T %s", now.name.c_str());
        real = Clock::now();
        game = t;
    }
    probe_out("L %s %.5f %.5f %.4f %.4f %.4f %.4f", now.name.c_str(), at, probe_frame_step(), s.x, s.y, s.z, s.stamina);
    const FreeCamera eye = play_camera();
    probe_out("C %s %.5f %.4f %.4f", now.name.c_str(), at, eye.yaw, eye.pitch);
    while (act < now.acts.size() && now.acts[act].first <= at) {
        const std::string& what = now.acts[act++].second;
        float reach = 0;
        if (what.starts_with("lift ")) dev_actor_move(ctx, guest::player(), base.x, base.y + strtof(what.c_str() + 5, nullptr), base.z);
        else if (what == "shots") probe_shots(now.name);
        else if (what == "census") { g_actor_lines = false; find_actors(""); probe_census(true); }
        else if (what.starts_with("actors ")) { g_actor_lines = true; find_actors(what.substr(7)); }
        else if (what == "count") {
            probe_census(false);
            for (const auto& [a, one] : g_actors) probe_tally("", "actor", one.name, a, one.tally);
            g_actors.clear();
        }
        else if (what.starts_with("window ")) std::thread([name = what.substr(7)] { platform_screenshot(name.c_str()); }).detach();
        else if (what == "namebox" || what == "nameend") {
            const uint32_t screen = rd32(rd32(rd32(0x1047E650) + 0x18) + 79 * 4);
            if (what == "namebox") guest_call(ctx, rd32(rd32(screen + 0xC) + 0x4D4), {screen, 1, 1});
            else guest_call(ctx, rd32(rd32(screen + 0xC) + 0x34), {screen, ~0u});
        }
        else if (what == "namestate") {
            const uint32_t box = rd32(0x10469A78);
            std::string text;
            for (uint32_t i = 0; i < 20 && rd16(box + 0x10 + i * 2); i++) text += std::to_string(rd16(box + 0x10 + i * 2)) + " ";
            const uint32_t ok = guest_call(ctx, 0x02EC99E0, {box}), cancel = guest_call(ctx, 0x02EC9A38, {box}), up = guest_call(ctx, 0x02EC9AA4, {box});
            logf("probe: name state %u up %u ok %u cancel %u text %s", rd32(box + 0x48), up, ok, cancel, text.c_str());
        }
        else if (what.starts_with("type ")) {
            static std::string kept[64];
            static int next = 0;
            SDL_Event e{};
            e.type = SDL_EVENT_TEXT_INPUT;
            e.text.text = (kept[next++ % 64] = what.substr(5)).c_str();
            SDL_PushEvent(&e);
        }
        else if (what.starts_with("key "))
            for (const bool down : {true, false}) {
                SDL_Event e{};
                e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                e.key.scancode = SDL_GetScancodeFromName(what.c_str() + 4);
                e.key.down = down;
                SDL_PushEvent(&e);
            }
        else if (what.starts_with("trace ")) probe_trace(atoi(what.c_str() + 6));
        else if (float yaw, pitch, seconds; sscanf(what.c_str(), "tilt %f %f %f", &yaw, &pitch, &seconds) == 3) {
            if (yaw) keymouse_script(settings().stick_keys[yaw > 0 ? MK_TURN_RIGHT : MK_TURN_LEFT] = yaw > 0 ? SDL_SCANCODE_F13 : SDL_SCANCODE_F14, seconds);
            if (pitch) keymouse_script(settings().stick_keys[pitch > 0 ? MK_GYRO_UP : MK_GYRO_DOWN] = pitch > 0 ? SDL_SCANCODE_F15 : SDL_SCANCODE_F16, seconds);
        }
        else if (ProbeVec p; sscanf(what.c_str(), "put %f %f %f", &p.x, &p.y, &p.z) == 3) dev_actor_move(ctx, guest::player(), p.x, p.y, p.z);
        else if (char id[32]; sscanf(what.c_str(), "watch %31s %f %f %f %f", id, &p.x, &p.y, &p.z, &reach) == 5) probe_watch(now.name + "/" + id, p, reach);
        else if (ProbeVec v; sscanf(what.c_str(), "kick %f %f %f", &v.x, &v.y, &v.z) == 3) probe_kick({(float)s.x, (float)s.y, (float)s.z}, v);
        else if (sscanf(what.c_str(), "boost %f", &v.x) == 1) {
            const uint32_t x = guest::player() + 0x12D4, z = guest::player() + 0x12DC;
            const float now_x = rdf32(x), now_z = rdf32(z), speed = std::hypot(now_x, now_z);
            logf("probe: glide speed %.2f becomes %.2f", speed * 30, v.x);
            if (speed > 0.05f) { wrf32(x, now_x / speed * v.x / 30); wrf32(z, now_z / speed * v.x / 30); }
        }
        else if (char actor[64]; sscanf(what.c_str(), "make %63s %f %f %f", actor, &v.x, &v.y, &v.z) == 4)
            logf("probe: %s %s", actor, make_actor(ctx, actor, {(float)s.x + v.x, (float)s.y + v.y, (float)s.z + v.z}) ? "made" : "refused");
        else logf("probe: %s -> %s", what.c_str(), console_run(what).substr(0, 80).c_str());
    }
    if (at > now.launch.seconds) { console_run("release all"); probe_shots(""); probe_watch("", {}, 0); probe_out("E %s time %.4f %.4f", now.name.c_str(), std::chrono::duration<double>(Clock::now() - real).count(), t - game); done(0.6); }
}
}

void play_tick(PPCContext& ctx, PadState& pad) {
    g_pacer.wait();
    probe_frame(ctx);
    game_play_tick(ctx, pad);
    run_trials(ctx);
}
