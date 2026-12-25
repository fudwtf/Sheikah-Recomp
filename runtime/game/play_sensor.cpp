#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "core/words.h"
#include "menu/ui.h"
#include "world_data.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>

using namespace guest;

namespace {
constexpr uint32_t kSlate = 0x104698F8, kMode = 0x31A0;
constexpr uint32_t kLookup = 0x03082C70, kSetText = 0x03082D88, kSetPaneText = 0x03A35148, kPanelMessages = 0x1052F370, kMapMessages = 0x10534468;
constexpr uint32_t kPanelLayout = 0xC, kPanelState = 0x8C, kPanelScreen = 0xA0, kPanelArrows = 0xA8, kOff = 0xAC, kShrine = 0xB8, kTarget = 0xC4, kSide = 0xD4;
constexpr uint32_t kFound = 0x29, kGoal = 0x44, kHere = 0x38;

std::atomic<bool> g_selected{false};
uint32_t g_button = 0, g_radar = 0;
uint8_t g_native_found = 0;
uint32_t g_native_goal[3];
bool g_found = false;
float g_goal[3];
std::chrono::steady_clock::time_point g_next;
thread_local uint32_t t_file = 0;

bool testing() {
    static const bool on = getenv("SHEIKAH_KOROK_SENSOR") != nullptr;
    return on;
}

bool selected() {
    if (testing()) return true;
    if (!g_selected.load(std::memory_order_relaxed)) return false;
    const uint32_t slate = rd32(kSlate);
    return settings().korok_sensor && slate && rd32(slate + kMode) == 0;
}

uint32_t text(int which) {
    static const char* const kTexts[] = {"Hidden Koroks", "A Korok is near", "Looking for Koroks."};
    static const uint32_t at = [] {
        const bool same = settings().menu_language.empty() || settings().menu_language == game_language().substr(2);
        const uint32_t p = sys_alloc(3 * 0x80);
        for (int i = 0; i < 3; i++) {
            const std::string shown = same ? tr(kTexts[i]) : kTexts[i];
            uint32_t to = p + i * 0x80;
            for (size_t k = 0; k < shown.size() && to < p + i * 0x80 + 0x7E; to += 2) {
                const uint8_t c = shown[k];
                const int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : 2;
                uint32_t letter = more == 0 ? c : c & (more == 1 ? 0x1F : 0x0F);
                for (int n = 1; n <= more; n++) letter = letter << 6 | (shown[k + n] & 0x3F);
                wr16(to, (uint16_t)letter);
                k += more + 1;
            }
            wr16(to, 0);
        }
        return p;
    }();
    return at + which * 0x80;
}

uint32_t text_length(uint32_t at) {
    uint32_t n = 0;
    while (rd16(at + n * 2)) n++;
    return n;
}

const char* c_text(uint32_t safe_string) {
    const uint32_t p = safe_string > 0x10000000 ? rd32(safe_string) : 0;
    return p > 0x10000000 && p < g_mem2_end ? (const char*)g_mem + p : "";
}

void side_label(PPCContext& ctx, uint32_t button, bool koroks) {
    static const uint32_t at = [] {
        const uint32_t p = sys_alloc(0x40);
        strcpy((char*)g_mem + p + 0x20, "T_Btn_00");
        strcpy((char*)g_mem + p + 0x30, "0031");
        wr32(p, p + 0x20);
        wr32(p + 4, kTextTable);
        wr32(p + 8, p + 0x30);
        wr32(p + 12, kTextTable);
        return p;
    }();
    Saved keep(ctx);
    wr32(at + 16, 0);
    wr32(at + 20, 0);
    if (koroks) {
        wr32(at + 16, text(0));
        wr32(at + 20, text_length(text(0)));
    } else guest_call(ctx, kLookup, {kPanelMessages, at + 8, at + 16});
    if (rd32(at + 16)) guest_call(ctx, kSetText, {rd32(button + kPanelLayout), at, at + 16});
}

bool side_place(uint32_t panel, bool koroks) {
    const uint32_t layout = rd32(panel + kPanelLayout), root = is_heap(layout) ? rd32(layout + kPanelLayout) : 0;
    const uint32_t group = is_heap(root) ? find_pane(root, "N_SubIn_00", 4) : 0;
    if (!group) return false;
    float y = 0;
    if (koroks) {
        const uint32_t shrine = find_pane(root, "Pa_Btn_01", 5), side = find_pane(group, "Pa_SubBtnChange_00", 2);
        const uint32_t rows = shrine ? rd32(shrine + kPaneParent) : 0;
        if (!is_heap(rows) || !side) return false;
        y = rdf32(rows + kPaneMove + 4) + rdf32(shrine + kPaneMove + 4) - rdf32(side + kPaneMove + 4);
    }
    wrf32(group + kPaneMove + 4, y);
    wr8(group + kPaneFlags, rd8(group + kPaneFlags) | 0x10);
    return true;
}

void on_panel_focus(PPCContext& ctx) {
    const uint32_t panel = ctx.r[3], hovered = ctx.r[4], screen = rd32(panel + kPanelScreen), button = rd32(panel + kSide);
    const uint32_t state = rd32(panel + kPanelState);
    if (!screen || rd32(screen + 0x74) != 42 || !button || !rd32(panel + kPanelArrows)) return;
    if (state == 2 || state == 4 || state == 6 || hovered == button) return;
    if (!settings().korok_sensor || hovered == rd32(panel + kTarget)) {
        if (g_button == button) {
            side_place(panel, false);
            side_label(ctx, button, false);
            g_button = 0;
        }
        return;
    }
    if (hovered != rd32(panel + kShrine) || !side_place(panel, true)) return;
    side_label(ctx, button, true);
    g_button = button;
    ctx.r[4] = button;
}

void on_panel_select(PPCContext& ctx) {
    const uint32_t panel = ctx.r[3], button = ctx.r[4], shrine = rd32(panel + kShrine), slate = rd32(kSlate);
    const bool was = g_selected, koroks = button && button == g_button && button == rd32(panel + kSide) && shrine;
    if (koroks) {
        g_selected = settings().korok_sensor;
        g_next = {};
        ctx.r[4] = shrine;
        if (g_selected) logf("play: the Sheikah Sensor looks for Koroks");
    } else if (button == shrine || button == rd32(panel + kOff)) g_selected = false;
    if ((koroks || button == shrine) && was != g_selected && slate && rd32(slate + kMode) == 0) wr32(slate + kMode, 3);
}

void on_radar_start(PPCContext& ctx) {
    const uint32_t radar = ctx.r[3];
    if (!g_radar || radar != g_radar) return;
    wr8(radar + kFound, g_native_found);
    for (int i = 0; i < 3; i++) wr32(radar + kGoal + i * 4, g_native_goal[i]);
    g_radar = 0;
}

void look(const float here[3]) {
    const WorldData* w = world_data();
    g_found = false;
    float best = 50;
    for (size_t i = 0; w && i < w->koroks.size(); i++) {
        const auto& k = w->koroks[i];
        const float dx = k.x - here[0], dy = k.y - here[1], dz = k.z - here[2];
        if (std::fabs(dx) > best || std::fabs(dz) > best) continue;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d >= best || (!testing() && play_korok_found(i))) continue;
        best = d;
        g_found = true;
        g_goal[0] = k.x, g_goal[1] = k.y, g_goal[2] = k.z;
    }
}

void on_radar(PPCContext& ctx) {
    if (!selected() || !stage_is_field()) return;
    const uint32_t radar = ctx.r[3];
    const auto now = std::chrono::steady_clock::now();
    if (now >= g_next) {
        const bool was = g_found, first = g_next == std::chrono::steady_clock::time_point{};
        const float here[3] = {rdf32(radar + kHere), rdf32(radar + kHere + 4), rdf32(radar + kHere + 8)};
        look(here);
        if (first || was != g_found) logf(g_found ? "play: Korok at %.1f %.1f %.1f" : "play: no Korok near", g_goal[0], g_goal[1], g_goal[2]);
        g_next = now + std::chrono::milliseconds(250);
    }
    g_radar = radar;
    g_native_found = rd8(radar + kFound);
    for (int i = 0; i < 3; i++) g_native_goal[i] = rd32(radar + kGoal + i * 4);
    wr8(radar + kFound, g_found);
    for (int i = 0; g_found && i < 3; i++) wrf32(radar + kGoal + i * 4, g_goal[i]);
}

void on_lookup(PPCContext& ctx) { t_file = ctx.r[3]; }

void on_lookup_done(PPCContext& ctx) {
    if (!selected()) return;
    const char *file = c_text(t_file), *label = c_text(ctx.r[30]);
    int which = -1;
    if (!strcmp(label, "0030") && !strcmp(file, "LayoutMsg/MainScreen_00")) which = 1;
    else if (!strcmp(label, "0001") && !strcmp(file, "LayoutMsg/AppSystemWindowNoBtn_00")) which = 2;
    if (which < 0) return;
    wr32(ctx.r[1] + 8, text(which));
    wr32(ctx.r[1] + 12, text_length(text(which)));
}

void map_label(PPCContext& ctx) {
    static uint32_t named = 0;
    const uint32_t root = screen_open(42) ? screen_root(42) : 0;
    const bool koroks = selected();
    if (!is_heap(root) || (!koroks && !named)) {
        named = 0;
        return;
    }
    if (koroks == (named == root)) return;
    static const uint32_t at = [] {
        const uint32_t p = sys_alloc(0x20);
        strcpy((char*)g_mem + p + 0x10, "Shline");
        wr32(p, p + 0x10);
        wr32(p + 4, kTextTable);
        return p;
    }();
    const uint32_t icon = find_pane(root, "Pa_SensorIcon_00", 12);
    if (!icon) return;
    Saved keep(ctx);
    wr32(at + 8, koroks ? text(0) : 0);
    wr32(at + 12, koroks ? text_length(text(0)) : 0);
    if (!koroks) guest_call(ctx, kLookup, {kMapMessages, at, at + 8});
    if (!rd32(at + 8)) return;
    bool done = false;
    for (const char* name : {"T_SensorOn_00", "T_SensorOn_01"})
        if (const uint32_t pane = find_pane(icon, name, 8)) {
            guest_call(ctx, kSetPaneText, {pane, at + 8, 0});
            done = true;
        }
    if (done) named = koroks ? root : 0;
}

struct Hook { uint32_t at; PPCSlotHook fn; uint32_t original = 0; };
Hook g_hooks[] = {{0x02F1E658, on_panel_focus}, {0x02F1F98C, on_panel_select}, {0x02A35F7C, on_radar_start}, {0x02A363A0, on_radar}, {kLookup, on_lookup}, {0x03082CD0, on_lookup_done}};
}

void sensor_tick(PPCContext& ctx, bool world) {
    static bool on = false;
    const bool want = settings().korok_sensor || testing();
    if (!want) g_selected = false;
    if (on) map_label(ctx);
    if (on == want || (!want && (g_radar || g_button) && world)) return;
    on = want;
    if (!want) g_radar = g_button = 0;
    for (Hook& h : g_hooks) {
        if (!h.original) h.original = rd32(h.at);
        if (!ppc_slot_hook(h.at, h.original, want ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
    }
}
