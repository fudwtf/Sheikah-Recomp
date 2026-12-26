#include <string_view>
#include "game/play.h"
#include "game/play_dev.h"
#include "game/play_guest.h"
#include "runtime.h"
#include "os/os.h"
#include "menu/ui.h"
#include "game/world_data.h"

#include <SDL3/SDL_clipboard.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <sstream>

std::string settings_text();
std::string system_text();
bool platform_screenshot(const char* path);
void benchmark_start(int suite);
bool benchmark_route(const std::string& name);
void benchmark_stop();
std::string benchmark_state();

namespace {
bool g_developer = getenv("SHEIKAH_DEV") != nullptr;

struct Reply {
    bool ok = true;
    std::string text;
    std::vector<std::pair<std::string, std::string>> data;
    void say(const std::string& t) { text = t; }
    void fail(const std::string& t) { ok = false; text = t; }
    void add(const char* k, double v) {
        char b[48];
        snprintf(b, sizeof b, "%.6g", std::isfinite(v) ? v : 0);
        data.emplace_back(k, b);
    }
    void add(const char* k, int v) { add(k, (double)v); }
    void add(const char* k, float v) { add(k, (double)v); }
    void add(const char* k, bool v) { data.emplace_back(k, v ? "true" : "false"); }
    void add(const char* k, const std::string& v);
};

std::string quoted(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c == '\n') o += "\\n";
        else if (c >= 0x20) o += (char)c;
    }
    return o + "\"";
}
void Reply::add(const char* k, const std::string& v) { data.emplace_back(k, quoted(v)); }

typedef std::vector<std::string> Words;
enum { kPlayer = 1, kRead = 2 };
struct Command { const char *name, *args, *help; int flags; void (*fn)(const Words&, Reply&); };
extern const std::vector<Command> kCommands;

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string plain(const std::string& s) {
    std::string o;
    for (unsigned char c : s)
        if (isalnum(c) || c >= 0x80) o += (char)tolower(c);
    return o;
}

bool number(const std::string& s, float& v) {
    char* e = nullptr;
    v = strtof(s.c_str(), &e);
    return !s.empty() && !*e && std::isfinite(v);
}

std::string rest(const Words& w, size_t from) {
    std::string o;
    for (size_t i = from; i < w.size(); i++) o += (i > from ? " " : "") + w[i];
    return o;
}

void misused(Reply& r, std::string_view name) {
    for (auto& c : kCommands)
        if (name == c.name) return r.fail(std::string("Write it like this: ") + c.name + " " + c.args);
}

const char* const kKinds[] = {"shrine", "tower", "stable", "village", "landmark", "korok"};

int kind_of(const WorldPlace& p) {
    const std::string k = lower(p.kind);
    if (k.find("shrine") != std::string::npos) return 0;
    if (k.find("tower") != std::string::npos) return 1;
    if (k.find("stable") != std::string::npos) return 2;
    if (k.find("village") != std::string::npos || k.find("town") != std::string::npos || k.find("settlement") != std::string::npos) return 3;
    return 4;
}

int kind_word(std::string w) {
    w = lower(w);
    if (w.size() > 1 && w.back() == 's') w.pop_back();
    for (int i = 0; i < 6; i++)
        if (w == kKinds[i]) return i;
    return -1;
}

std::string place_line(const PlayStatus& s) {
    const FreeCamera c = play_camera();
    char b[200];
    snprintf(b, sizeof b, "shk:1 x=%.2f y=%.2f z=%.2f yaw=%.1f pitch=%.1f hour=%.2f", s.x, s.y, s.z, c.yaw, c.pitch, s.hour);
    return b;
}

bool in_world(Reply& r, PlayStatus& s) {
    s = play_status();
    if (!s.in_world) r.fail("No world loaded");
    return s.in_world;
}

void help(const Words&, Reply& r) {
    size_t wide = 0;
    auto shown = [](const Command& c) { return g_developer || (c.flags & kPlayer); };
    for (auto& c : kCommands)
        if (shown(c)) wide = std::max(wide, strlen(c.name));
    std::string t;
    for (auto& c : kCommands)
        if (shown(c)) t += std::string(t.empty() ? "" : "\n") + c.name + (*c.args ? std::string(" ") + c.args : "") + "\t" + c.help;
    r.say(t);
}

void state(const Words&, Reply& r) {
    const PlayStatus s = play_status();
    r.add("frame", (double)s.frame);
    r.add("uptime_s", s.uptime);
    r.add("fps", s.fps);
    if (s.in_world) r.add("hour", s.hour);
    r.add("hour_held", settings().freeze_time);
    r.add("game_menu", (bool)g_game_menu);
    r.add("overlay_menu", overlay_menu_open());
}

void pos(const Words&, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    r.add("x", s.x);
    r.add("y", s.y);
    r.add("z", s.z);
    r.add("stamina", s.stamina);
    const std::string line = place_line(s);
    r.add("place", line);
    r.say(line);
}

void camera(const Words&, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    const FreeCamera c = play_camera();
    const double y = c.yaw / 57.29578, p = c.pitch / 57.29578;
    r.add("x", c.x);
    r.add("y", c.y);
    r.add("z", c.z);
    r.add("dx", std::sin(y) * std::cos(p));
    r.add("dy", std::sin(p));
    r.add("dz", std::cos(y) * std::cos(p));
    r.add("yaw", c.yaw);
    r.add("pitch", c.pitch);
}

void version(const Words&, Reply& r) {
    r.add("version", std::string(SHEIKAH_VERSION));
    r.add("game", std::string("208"));
    r.add("system", std::string(os::kName) +
#ifdef __aarch64__
        " arm64");
#else
        " x86_64");
#endif
}

void report(const Words&, Reply& r) {
    const PlayStatus s = play_status();
    char b[64];
    snprintf(b, sizeof b, "Frame rate: %.0f\n", s.fps);
    std::string t = system_text() + b;
    if (s.in_world) t += "Position: " + place_line(s) + "\n";
    t += settings_text();
    SDL_SetClipboardText(t.c_str());
    r.say("Copied to the clipboard.");
}

void get(const Words& w, Reply& r) {
    std::istringstream in(settings_text());
    std::string line, out;
    const std::string part = w.size() > 1 ? lower(w[1]) : "";
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (line[0] == '#' || eq == std::string::npos || lower(line.substr(0, eq)).find(part) == std::string::npos) continue;
        out += (out.empty() ? "" : "\n") + line;
        r.data.emplace_back(line.substr(0, eq), quoted(line.substr(eq + 1)));
    }
    if (out.empty()) r.fail("Unknown setting: " + part);
    else r.say(out);
}

void set(const Words& w, Reply& r) {
    if (w.size() < 3) return misused(r, "set");
    if (("\n" + settings_text()).find("\n" + w[1] + "=") == std::string::npos && w[1].rfind("opt.", 0) != 0) return r.fail("Unknown setting: " + w[1]);
    settings_apply(settings(), w[1], rest(w, 2));
    settings_changed();
    get({"get", w[1]}, r);
}

void quit(const Words&, Reply&) { platform_request_quit(); }
void ping(const Words&, Reply& r) { r.add("pong", true); }

void hour(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    float v = 0;
    const std::string a = w.size() > 1 ? w[1] : "";
    if (a == "freeze" || a == "unfreeze") {
        settings().freeze_time = a == "freeze";
        settings_changed();
    } else if (!a.empty()) {
        if (!number(w.back(), v) || v < 0 || v >= 24) return misused(r, "time");
        play_hour(v);
        s.hour = v;
    }
    r.add("hour", s.hour);
    r.add("held", settings().freeze_time);
}

struct Named { std::string name; int kind; PlaySpot spot; bool found; };

std::vector<Named> places_of(int kind, const std::string& words) {
    std::vector<Named> out;
    const WorldData* w = world_data();
    if (!w) return out;
    const std::string want = plain(words);
    for (size_t i = 0; i < w->places.size(); i++) {
        const WorldPlace& p = w->places[i];
        const int k = kind_of(p);
        if ((kind < 0 || k == kind) && plain(p.name + " " + p.kind).find(want) != std::string::npos)
            out.push_back({p.name, k, {p.name, p.x, p.y, p.z, p.from_air}, play_place_visited(i)});
    }
    if (kind == 5)
        for (size_t i = 0; i < w->koroks.size(); i++) {
            const std::string name = "Korok " + std::to_string(i + 1);
            if (plain(name).find(want) != std::string::npos) out.push_back({name, 5, {name, w->koroks[i].x, w->koroks[i].y, w->koroks[i].z}, play_korok_found(i)});
        }
    return out;
}

void places(const Words& w, Reply& r) {
    if (!world_data()) return r.fail("The game's lists are not loaded yet");
    if (w.size() < 2) {
        std::string t;
        for (int k = 0; k < 6; k++) t += (k ? "\n" : "") + std::string(kKinds[k]) + "\t" + std::to_string(places_of(k, "").size());
        return r.say(t);
    }
    const int kind = kind_word(w[1]);
    const auto all = places_of(kind, rest(w, kind < 0 ? 1 : 2));
    if (all.empty()) return r.fail("No place matches");
    std::string t;
    for (size_t i = 0; i < all.size() && i < 40; i++) t += (i ? "\n" : "") + std::string(kKinds[all[i].kind]) + "\t" + all[i].name;
    if (all.size() > 40) t += "\nand " + std::to_string(all.size() - 40) + " more";
    r.say(t);
}

void go(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    if (w.size() < 2) return misused(r, "goto");
    PlaySpot to;
    float x, y, z;
    auto facing = [&](const std::string& line) {
        const size_t a = line.find("yaw="), b = line.find("pitch=");
        if (a == std::string::npos || b == std::string::npos) return;
        to.turn = true;
        to.yaw = strtof(line.c_str() + a + 4, nullptr);
        to.pitch = strtof(line.c_str() + b + 6, nullptr);
    };
    if (w[1] == "shk:1") {
        const std::string line = rest(w, 2);
        const size_t h = line.find("hour=");
        if (sscanf(line.c_str(), "x=%f y=%f z=%f", &x, &y, &z) != 3) return r.fail("That line is not complete");
        if (h != std::string::npos) play_hour(strtof(line.c_str() + h + 5, nullptr));
        to = {"those coordinates", x, y, z};
        facing(line);
    } else if (w.size() == 4 && number(w[1], x) && number(w[2], y) && number(w[3], z)) to = {"those coordinates", x, y, z};
    else {
        const bool nearest = lower(w[1]) == "nearest";
        const size_t from = nearest ? 2 : 1;
        const int kind = from < w.size() ? kind_word(w[from]) : -1;
        const std::string words = nearest ? "" : rest(w, kind < 0 ? 1 : 2);
        const auto all = places_of(kind, words);
        const Named* pick = all.size() == 1 ? &all[0] : nullptr;
        float best = 1e9f;
        for (auto& n : all) {
            if (nearest) {
                const float d = std::hypot(n.spot.x - s.x, n.spot.z - s.z);
                if (n.found && n.kind == 5) continue;
                if (d < best) { best = d; pick = &n; }
            } else if (plain(n.name) == plain(words) || (kind == 5 && n.name == "Korok " + words)) pick = &n;
        }
        if (!pick) {
            std::string t = all.empty() ? "No place matches" : "Which one?";
            for (size_t i = 0; i < all.size() && i < 12; i++) t += (i ? ", " : " ") + all[i].name;
            return r.fail(t);
        }
        to = pick->spot;
    }
    play_travel(to);
    r.say("On the way to " + to.name);
}

void inside(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    if (w.size() < 2) return misused(r, "inside");
    const bool shrine = w[1].starts_with("Dungeon");
    play_inside((shrine ? "CDungeon/" : "MainFieldDungeon/") + w[1], w.size() > 2 ? w[2] : "Entrance_1");
    r.say("On the way into " + w[1]);
}

void fields(Reply& r, const DevFields& f) {
    for (auto& [k, v] : f) {
        char* end = nullptr;
        strtod(v.c_str(), &end);
        r.data.emplace_back(k, v == "true" || v == "false" || (!v.empty() && !*end) ? v : quoted(v));
    }
}

void look(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    if (w.size() == 2 && w[1] == "stop") dev_look_stop();
    else if (w.size() == 3) {
        float v[2] = {};
        for (int i = 0; i < 2; i++)
            if (w[i + 1] != "keep" && !number(w[i + 1], v[i])) return r.fail("Angles must be degrees or keep");
        if (std::fabs(v[1]) > 89) return r.fail("The pitch goes from -89 to 89 degrees");
        dev_look(w[1] != "keep", v[0], w[2] != "keep", v[1]);
    } else if (w.size() != 2 || w[1] != "status") return misused(r, "look");
    fields(r, dev_look_state());
}

void fly(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    float v = 0;
    if (w.size() == 2 && (w[1] == "on" || w[1] == "off" || w[1] == "toggle")) {
        dev_fly_set(w[1] == "toggle" ? !dev_fly() : w[1] == "on");
    } else if (w.size() == 3 && w[1] == "mode" && (w[2] == "look" || w[2] == "level")) dev_fly_level(w[2] == "level");
    else if (w.size() == 3 && w[1] == "speed" && number(w[2], v) && v > 0 && v <= 2000) dev_fly_speed(v);
    else if (w.size() != 1) return misused(r, "fly");
    fields(r, dev_fly_state());
}

void life(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    float v = 0;
    if (w.size() != 2 || !number(w[1], v) || v < 1 || v > 120) return misused(r, "life");
    play_life((int)v);
    r.add("set", (int)v);
}

void teleport(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    PlaySpot to = {"those coordinates"};
    if (w.size() == 4 && number(w[1], to.x) && number(w[2], to.y) && number(w[3], to.z)) {
        play_travel(to);
        return r.add("state", std::string("travelling"));
    }
    if (w.size() != 2 || (w[1] != "status" && w[1] != "forget")) return misused(r, "teleport");
    if (w[1] == "forget") play_travel_stop();
    const bool on = s.traveling && w[1] == "status";
    r.add("state", std::string(on ? "travelling" : "idle"));
    if (on) r.add("left", s.travel_left);
}

void press(const Words& w, Reply& r) {
    float frames = 3;
    const bool hold = w[0] == "hold";
    if (w.size() < 2 || w.size() > (hold ? 2u : 3u) || (w.size() == 3 && (!number(w[2], frames) || frames < 1)) || !dev_press(w[1], hold ? -1 : (int)frames))
        return misused(r, hold ? "hold" : "press");
    fields(r, dev_input_state());
}

void release(const Words& w, Reply& r) {
    dev_release(w.size() > 1 ? w[1] : "all");
    fields(r, dev_input_state());
}

void stick(const Words& w, Reply& r) {
    float x = 0, y = 0, frames = -1;
    if (w.size() < 4 || w.size() > 5 || (w[1] != "l" && w[1] != "r") || !number(w[2], x) || !number(w[3], y) || (w.size() == 5 && !number(w[4], frames)))
        return misused(r, "stick");
    dev_stick(w[1] == "r", x, y, (int)frames);
    fields(r, dev_input_state());
}

void bench(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    const std::string a = w.size() > 1 ? lower(w[1]) : "status";
    if (a == "full" || a == "quick" || a == "spot") benchmark_start(a == "full" ? 0 : a == "quick" ? 1 : 3);
    else if (a == "cancel") benchmark_stop();
    else if (a == "route") {
        if (!benchmark_route(rest(w, 2))) return r.fail("No route has that name");
    } else if (a != "status") return misused(r, "bench");
    r.say(benchmark_state());
}

void blood_moon(const Words&, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    play_blood_moon();
    r.say("The blood moon rises when play resumes.");
}

void collectibles(const Words&, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    int seen = 0, all = 0, towers = 0;
    for (auto& p : places_of(0, "")) { all++; seen += p.found; }
    for (auto& p : places_of(1, "")) towers += p.found;
    r.add("koroks", s.koroks_found);
    r.add("shrines_found", seen);
    r.add("towers", towers);
    char b[160];
    snprintf(b, sizeof b, "Koroks %d of %d\nShrines found %d of %d\nTowers %d of 15", s.koroks_found, s.koroks_total, seen, all, towers);
    r.say(b);
}

void rupees(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    float v = 0;
    if (w.size() < 2) {
        r.add("rupees", s.rupees);
        r.add("locked", settings().infinite_rupees);
    } else if (w[1] == "lock" || w[1] == "unlock") {
        settings().infinite_rupees = w[1] == "lock";
        r.say(w[1] == "lock" ? "Rupees no longer run out" : "Rupees run out again");
    } else if (number(w[1], v) && v >= 0 && v <= 999999) {
        play_rupees((int)v);
        r.say("Rupees set to " + std::to_string((int)v));
    } else misused(r, "rupees");
}

void hearts(const Words& w, Reply& r) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    float v = 0;
    if (w.size() < 2) return r.add("hearts", s.max_life / 4.0);
    if (!number(w[1], v) || v < 3 || v > 30) return misused(r, "hearts");
    play_hearts((int)v);
    r.say("Hearts set to " + std::to_string((int)v));
}

void weather(const Words& w, Reply& r) {
    static const char* const names[] = {"normal", "dry", "calm", "clear", "cloudy", "rain", "downpour", "snow", "blizzard", "lightning", "storm", "sunshower"};
    if (w.size() > 1) {
        const auto it = std::find(std::begin(names), std::end(names), lower(w[1]));
        if (it == std::end(names)) return misused(r, "weather");
        settings().weather = (int)(it - names);
    }
    r.add("weather", std::string(names[std::clamp(settings().weather, 0, 11)]));
}

void shot(const Words& w, Reply& r) {
    const std::string f = rest(w, 1);
    if (f.size() < 5 || f.substr(f.size() - 4) != ".png" || f.find("..") != std::string::npos || f.find(':') != std::string::npos || f[0] == '/' || f[0] == '\\')
        return misused(r, "shot");
    if (!platform_screenshot(u8s(g_cfg.user_root / u8p(f)).c_str())) r.fail("The screenshot could not be saved");
    else r.say("Saved " + f);
}

void item(const Words& w, Reply& r, bool give, bool chest = false) {
    PlayStatus s;
    if (!in_world(r, s)) return;
    const WorldData* d = world_data();
    float count = 1;
    Words a = w;
    if (give && a.size() > 2 && number(a.back(), count)) a.pop_back();
    if (a.size() < 2 || !d) return misused(r, chest ? "chest" : give ? "give" : "take");
    const std::string want = plain(rest(a, 1));
    std::vector<const WorldItem*> found;
    for (auto& i : d->items) {
        if (plain(i.actor) == want || plain(i.name) == want) { found = {&i}; break; }
        if (plain(i.name + i.actor).find(want) != std::string::npos) found.push_back(&i);
    }
    if (found.size() != 1) {
        std::string t = found.empty() ? "No item matches" : "Which one?";
        for (size_t i = 0; i < found.size() && i < 12; i++) t += (i ? ", " : " ") + found[i]->name;
        return r.fail(t);
    }
    if (!give && found[0]->actor.rfind("Armor_", 0) != 0) return r.fail("Only armour can be taken");
    if (chest) {
        play_chest(found[0]->actor);
        return r.say("A chest with " + found[0]->name + " appears when play resumes.");
    }
    play_item(found[0]->actor, give ? std::clamp((int)count, 1, 999) : -1);
    r.say((give ? "Gave " : "Took ") + found[0]->name);
}

void panes(const Words& w, Reply& r) {
    using namespace guest;
    if (w.size() < 2) {
        std::string open;
        for (int id = 0; id < 100; id++)
            if (screen_open(id)) open += std::to_string(id) + " ";
        return r.say("Open screens: " + open);
    }
    int count = 0;
    std::function<void(uint32_t, int)> walk = [&](uint32_t p, int depth) {
        logf("pane %*s%s %08X at %.0f %.0f move %.0f %.0f size %.0f %.0f flags %02X alpha %d", depth * 2, "", (const char*)g_mem + p + kPaneName, p, rdf32(p + 0x54), rdf32(p + 0x64),
             rdf32(p + kPaneMove), rdf32(p + kPaneMove + 4), rdf32(p + 0x3C), rdf32(p + 0x40), rd8(p + kPaneFlags), rd8(p + kPaneAlpha));
        int left = 200;
        for (uint32_t c = rd32(p + kPaneChildren); is_heap(c) && c != p + kPaneChildren && left-- && ++count < 3000; c = rd32(c)) walk(c, depth + 1);
    };
    if (const uint32_t root = screen_root(atoi(w[1].c_str()))) walk(root, 0);
    r.say(std::to_string(count) + " panes in the log");
}

const std::vector<Command> kCommands = {
    {"panes", "[SCREEN]", "List a screen's panes in the log", 0, panes},
    {"help", "", "Show all commands", kPlayer | kRead, help},
    {"ping", "", "Answers if the game is alive", kRead, ping},
    {"exit", "", "Leave the game", kPlayer, quit},
    {"state", "", "Frame count, running time, FPS and in-game hour", kPlayer | kRead, state},
    {"pos", "", "Where Link is, copied as a line that goto accepts", kPlayer | kRead, pos},
    {"camera", "", "Where the camera is and looks", kPlayer | kRead, camera},
    {"version", "", "Program version and PC details", kPlayer | kRead, version},
    {"report", "", "Collect details for a bug report on the clipboard", kPlayer, report},
    {"get", "[KEY]", "Read one setting or all", kPlayer | kRead, get},
    {"set", "KEY VALUE", "Write a setting", 0, set},
    {"time", "[HOUR / freeze / unfreeze]", "Read, set or stop the clock", 0, hour},
    {"shot", "NAME.png", "Write a PNG picture", 0, shot},
    {"goto", "X Y Z / PLACE / a line from pos", "Travel to coordinates, a pos line or a named place", 0, go},
    {"tp", "X Y Z / PLACE / a line from pos", "Short for goto", 0, go},
    {"inside", "MAP [START]", "Travel into a shrine or Divine Beast: Dungeon000 to Dungeon136, RemainsWater, RemainsFire, RemainsWind, RemainsElectric, FinalTrial", 0, inside},
    {"teleport", "X Y Z / status / forget", "Travel to coordinates and follow the trip with status", 0, teleport},
    {"look", "YAW PITCH / status / stop", "Aim the camera, in degrees; keep leaves an angle alone", 0, look},
    {"fly", "[on / off / toggle / speed NUMBER / mode look / mode level]", "Fly with the left stick, X up, B down, stick click for speed", 0, fly},
    {"press", "BUTTON [FRAMES]", "Tap a button, 3 frames unless given", 0, press},
    {"hold", "BUTTON", "Keep a button down until release", 0, press},
    {"release", "[BUTTON / all]", "Let go of one button or everything", 0, release},
    {"stick", "l/r X Y [FRAMES]", "Push a stick, -1 to 1 each way", 0, stick},
    {"input", "", "What the console is pressing", 0, [](const Words&, Reply& r) { fields(r, dev_input_state()); }},
    {"bench", "[status / full / quick / spot / cancel / route PLACE]", "Start, watch or stop the speed test", kPlayer, bench},
    {"places", "[KIND] [WORDS]", "Names that goto accepts, by kind: shrine, tower, stable, village, landmark, korok", 0, places},
    {"bloodmoon", "", "Bring on a blood moon", 0, blood_moon},
    {"collectibles", "", "Cheat: the Koroks, shrines and towers found", 0, collectibles},
    {"rupees", "[AMOUNT / lock / unlock]", "Cheat: read, set or hold rupees", 0, rupees},
    {"hearts", "[3 to 30]", "Cheat: show or set the heart containers", 0, hearts},
    {"life", "QUARTERS", "Set how hurt Link is, in quarter hearts", 0, life},
    {"weather", "[KIND]", "Cheat: show or hold the weather: normal, dry, calm, clear, cloudy, rain, downpour, snow, blizzard, lightning, storm, sunshower", 0, weather},
    {"give", "ITEM [COUNT]", "Put an item in the pouch, in play", 0, [](const Words& w, Reply& r) { item(w, r, true); }},
    {"chest", "ITEM", "Drop a chest with an item next to Link", 0, [](const Words& w, Reply& r) { item(w, r, true, true); }},
    {"take", "ITEM", "Remove one piece of armour, in play", 0, [](const Words& w, Reply& r) { item(w, r, false); }},
};

Reply run(const std::string& line, int need) {
    Words w;
    std::istringstream in(line);
    for (std::string one; in >> one;) w.push_back(one);
    Reply r;
    if (w.empty()) return r;
    for (auto& c : kCommands)
        if (lower(w[0]) == c.name && ((g_developer && need != kRead) || (c.flags & need))) {
            c.fn(w, r);
            return r;
        }
    r.fail("Unknown command");
    return r;
}
}

void console_developer() { g_developer = true; }

std::string console_run(const std::string& line) {
    const Reply r = run(line, kPlayer);
    if (line.rfind("pos", 0) == 0 && r.ok) SDL_SetClipboardText(r.text.c_str());
    if (!r.text.empty() || r.data.empty()) return r.text;
    std::string t;
    for (auto& [k, v] : r.data) t += (t.empty() ? "" : "\n") + k + "\t" + (v[0] == '"' ? v.substr(1, v.size() - 2) : v);
    return t;
}

std::string console_json(const std::string& line) {
    const Reply r = run(line, kRead);
    if (!r.ok) return "{\"ok\":false,\"error\":" + quoted(r.text) + "}";
    std::string d;
    for (auto& [k, v] : r.data) d += (d.empty() ? "" : ",") + quoted(k) + ":" + v;
    if (d.empty() && !r.text.empty()) d = "\"text\":" + quoted(r.text);
    return "{\"ok\":true,\"data\":{" + d + "}}";
}
