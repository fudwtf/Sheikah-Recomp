#include "play.h"
#include "play_guest.h"
#include "menu/ui.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

float scene_shape();

namespace guest {
uint32_t screen(int id) {
    const uint32_t all = rd32(kScreens);
    return all && (uint32_t)id < rd32(all + 0x14) ? rd32(rd32(all + 0x18) + id * 4) : 0;
}

bool screen_open(int id) {
    const uint32_t s = screen(id);
    return s && (rd8(s + 0x96) == 1 || rd8(s + 0x96) == 2);
}

bool is_heap(uint32_t p) { return p > 0x10000000 && p < g_mem2_end && !(p & 3); }

bool pane_is(uint32_t pane, const char* name) { return is_heap(pane) && !strcmp((const char*)g_mem + pane + kPaneName, name); }

uint32_t find_pane(uint32_t pane, const char* name, int depth) {
    if (pane_is(pane, name)) return pane;
    int left = 200;
    for (uint32_t c = rd32(pane + kPaneChildren); depth > 0 && is_heap(c) && c != pane + kPaneChildren && left--; c = rd32(c))
        if (const uint32_t found = find_pane(c, name, depth - 1)) return found;
    return 0;
}

uint32_t screen_root(int id) {
    const uint32_t s = screen(id), a = is_heap(s) ? rd32(s + 0x18) : 0, root = is_heap(a) ? rd32(a + 0xC) : 0;
    return pane_is(root, "RootPane") ? root : 0;
}
}

using namespace guest;

namespace {
enum Side { Own = 9 };
constexpr int kTitle = 1, kCamera = 4;
struct Part {
    int screen;
    const char* name;
    int depth, ax, ay, hide;
    bool children = false;
    uint32_t pane = 0;
};
Part g_parts[] = {
    {37, "Pa_HeartGauge_00", 3, -1, 1, HUD_HEARTS}, {37, "N_ProMode_00", 3, -1, 1, HUD_MASTER},
    {37, "Pa_SinJu_00", 2, -1, 1, HUD_ABILITIES}, {37, "Pa_SinJu_01", 2, -1, 1, HUD_ABILITIES}, {37, "Pa_SinJu_02", 2, -1, 1, HUD_ABILITIES},
    {37, "Pa_SinJu_03", 2, -1, 1, HUD_ABILITIES}, {37, "Pa_Sensor_00", 2, 1, -1, HUD_SENSORS}, {37, "Pa_SoundGauge_00", 2, 1, -1, HUD_SENSORS},
    {37, "Pa_TempMeter_00", 2, 1, -1, HUD_SENSORS}, {37, "Pa_Weather_00", 2, 1, -1, HUD_SENSORS}, {37, "Pa_Time_00", 2, 1, -1, HUD_SENSORS},
    {42, "N_Cut_01", 2, 1, -1, HUD_MINIMAP}, {45, "N_MainAll_00", 2, -1, 1, -1},
    {2, "Pa_Ganbari_00", 1, Own, 0, HUD_STAMINA}, {2, "Pa_GanbariEx_00", 1, Own, 0, HUD_STAMINA},
    {2, "N_EnemyGauge_00", 1, Own, 0, HUD_ENEMY_BARS, true}, {2, "N_EnemyMark_00", 1, Own, 0, HUD_AWARENESS, true},
    {12, "RootPane", 0, 0, -1, HUD_PROMPTS},
};

struct Held { uint32_t pane, name; float x, y, sx, sy, wx, wy, wsx, wsy; };
std::vector<Held> g_held;

Held& hold(uint32_t pane) {
    const float x = rdf32(pane + kPaneMove), y = rdf32(pane + kPaneMove + 4), sx = rdf32(pane + kPaneScale), sy = rdf32(pane + kPaneScale + 4);
    for (auto& h : g_held)
        if (h.pane == pane) {
            if (x != h.wx) h.x = h.wx = x;
            if (y != h.wy) h.y = h.wy = y;
            if (sx != h.wsx) h.sx = h.wsx = sx;
            if (sy != h.wsy) h.sy = h.wsy = sy;
            return h;
        }
    g_held.push_back({pane, rd32(pane + kPaneName), x, y, sx, sy, x, y, sx, sy});
    return g_held.back();
}

void put(Held& h, float x, float y, float sx, float sy) {
    if (x == h.wx && y == h.wy && sx == h.wsx && sy == h.wsy) return;
    h.wx = x; h.wy = y; h.wsx = sx; h.wsy = sy;
    wrf32(h.pane + kPaneMove, x);
    wrf32(h.pane + kPaneMove + 4, y);
    wrf32(h.pane + kPaneScale, sx);
    wrf32(h.pane + kPaneScale + 4, sy);
    wr8(h.pane + kPaneFlags, rd8(h.pane + kPaneFlags) | 0x10);
}

struct Frame {
    float shape = 1, right = 640, top = 360;
    bool tall = false, edges = false;
    bool operator==(const Frame&) const = default;
};

std::atomic<float> g_window{1};
std::atomic<bool> g_squashed{false}, g_scope{false};
Frame g_frame;

Frame wanted_frame() {
    const Settings& s = settings();
    const float shape = g_window;
    const bool tall = shape < 1, edges = s.hud_edges && !(tall && g_scope);
    return {tall ? shape : 1.0f, shape > 1 && edges ? 640 * shape : 640.0f, tall && !edges ? 360 * shape : 360.0f, tall, edges};
}

const Frame& frame() { return g_frame; }

void let_go() {
    for (Held& h : g_held)
        if (rd32(h.pane + kPaneName) == h.name) {
            hold(h.pane);
            put(h, h.x, h.y, h.sx, h.sy);
        }
    g_held.clear();
}

void place(uint32_t pane, int ax, int ay, float k, float squash = 1) {
    Held& h = hold(pane);
    if (ax == Own) return put(h, h.x, h.y, h.sx * k, h.sy * k * squash);
    uint32_t ups[8];
    int n = 0;
    for (uint32_t up = rd32(pane + kPaneParent); is_heap(up) && n < 8; up = rd32(up + kPaneParent)) ups[n++] = up;
    float cx = ax * frame().right, cy = ay * frame().top;
    while (n--) {
        const float sx = rdf32(ups[n] + kPaneScale), sy = rdf32(ups[n] + kPaneScale + 4);
        cx = (cx - rdf32(ups[n] + kPaneMove)) / (sx ? sx : 1);
        cy = (cy - rdf32(ups[n] + kPaneMove + 4)) / (sy ? sy : 1);
    }
    const float from = squash != 1 ? ay * 360.0f : cy;
    put(h, cx + (h.x - cx) * k, cy + (h.y - from) * k * squash, h.sx * k, h.sy * k * squash);
}

void cover(uint32_t pane, int side) {
    Held& h = hold(pane);
    const float wide = 1 / frame().shape, edge = side * 640.0f;
    put(h, edge + (h.x - edge) * wide, h.y, h.sx * wide, h.sy);
}

void pin(uint32_t pane, int side) {
    if (!pane) return;
    Held& h = hold(pane);
    const float edge = side * 360.0f, shape = frame().shape;
    put(h, h.x, edge + (h.y - edge) * shape, h.sx, h.sy * shape);
}

void fill_height(uint32_t pane) {
    if (!pane) return;
    Held& h = hold(pane);
    put(h, h.x, h.y, h.sx, h.sy / frame().shape);
}

void fill_upwards(uint32_t pane) {
    if (!pane) return;
    Held& h = hold(pane);
    const float height = rdf32(pane + kPaneSize + 4), top = h.y / frame().shape;
    if (height > 0) put(h, h.x, top, h.sx, (top - h.y) / height + h.sy);
}

bool fits_scope(const Frame& f) { return f.shape >= 0.74f; }

void darken_edges(uint32_t pane) {
    constexpr float kHeight = 758, kFrame = 107, kTop = 253;
    if (!pane) return;
    Held& h = hold(pane);
    const float shape = frame().shape, thick = (360 - kTop * shape) / kFrame;
    wrf32(pane + kPaneSize + 4, (kHeight - 2 * kFrame) * shape / thick + 2 * kFrame);
    put(h, h.x, h.y * shape, h.sx, h.sy * thick);
}

bool scope_open() {
    const uint32_t root = screen_open(37) ? screen_root(37) : 0, scope = root ? find_pane(root, "Pa_CameraPointer_00", 2) : 0, view = scope ? find_pane(scope, "N_InOut_00", 1) : 0;
    return view && rd8(view + kPaneAlpha) > 0;
}

template <typename F> void each_child(uint32_t pane, F fn) {
    int left = 60;
    for (uint32_t c = rd32(pane + kPaneChildren); is_heap(c) && c != pane + kPaneChildren && left--; c = rd32(c)) fn(c);
}
}

namespace {
std::atomic<float> g_scale[std::size(g_parts)], g_talk{1};
std::atomic<bool> g_forget{false}, g_menu{false};

int screen_of(uint32_t layout) {
    const uint32_t all = rd32(kScreens);
    const int count = is_heap(all) ? std::min<int>(rd32(all + 0x14), 128) : 0;
    for (int i = 0; i < count; i++)
        if (const uint32_t s = screen(i); is_heap(s) && rd32(s + 0x18) == layout) return i;
    return -1;
}

void squash_unless_part(uint32_t pane, int ax, int ay) {
    for (const Part& p : g_parts)
        if (p.pane == pane) return;
    place(pane, ax, ay, 1, frame().shape);
}

void tall_layout(uint32_t layout, uint32_t root) {
    const float squash = frame().shape;
    const bool edges = frame().edges;
    const int id = screen_of(layout);
    auto is_any = [](uint32_t pane, std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&](const char* n) { return pane_is(pane, n); });
    };
    switch (id) {
    case 0: case 30: case 69: case 94: case 95: return;
    case 29:
        for (const char* line : {"W_Line_00", "W_Line_02"})
            if (const uint32_t pane = find_pane(root, line, 3)) place(pane, 0, 0, 1, squash);
        darken_edges(find_pane(root, "W_BlackBG_00", 3));
        return;
    case kCamera:
        each_child(root, [&](uint32_t c) {
            if (!pane_is(c, "N_InOut_00")) return place(c, 0, 0, 1, squash);
            each_child(c, [&](uint32_t part) {
                if (is_any(part, {"N_ModeCamera_00", "Pa_SystemWindow_00"})) place(part, 0, 0, 1, squash);
                if (!pane_is(part, "Pa_ScanningLine_00")) return;
                for (const char* line : {"N_CaptureText_01", "N_Capture_01"}) pin(find_pane(part, line, 1), 1);
                pin(find_pane(part, "N_Align_00", 3), -1);
            });
            if (const uint32_t view = find_pane(c, "N_FirstOut_00", 3)) fill_height(find_pane(view, "P_Capture_00", 1));
        });
        return;
    case 2:
        each_child(root, [&](uint32_t c) {
            if (!is_any(c, {"N_EnemyMark_00", "N_EnemyGauge_00"})) squash_unless_part(c, Own, 0);
        });
        return;
    case 3: case 68:
        each_child(root, [&](uint32_t cursor) {
            each_child(cursor, [&](uint32_t type) { each_child(type, [&](uint32_t corner) { place(corner, Own, 0, 1, squash); }); });
        });
        return;
    case kTitle:
        each_child(root, [&](uint32_t all) {
            if (!pane_is(all, "N_InOut_00")) return;
            each_child(all, [&](uint32_t c) {
                if (is_any(c, {"N_1_Arrow_00", "N_2_Horse_00", "N_4_SenakaLink_00", "N_5_Gardian_00"})) cover(c, -1);
                else if (is_any(c, {"N_0_MainV_00", "N_3_Gake_00", "N_6_MainVE_00"})) cover(c, 0);
                else if (pane_is(c, "N_All_00")) each_child(c, [&](uint32_t part) { if (!is_any(part, {"N_Base_00", "N_Base_01"})) place(part, 0, 0, 1, squash); });
                else if (!pane_is(c, "P_BackGround_00")) place(c, 0, 0, 1, squash);
            });
        });
        return;
    case 37:
        if (!edges) {
            if (const uint32_t scope = fits_scope(frame()) ? find_pane(root, "Pa_CameraPointer_00", 2) : 0) place(scope, 0, 0, 1 / squash);
            break;
        }
        each_child(root, [&](uint32_t all) {
            each_child(all, [&](uint32_t c) {
                if (fits_scope(frame()) && pane_is(c, "Pa_CameraPointer_00")) return cover(c, 0);
                const float y = hold(c).y;
                const bool low = y < -100 || is_any(c, {"Pa_Weather_00", "Pa_LocationNameS_00"});
                squash_unless_part(c, 0, low ? -1 : y > 10 || pane_is(c, "N_State_00") ? 1 : 0);
            });
        });
        return;
    case 5: case 6: case 7: case 28: case 42:
        if (!edges || g_menu) break;
        place(root, 0, -1, 1, squash);
        return;
    case 10: case 24: case 25: case 26: case 27: case 36: case 84:
        if (!edges || g_menu) break;
        place(root, 0, 1, 1, squash);
        return;
    case 8:
        if (!edges) break;
        each_child(root, [&](uint32_t c) { place(c, 0, is_any(c, {"Pa_Finish_00", "Pa_NewRecord_00"}) ? 0 : 1, 1, squash); });
        return;
    case 45:
        each_child(root, [&](uint32_t c) {
            if (edges && pane_is(c, "N_All_00")) each_child(c, [&](uint32_t part) { squash_unless_part(part, 0, 0); });
            else if (is_any(c, {"N_All_00", "N_CaptureText_00", "N_CaptureTextBlur_00"})) place(c, 0, 0, 1, squash);
        });
        return;
    case 78:
        each_child(root, [&](uint32_t c) { if (!is_any(c, {"N_InOut_00", "N_InOutDemo_00"})) place(c, 0, 0, 1, squash); });
        if (const uint32_t tips = find_pane(root, "N_LogoInOut_00", 1)) {
            fill_height(find_pane(tips, "P_Black_00", 1));
            fill_upwards(find_pane(tips, "P_Capture_00", 1));
        }
        return;
    case 53: case 57: case 58:
        fill_height(find_pane(root, "P_Capture_00", 2));
        break;
    }
    place(root, 0, 0, 1, squash);
}
}

void hud_layout(uint32_t layout) {
    if (g_forget.exchange(false)) g_held.clear();
    if (const Frame now = wanted_frame(); now != g_frame) {
        let_go();
        g_frame = now;
    }
    auto owns = [&](int id) { const uint32_t s = screen(id); return is_heap(s) && rd32(s + 0x18) == layout; };
    for (int id : {17, 74, 75, 76})
        if (owns(id)) {
            if (const uint32_t root = rd32(layout + 0xC); pane_is(root, "RootPane")) {
                const float k = g_talk;
                place(root, 0, -1, k, frame().shape);
                if (const uint32_t list = find_pane(root, "N_BtnNum_00", 3)) {
                    Held& h = hold(list);
                    put(h, h.x / k, h.y + std::max(0.0f, k - 1) * 256 / k, h.sx, h.sy);
                }
            }
            return;
        }
    if (g_squashed)
        if (const uint32_t root = rd32(layout + 0xC); pane_is(root, "RootPane")) tall_layout(layout, root);
    int id = -1;
    bool mine = false;
    for (size_t i = 0; i < std::size(g_parts); i++) {
        Part& p = g_parts[i];
        if (p.screen != id) mine = owns(id = p.screen);
        if (!mine) continue;
        if (!pane_is(p.pane, p.name)) {
            const uint32_t root = screen_root(p.screen);
            p.pane = root ? find_pane(root, p.name, p.depth) : 0;
            if (!p.pane) continue;
        }
        const float k = g_scale[i], squash = p.screen == 2 || p.screen == 12 || ((p.screen == 37 || p.screen == 45) && frame().edges && pane_is(rd32(p.pane + kPaneParent), "N_All_00")) ? frame().shape : 1;
        if (!p.children) { place(p.pane, p.ax, p.ay, k, squash); continue; }
        each_child(p.pane, [&](uint32_t c) { place(c, Own, 0, k, squash); });
    }
}

bool hud_tick(bool world, int life) {
    static double hurt = -10, idle = 0;
    static int before = 0;
    static bool active = false;
    const Settings& s = settings();
    const double clock = play_clock();
    g_window = scene_shape();
    const Frame now = wanted_frame();
    if (now.tall) g_squashed = true;
    if (world && life < before) hurt = clock;
    before = life;
    const bool hides = std::find(s.hud_hide.begin(), s.hud_hide.end(), true) != s.hud_hide.end();
    const bool on = world && (s.hud_size != 100 || s.hud_dynamic || hides);
    const uint32_t ui = rd32(kUi);
    const bool menu = ui && rd32(ui + kUiState) & 4 && rd32(ui + kUiMenu);
    g_menu = menu;
    g_scope = world && !menu && now.tall && !fits_scope(now) && scope_open();
    g_map_framed = g_scope.load();
    for (size_t i = 0; i < std::size(g_parts); i++) {
        const Part& p = g_parts[i];
        const bool gone = p.hide >= 0 && s.hud_hide[p.hide], markers = p.ax == Own, quiet = s.hud_dynamic && !markers && p.hide != HUD_PROMPTS && clock - hurt > 5;
        g_scale[i] = !on || menu ? 1.0f : gone || quiet ? 0.0f : s.hud_size / 100.0f;
    }
    g_talk = s.text_size / 100.0f;
    if (on || s.text_size != 100 || g_squashed) {
        if (!active) g_forget = true;
        active = true;
        idle = clock;
    } else if (active && clock - idle > 1) active = false;
    return active;
}
