#include "core/runtime.h"
#include "actions.h"
#include "keymouse.h"
#include "cemu/prepare.h"
#include "game/play.h"
#include "game/play_dev.h"
#include "menu/bench.h"
#include "menu/ui.h"
#include "game/world_data.h"
#include "core/words.h"
#include <string_view>
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

extern std::atomic<bool> g_settings_dirty;
void settings_save();
void boot_dismiss();
bool boot_loading_done();
bool platform_screenshot(const char* path);
void platform_toggle_fullscreen();

std::atomic<bool> g_hold_30fps{false};
std::atomic<bool> g_ui_wants_text{false};
std::atomic<int> g_ui_input_source{0}, g_pad_family{0};
std::atomic<bool> g_pad_dualshock{false};
bool (*g_vpad_motion)(VpadMotion& m) = nullptr;
void (*g_motion_sensor)(uint64_t ts_ns, int sensor, const float* data) = nullptr;
std::atomic<bool> g_cutscene{false}, g_map_framed{false}, g_in_dungeon{false}, g_motion_aiming{false}, g_game_menu{false}, g_inventory{false}, g_wheel_in_menu{false}, g_tilt_device{false}, g_pointer_wanted{false};

void benchmark_start(int suite);
namespace {
using Clock = std::chrono::steady_clock;

struct Pad {
    SDL_JoystickID id;
    SDL_Gamepad* pad;
    std::string name;
    int family = 0;
    bool dualshock = false;
    void show() const { g_pad_family = family, g_pad_dualshock = dualshock; }
};
std::mutex g_mtx;
std::vector<Pad> g_pads;

std::mutex g_state_mtx;
PadState g_state;
GyroInput g_gyro;
FreeInput g_free;

SDL_Window* g_window = nullptr;
bool g_focused = true;
bool g_suppress = false;
std::atomic<bool> g_durability_key{false};
Clock::time_point g_combo_start{};
bool g_combo_fired = false;
uint32_t g_prev_ui_pad = 0;

std::atomic<CaptureKind> g_capture{CaptureKind::None};
int g_capture_button = 0, g_capture_slot = 0;
Clock::time_point g_capture_start{};

std::mutex g_ui_mtx;
std::vector<UiEvent> g_ui_events;

float apply_deadzone(float& x, float& y, float dz) {
    float mag = std::sqrt(x * x + y * y);
    if (mag <= dz || mag <= 0.0001f) { x = y = 0; return 0; }
    float scaled = std::min(1.0f, (mag - dz) / (1.0f - dz));
    x = x / mag * scaled;
    y = y / mag * scaled;
    return scaled;
}

float axis_value(SDL_Gamepad* p, SDL_GamepadAxis a) { return SDL_GetGamepadAxis(p, a) / 32767.0f; }

bool pad_input_down(SDL_Gamepad* p, int code, float trigger_threshold = 0.4f) {
    if (code == kUnbound) return false;
    if (code >= kAxisBase) return axis_value(p, (SDL_GamepadAxis)(code - kAxisBase)) > trigger_threshold;
    return SDL_GetGamepadButton(p, (SDL_GamepadButton)code);
}

int pad_family(SDL_Gamepad* p, const std::string& name) {
    enum { Nintendo, Xbox, PlayStation, Deck };
    struct Maker { int vendor; const char* words; int family; };
    static const Maker makers[] = {
        {0x054C, "ps3 ps4 ps5 playstation dualsense dualshock sixaxis", PlayStation},
        {0x057E, "switch joycon joy-con nintendo gamecube", Nintendo},
        {0x2DC8, "", Xbox},
        {0x28DE, "", Xbox},
        {0x045E, "xbox x-box xinput x360", Xbox},
    };
    static const char* forced = getenv("SHEIKAH_PAD_TYPE");
    if (forced) return atoi(forced);
    const char* type = SDL_GetGamepadStringForType(SDL_GetGamepadType(p));
    std::string known = name + " " + (type ? type : "");
    std::transform(known.begin(), known.end(), known.begin(), [](unsigned char c) { return (char)tolower(c); });
    const auto named = [&](std::string_view words) {
        for (size_t at = 0; at < words.size();) {
            const size_t end = std::min(words.find(' ', at), words.size());
            if (known.find(words.substr(at, end - at)) != std::string::npos) return true;
            at = end + 1;
        }
        return false;
    };
    const int vendor = SDL_GetGamepadVendor(p);
    for (const Maker& m : makers) {
        if (vendor != m.vendor && !named(m.words)) continue;
        if (vendor != 0x28DE || m.vendor != vendor) return m.family;
        const bool virtual_pad = name.empty() || known.find("steam virtual") != std::string::npos || known.find("steam controller") != std::string::npos;
        const bool deck = SDL_GetGamepadProduct(p) == 0x1205 || known.find("steam deck") != std::string::npos || (virtual_pad && platform_handheld() == 2);
        return deck ? Deck : Xbox;
    }
    return Nintendo;
}

bool g_own_sensors = false;
SDL_SensorID g_own_accel = 0, g_own_gyro = 0;

bool pad_has_gyro() {
    std::lock_guard lk(g_mtx);
    for (auto& p : g_pads)
        if (SDL_GamepadHasSensor(p.pad, SDL_SENSOR_GYRO)) return true;
    return false;
}

void open_own_sensors() {
    if (!SDL_InitSubSystem(SDL_INIT_SENSOR)) {
        logf("input: this handheld's own sensors are unavailable: %s", SDL_GetError());
        return;
    }
    int count = 0;
    SDL_SensorID* ids = SDL_GetSensors(&count);
    SDL_Sensor *accel = nullptr, *gyro = nullptr;
    for (int i = 0; ids && i < count; i++) {
        const SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);
        if (type == SDL_SENSOR_ACCEL && !accel && (accel = SDL_OpenSensor(ids[i]))) g_own_accel = ids[i];
        if (type == SDL_SENSOR_GYRO && !gyro && (gyro = SDL_OpenSensor(ids[i]))) g_own_gyro = ids[i];
    }
    SDL_free(ids);
    g_own_sensors = accel && gyro;
    logf("input: this handheld's own sensors: %s", g_own_sensors ? "in use" : accel ? "no gyroscope" : gyro ? "no accelerometer" : "none found");
    if (g_own_sensors) return;
    if (accel) SDL_CloseSensor(accel);
    if (gyro) SDL_CloseSensor(gyro);
}

void open_pad(SDL_JoystickID id) {
    std::lock_guard lk(g_mtx);
    for (auto& p : g_pads) if (p.id == id) return;
    SDL_Gamepad* gp = SDL_OpenGamepad(id);
    if (!gp) { logf("input: cannot open gamepad %u: %s", (unsigned)id, SDL_GetError()); return; }
    const char* n = SDL_GetGamepadName(gp);
    std::string name = n ? n : "Controller";
    SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_GYRO, true);
    SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_ACCEL, true);
    const SDL_GamepadType type = SDL_GetGamepadType(gp);
    g_pads.push_back({id, gp, name, pad_family(gp, name), type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4});
    if (g_pads.size() == 1) g_pads[0].show();
    logf("input: controller connected: %s (%s)", name.c_str(),
         SDL_GetGamepadTypeForID(id) == SDL_GAMEPAD_TYPE_XBOX360 ? "XInput / virtual Xbox 360" : "native");
    overlay_notify("Controller connected: " + name, 3000);
}

void close_pad(SDL_JoystickID id) {
    std::lock_guard lk(g_mtx);
    for (auto it = g_pads.begin(); it != g_pads.end(); ++it)
        if (it->id == id) {
            logf("input: controller disconnected: %s", it->name.c_str());
            overlay_notify("Controller disconnected: " + it->name, 3000);
            SDL_CloseGamepad(it->pad);
            g_pads.erase(it);
            return;
        }
}

void push_ui(UiEvent e) {
    std::lock_guard lk(g_ui_mtx);
    if (g_ui_events.size() < 512) g_ui_events.push_back(e);
}

void cursor_update() {
    if (!g_window) return;
    const bool hide = keymouse_pointing() && g_ui_input_source == 1 && !overlay_menu_open();
    if (hide == SDL_CursorVisible()) { if (hide) SDL_HideCursor(); else SDL_ShowCursor(); }
}

int* binding(int button, int slot, bool pad) {
    Settings& s = settings();
    if (button < PB_COUNT) return pad ? &(slot ? s.pad2 : s.pad)[button] : &s.keys[button][slot];
    if (button < (int)PB_COUNT + MK_COUNT) return slot ? nullptr : &(pad ? s.stick_pads : s.stick_keys)[button - PB_COUNT];
    return &(pad ? s.act_pads : s.act_keys)[button - PB_COUNT - MK_COUNT][slot];
}

bool trades_places(int button) {
    const int k = button - PB_COUNT;
    return k < 0 || (k < MK_COUNT && (k < MK_WALK || k == MK_CONSOLE));
}

void finish_capture(int code) {
    const bool pad = g_capture == CaptureKind::Pad;
    int* at = g_capture == CaptureKind::None ? nullptr : binding(g_capture_button, g_capture_slot, pad);
    g_capture = CaptureKind::None;
    if (!at) return;
    if (!g_capture_slot && code != kUnbound && trades_places(g_capture_button))
        for (int b = 0; b < (int)PB_COUNT + MK_COUNT; b++)
            if (b != g_capture_button && trades_places(b) && *binding(b, 0, pad) == code) *binding(b, 0, pad) = *at;
    *at = code;
    actions_custom();
    settings_changed();
}
}

void input_init(SDL_Window* window) {
    if (platform_handheld()) open_own_sensors();
    g_window = window;
    keymouse_open(window);
    const Settings& s = settings();
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, s.background_input ? "1" : "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH_HOME_LED, "0");
    std::vector<fs::path> dbs;
    if (const char* base = SDL_GetBasePath()) dbs.push_back(u8p(base) / "gamecontrollerdb.txt");
    dbs.push_back(g_cfg.user_root / "gamecontrollerdb.txt");
    std::error_code ec;
    for (auto& db : dbs)
        if (fs::exists(db, ec)) {
            int n = SDL_AddGamepadMappingsFromFile(u8s(db).c_str());
            logf("input: %d controller mappings from %s", n, u8s(db).c_str());
        }
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count; i++) open_pad(ids[i]);
    SDL_free(ids);
    SDL_JoystickID* js = SDL_GetJoysticks(&count);
    for (int i = 0; i < count; i++)
        if (!SDL_IsGamepad(js[i])) {
            const char* n = SDL_GetJoystickNameForID(js[i]);
            logf("input: joystick \"%s\" has no controller mapping; add one to gamecontrollerdb.txt", n ? n : "?");
        }
    SDL_free(js);
}

void input_apply_settings() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, settings().background_input ? "1" : "0");
}

void input_handle_event(const SDL_Event& e) {
    const bool menu = overlay_menu_open();
    if (g_capture != CaptureKind::Key) keymouse_event(e, menu);
    switch (e.type) {
        case SDL_EVENT_GAMEPAD_ADDED: open_pad(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_REMOVED: close_pad(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE: {
            static SDL_JoystickID source = 0;
            static Clock::time_point last{};
            const auto now = Clock::now();
            if (source != e.gsensor.which && now - last < std::chrono::milliseconds(500)) break;
            source = e.gsensor.which;
            last = now;
            if (g_motion_sensor) g_motion_sensor(e.gsensor.sensor_timestamp, e.gsensor.sensor, e.gsensor.data);
            break;
        }
        case SDL_EVENT_SENSOR_UPDATE:
            if (g_motion_sensor && g_own_sensors && !pad_has_gyro() && (e.sensor.which == g_own_accel || e.sensor.which == g_own_gyro))
                g_motion_sensor(e.sensor.sensor_timestamp ? e.sensor.sensor_timestamp : e.sensor.timestamp,
                                e.sensor.which == g_own_gyro ? SDL_SENSOR_GYRO : SDL_SENSOR_ACCEL, e.sensor.data);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            g_focused = true;
            keymouse_focus(true);
            push_ui({UiEvent::Focus, true});
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (getenv("SHEIKAH_HIDDEN")) break;
            g_focused = false;
            keymouse_focus(false);
            push_ui({UiEvent::Focus, false});
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (menu) {
                const float density = SDL_GetWindowPixelDensity(g_window);
                UiEvent u{UiEvent::MousePos};
                u.x = e.motion.x * density;
                u.y = e.motion.y * density;
                push_ui(u);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (g_capture == CaptureKind::Key && down &&
                Clock::now() - g_capture_start > std::chrono::milliseconds(250)) {
                finish_capture(kMouseBase + e.button.button);
                break;
            }
            if (down) g_ui_input_source = 0;
            if (menu || !down) {
                UiEvent u{UiEvent::MouseButton, down};
                u.key = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : 2;
                push_ui(u);
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (g_capture == CaptureKind::Key && e.wheel.y) {
                finish_capture(e.wheel.y > 0 ? kWheelUp : kWheelDown);
                break;
            }
            if (menu) {
                UiEvent u{UiEvent::MouseWheel};
                u.x = e.wheel.x; u.y = e.wheel.y;
                push_ui(u);
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (menu) {
                UiEvent u{UiEvent::Text};
                strncpy(u.text, e.text.text, sizeof u.text - 1);
                push_ui(u);
            }
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            bool down = e.type == SDL_EVENT_KEY_DOWN;
            if (g_capture == CaptureKind::Key && down) {
                if (e.key.scancode == SDL_SCANCODE_ESCAPE) g_capture = CaptureKind::None;
                else finish_capture(e.key.scancode == SDL_SCANCODE_DELETE ? kUnbound : (int)e.key.scancode);
                break;
            }
            if (down && !menu && play_photo_key(e.key.scancode)) {
                if (!e.key.repeat) {
                    std::lock_guard lk(g_state_mtx);
                    g_free.pressed.push_back(e.key.scancode);
                }
                break;
            }
            if (down && !e.key.repeat && (int)e.key.scancode == settings().stick_keys[MK_CONSOLE] && settings().console) overlay_toggle_console();
            if (down && !e.key.repeat) {
                switch (e.key.key) {
                    case SDLK_ESCAPE: if (!menu) prepare_skip(); break;
                    case SDLK_F1: overlay_toggle_menu(); break;
                    case SDLK_HOME: play_photo_toggle(); break;
                    case SDLK_F2: keymouse_release_toggle(); break;
                    case SDLK_F11: platform_toggle_fullscreen(); break;
                    case SDLK_F10: {
                        Settings& ms = settings();
                        if (!ms.show_fps) { ms.show_fps = true; ms.perf_full = false; }
                        else if (!ms.perf_full) ms.perf_full = true;
                        else { ms.show_fps = false; ms.perf_full = false; }
                        settings_changed();
                        break;
                    }
                    case SDLK_F5: {
                        const bool hold = !g_hold_30fps;
                        g_hold_30fps = hold;
                        overlay_notify(hold ? "Frame rate held at 30 FPS (F5 to release)" : "Frame rate cap restored", 2500);
                        break;
                    }
                    case SDLK_F12: {
                        std::error_code ec;
                        fs::path dir = g_cfg.user_root / "screenshots";
                        fs::create_directories(dir, ec);
                        char name[64];
                        time_t t = time(nullptr);
                        strftime(name, sizeof name, "shot_%Y%m%d_%H%M%S.png", localtime(&t));
                        const std::string file = u8s(dir / name);
                        bool ok = true;
#ifdef SHEIKAH_LATTE
                        if (g_cfg.latte && !start_screen_open()) latte_grab(file);
                        else
#endif
                            ok = platform_screenshot(file.c_str());
                        overlay_notify(ok ? std::string("Screenshot saved: ") + name : "Screenshot failed", 2500);
                        break;
                    }
                    default: break;
                }
            }
            if (down) g_ui_input_source = 0;
            if (menu || !down) {
                UiEvent u{UiEvent::Key, down};
                u.key = e.key.scancode;
                push_ui(u);
            }
            break;
        }
        default: break;
    }
}

void input_update() {
    const Settings& s = settings();
    const bool menu = overlay_menu_open();
    cursor_update();
    const bool* kb = SDL_GetKeyboardState(nullptr);
    PadState p;

    uint32_t pad_hold = 0, stick_hold = 0;
    uint64_t acts = 0;
    float plx = 0, ply = 0, prx = 0, pry = 0;
    bool guide = false;
    {
        std::lock_guard lk(g_mtx);
        bool any_pad_input = g_focused || s.background_input;
        for (size_t i = 0; i < g_pads.size() && any_pad_input; i++) {
            SDL_Gamepad* gp = g_pads[i].pad;
            for (int b = 0; b < PB_COUNT; b++) {
                if (pad_input_down(gp, s.pad[b]) || pad_input_down(gp, s.pad2[b])) pad_hold |= pad_button_bit(b);
            }
            uint64_t now_acts = 0;
            for (int id = 0; id < kActions; id++)
                for (int slot = 0, code; slot < 2; slot++)
                    if (action_held_by_pad(id, slot, code) && pad_input_down(gp, code)) now_acts |= 1ull << id;
            for (int k = MK_WALK; k < MK_COUNT; k++)
                if (pad_input_down(gp, s.stick_pads[k])) stick_hold |= 1u << k;
            if (now_acts) g_pads[i].show();
            acts |= now_acts;
            guide |= SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_GUIDE);
            float lx = axis_value(gp, SDL_GAMEPAD_AXIS_LEFTX), ly = -axis_value(gp, SDL_GAMEPAD_AXIS_LEFTY);
            float rx = axis_value(gp, SDL_GAMEPAD_AXIS_RIGHTX), ry = -axis_value(gp, SDL_GAMEPAD_AXIS_RIGHTY);
            apply_deadzone(lx, ly, s.deadzone_left / 100.0f);
            apply_deadzone(rx, ry, s.deadzone_right / 100.0f);
            for (int turn = 0; turn < s.stick_rotation; turn++) { const float x = rx; rx = ry; ry = -x; }
            if (lx * lx + ly * ly > plx * plx + ply * ply) { plx = lx; ply = ly; }
            if (rx * rx + ry * ry > prx * prx + pry * pry) { prx = rx; pry = ry; }
        }
    }

    {
        static bool guide_prev = false;
        if (guide && !guide_prev && s.guide_menu) overlay_toggle_menu();
        guide_prev = guide;
        if (prepare_is_active() && !menu && (pad_hold & pad_button_bit(PB_B))) prepare_skip();
        bool combo = (pad_hold & 0x000C) == 0x000C;
        if (combo) {
            if (g_combo_start == Clock::time_point{}) g_combo_start = Clock::now();
            if (!g_combo_fired && Clock::now() - g_combo_start > std::chrono::milliseconds(600)) {
                g_combo_fired = true;
                overlay_toggle_menu();
            }
        } else {
            g_combo_start = {};
            g_combo_fired = false;
        }
    }

    if (g_capture == CaptureKind::Pad && Clock::now() - g_capture_start > std::chrono::milliseconds(300)) {
        std::lock_guard lk(g_mtx);
        for (auto& pd : g_pads) {
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
                if (b != SDL_GAMEPAD_BUTTON_GUIDE && SDL_GetGamepadButton(pd.pad, (SDL_GamepadButton)b)) {
                    finish_capture(b);
                    break;
                }
            for (auto ax : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER})
                if (g_capture == CaptureKind::Pad && axis_value(pd.pad, ax) > 0.6f) finish_capture(kAxisBase + ax);
        }
        if (Clock::now() - g_capture_start > std::chrono::seconds(6)) g_capture = CaptureKind::None;
    }

    const bool free_camera = play_photo_active() && !menu;
    const bool live = !menu && !g_game_menu && !free_camera && boot_loading_done();
    keymouse_update(menu, live, free_camera);
    KeyFrame keys = keymouse_frame();
    acts |= keys.actions;
    bool motion_key = false;
    {
        std::lock_guard lk(g_state_mtx);
        const bool typing = g_focused && !s.keyboard_off && !menu;
        auto held = [&](int k) { return (typing && key_held(s.stick_keys[k])) || (!menu && stick_hold & 1u << k); };
        auto pair = [&](int more, int less) { return (held(more) ? 1.f : 0.f) - (held(less) ? 1.f : 0.f); };
        const bool on = s.shrine_keys || !g_in_dungeon;
        g_gyro.pitch = on ? pair(MK_GYRO_UP, MK_GYRO_DOWN) : 0;
        g_gyro.roll = on ? pair(MK_GYRO_RIGHT, MK_GYRO_LEFT) : 0;
        g_gyro.yaw = on ? pair(MK_TURN_RIGHT, MK_TURN_LEFT) : 0;
        g_gyro.level = held(MK_LEVEL);
        g_gyro.held = held(MK_TILT) && (s.shrine_drag || !g_in_dungeon);
        keymouse_tilt(g_gyro.held);
        g_durability_key = held(MK_DURABILITY);
        motion_key = held(MK_MOTION);
        if (g_game_menu)
            if (const float turn = pair(MK_SUBTAB_NEXT, MK_SUBTAB_PREV)) keys.look_x = turn;
        if (g_tilt_device && !input_has_gyro()) {
            const float k = s.shrine_stick_speed / 100.0f;
            g_gyro.pitch += pry * k * (s.shrine_stick_invert & 1 ? -1 : 1);
            g_gyro.roll += prx * k * (s.shrine_stick_invert & 2 ? -1 : 1);
        }
    }
    static bool motion_was = false;
    if (motion_key && !std::exchange(motion_was, motion_key) && play_status().in_world) {
        const bool on = !game_option(kMotionAim);
        game_option_set(kMotionAim, on);
        overlay_notify(std::string(tr("Motion Aiming")) + ": " + tr(on ? "On" : "Off"), 2000);
    }
    motion_was = motion_key;
    if (free_camera) {
        auto one = [&](SDL_Scancode more, SDL_Scancode less) { return g_focused ? (kb[more] ? 1.f : 0.f) - (kb[less] ? 1.f : 0.f) : 0.f; };
        std::lock_guard lk(g_state_mtx);
        g_free.forward = one(SDL_SCANCODE_W, SDL_SCANCODE_S);
        g_free.side = one(SDL_SCANCODE_D, SDL_SCANCODE_A);
        g_free.up = one(SDL_SCANCODE_E, SDL_SCANCODE_Q);
        g_free.fast = g_focused && (kb[SDL_SCANCODE_LSHIFT] || kb[SDL_SCANCODE_RSHIFT]);
        g_free.slow = g_focused && (kb[SDL_SCANCODE_LCTRL] || kb[SDL_SCANCODE_RCTRL]);
        keys = {};
    }
    actions_custom();
    if (stick_hold & 1u << MK_WALK) { plx *= 0.45f; ply *= 0.45f; }
    if (s.dpad_move && !menu && !g_game_menu && !play_photo_active() && plx * plx + ply * ply < 0.06f) {
        const uint32_t d = pad_hold;
        const float x = ((d & pad_button_bit(PB_RIGHT)) ? 1.f : 0.f) - ((d & pad_button_bit(PB_LEFT)) ? 1.f : 0.f);
        const float y = ((d & pad_button_bit(PB_UP)) ? 1.f : 0.f) - ((d & pad_button_bit(PB_DOWN)) ? 1.f : 0.f);
        if (x || y) { plx = x * (y ? 0.707f : 1.f); ply = y * (x ? 0.707f : 1.f); }
    }
    if (s.stick_debounce && g_game_menu) {
        static float side = 0;
        static Clock::time_point since{};
        const auto now = Clock::now();
        if (std::fabs(prx) > 0.5f && (side == 0 || prx * side > 0)) { side = prx > 0 ? 1.f : -1.f; since = now; }
        else if (now - since > std::chrono::milliseconds(150)) side = 0;
        else if (prx * side < 0) prx = 0;
    }
    if (g_window && (menu && g_ui_wants_text) != SDL_TextInputActive(g_window)) {
        if (menu && g_ui_wants_text) SDL_StartTextInput(g_window);
        else SDL_StopTextInput(g_window);
    }
    if (pad_hold || stick_hold || plx * plx + ply * ply > 0.36f) g_ui_input_source = 1;

    if (menu) {
        uint32_t ui = pad_hold;
        if (ply > 0.6f) ui |= pad_button_bit(PB_UP);
        if (ply < -0.6f) ui |= pad_button_bit(PB_DOWN);
        if (plx < -0.6f) ui |= pad_button_bit(PB_LEFT);
        if (plx > 0.6f) ui |= pad_button_bit(PB_RIGHT);
        for (int b = 0; b < PB_COUNT; b++) {
            uint32_t bit = pad_button_bit(b);
            if ((ui ^ g_prev_ui_pad) & bit) {
                UiEvent u{UiEvent::Key, (ui & bit) != 0};
                u.key = -1 - b;
                push_ui(u);
            }
        }
        g_prev_ui_pad = ui;
        g_suppress = true;
    } else if (g_prev_ui_pad) {
        for (int b = 0; b < PB_COUNT; b++)
            if (g_prev_ui_pad & pad_button_bit(b)) {
                UiEvent u{UiEvent::Key, false};
                u.key = -1 - b;
                push_ui(u);
            }
        g_prev_ui_pad = 0;
    }

    p.hold = pad_hold | keys.buttons;
    {
        static uint64_t before = 0, latched = 0;
        const uint64_t sprint = 1ull << ACT_SPRINT, guard = 1ull << ACT_GUARD | 1ull << ACT_LOCK_ON;
        const uint64_t can = (s.toggle_zl ? guard : 0) | (s.toggle_zr ? 1ull << ACT_BOW : 0) | (s.toggle_run ? sprint : 0);
        if (acts & 1ull << ACT_GUARD) acts |= guard;
        const uint64_t pressed = acts & ~before;
        before = acts;
        latched = live ? (latched ^ (pressed & can)) & can : 0;
        if (std::fabs(plx + keys.move_x) + std::fabs(ply + keys.move_y) < 0.1f) latched &= ~sprint;
        if (live) acts = (acts & ~can) | latched | (pressed & can & sprint);
    }
    {
        static uint32_t stale = 0;
        static bool was_live = false;
        if (live) {
            const uint32_t made = actions_buttons(p.hold, acts);
            stale = was_live ? stale & made : made & ~p.hold;
            p.hold = made & ~stale;
            p.acts = acts;
        }
        was_live = live;
        g_play_live = live && g_focused;
    }
    if (p.hold & pad_button_bit(PB_ZL) && !menu && !g_game_menu) {
        static Clock::time_point since[2];
        int n = 0;
        for (auto [b, how, id] : {std::tuple{PB_L3, s.guard_crouch, ACT_CROUCH}, std::tuple{PB_R3, s.guard_scope, ACT_SCOPE}}) {
            Clock::time_point& t = since[n++];
            if (!(p.hold & pad_button_bit(b)) && !(p.acts & 1ull << id)) { t = {}; continue; }
            if (t == Clock::time_point{}) t = Clock::now();
            if (how == 1 || (how == 2 && Clock::now() - t < std::chrono::milliseconds(300))) { p.hold &= ~pad_button_bit(b); p.acts &= ~(1ull << id); }
        }
    }
    {
        static bool fired = false;
        const uint32_t both = pad_button_bit(PB_L3) | pad_button_bit(PB_R3);
        const bool now = s.freecam_sticks && !menu && (pad_hold & both) == both;
        if (now && !fired) play_photo_toggle();
        fired = now;
        if (now) { p.hold &= ~both; p.acts &= ~(1ull << ACT_CROUCH | 1ull << ACT_SCOPE); }
    }
    p.lx = std::clamp(plx + keys.move_x, -1.f, 1.f);
    p.ly = std::clamp(ply + keys.move_y, -1.f, 1.f);
    p.rx = std::clamp(prx + keys.look_x, -1.f, 1.f);
    p.ry = std::clamp(pry + keys.look_y, -1.f, 1.f);
    keymouse_bow(p, live);

    if (g_suppress) {
        if (menu || p.hold || p.acts) p = PadState{};
        else g_suppress = false;
    }

    std::lock_guard lk(g_state_mtx);
    g_state = p;
}

PadState platform_pad() {
    std::lock_guard lk(g_state_mtx);
    PadState p = g_state;
    g_motion_aiming = p.hold & pad_button_bit(PB_ZR);
    keymouse_read();
    auto emu = [&](float x, float y, uint32_t l, uint32_t r, uint32_t u, uint32_t d) {
        if (x < -0.5f) p.hold |= l;
        if (x > 0.5f) p.hold |= r;
        if (y > 0.5f) p.hold |= u;
        if (y < -0.5f) p.hold |= d;
    };
    emu(p.lx, p.ly, 0x40000000, 0x20000000, 0x10000000, 0x08000000);
    emu(p.rx, p.ry, 0x04000000, 0x02000000, 0x01000000, 0x00800000);
    return p;
}

void input_rumble(float strength, uint32_t ms) {
    const Settings& s = settings();
    if (!s.rumble) return;
    float v = std::clamp(strength * s.rumble_strength / 100.0f, 0.0f, 1.0f);
    uint16_t lo = (uint16_t)(v * 0xFFFF), hi = (uint16_t)(v * 0xC000);
    std::lock_guard lk(g_mtx);
    for (auto& p : g_pads) SDL_RumbleGamepad(p.pad, lo, hi, ms);
}

FreeInput input_free() {
    std::lock_guard lk(g_state_mtx);
    FreeInput r = g_free;
    const FreeInput mouse = input_free_mouse();
    r.mouse_x = mouse.mouse_x;
    r.mouse_y = mouse.mouse_y;
    g_free.pressed.clear();
    return r;
}

GyroInput input_gyro() {
    std::lock_guard lk(g_state_mtx);
    GyroInput r = g_gyro;
    input_tilt_mouse(r.mouse_x, r.mouse_y);
    return r;
}

bool input_has_gyro() { return pad_has_gyro() || g_own_sensors; }

void input_begin_capture(CaptureKind kind, int button, int slot) {
    g_capture_button = std::clamp(button, 0, (int)PB_COUNT + MK_COUNT + kActions - 1);
    g_capture_slot = std::clamp(slot, 0, 1);
    g_capture_start = Clock::now();
    g_capture = kind;
}
CaptureKind input_capture_pending() { return g_capture; }
bool input_durability_pressed() { return g_durability_key; }


std::string console_run(const std::string& line);
void sheikah_effects_test(const std::string& list);
void ui_script_tick(double t) {
    struct Step { double at; std::string op, arg; };
    static std::vector<Step> steps = [] {
        std::vector<Step> r;
        const char* e = getenv("SHEIKAH_UI");
        std::string s = e ? e : "";
        for (size_t p = 0; p < s.size();) {
            size_t q = std::min(s.find(';', p), s.size());
            const std::string item = s.substr(p, q - p);
            p = q + 1;
            const size_t c = item.find(':'), sp = item.find(' ', c);
            if (c == std::string::npos) continue;
            r.push_back({atof(item.c_str()), item.substr(c + 1, sp == std::string::npos ? sp : sp - c - 1),
                         sp == std::string::npos ? "" : item.substr(sp + 1)});
        }
        return r;
    }();
    static std::vector<std::pair<double, UiEvent>> later;
    static std::vector<std::array<double, 3>> glide;
    for (size_t i = 0; i < glide.size();) {
        if (t < glide[i][0]) { i++; continue; }
        keymouse_push((float)glide[i][1], (float)glide[i][2]);
        glide.erase(glide.begin() + i);
    }
    for (size_t i = 0; i < later.size();) {
        if (t < later[i].first) { i++; continue; }
        push_ui(later[i].second);
        later.erase(later.begin() + i);
    }
    while (!steps.empty() && t >= steps.front().at) {
        const Step st = steps.front();
        steps.erase(steps.begin());
        float x = 0, y = 0;
        if (st.op == "key" || st.op == "pad") {
            UiEvent u{UiEvent::Key, true};
            g_ui_input_source = st.op == "pad";
            if (st.op == "key") u.key = SDL_GetScancodeFromName(st.arg.c_str());
            if (st.op == "key" && play_photo_key(u.key)) {
                std::lock_guard lk(g_state_mtx);
                g_free.pressed.push_back(u.key);
                continue;
            }
            else
                for (int b = 0; b < PB_COUNT; b++)
                    if (st.arg == pad_button_name(b)) u.key = -1 - b;
            push_ui(u);
            u.down = false;
            later.emplace_back(t + 0.06, u);
        } else if (st.op == "press") {
            SDL_Event e{};
            e.type = SDL_EVENT_KEY_DOWN;
            e.key.scancode = SDL_GetScancodeFromName(st.arg.c_str());
            e.key.key = SDL_GetKeyFromScancode(e.key.scancode, SDL_KMOD_NONE, false);
            SDL_PushEvent(&e);
        } else if (st.op == "drop") {
            SDL_Event e{};
            e.type = SDL_EVENT_DROP_FILE;
            e.drop.data = SDL_strdup(st.arg.c_str());
            SDL_PushEvent(&e);
        } else if (st.op == "hold") {
            const size_t c = st.arg.rfind(' ');
            const std::string name = st.arg.substr(0, c);
            const int code = name == "Mouse" ? kMouseBase + SDL_BUTTON_LEFT : name == "Mouse2" ? kMouseBase + SDL_BUTTON_RIGHT : name == "WheelUp" ? kWheelUp : name == "WheelDown" ? kWheelDown : (int)SDL_GetScancodeFromName(name.c_str());
            keymouse_script(code, (float)atof(st.arg.c_str() + c + 1));
            g_ui_input_source = 0;
        } else if (st.op == "text") {
            for (char ch : st.arg) {
                UiEvent u{UiEvent::Text};
                u.text[0] = ch;
                push_ui(u);
            }
        } else if ((st.op == "move" || st.op == "click") && sscanf(st.arg.c_str(), "%f %f", &x, &y) == 2) {
            if (keymouse_pointing()) {
                keymouse_push(x, y);
                SDL_Event m{};
                m.button.button = SDL_BUTTON_LEFT;
                m.button.x = x, m.button.y = y;
                for (auto type : {SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP}) {
                    m.type = type;
                    if (st.op == "click") keymouse_event(m, false);
                }
                logf("ui script: pointer %s %.0f %.0f", st.op.c_str(), x, y);
                continue;
            }
            UiEvent u{UiEvent::MousePos};
            u.x = x, u.y = y;
            push_ui(u);
            g_ui_input_source = 0;
            if (st.op == "click") {
                UiEvent b{UiEvent::MouseButton, true};
                later.emplace_back(t + 0.05, b);
                b.down = false;
                later.emplace_back(t + 0.12, b);
            }
        } else if (st.op == "wheel") {
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_WHEEL;
            e.wheel.y = (float)atof(st.arg.c_str());
            keymouse_event(e, false);
        } else if (int steps = 1; st.op == "mouse" && sscanf(st.arg.c_str(), "%f %f %d", &x, &y, &steps) >= 2) {
            for (int i = 0; i < std::min(steps, 400); i++) glide.push_back({t + i * 0.016, x / steps, y / steps});
        } else if (st.op == "menu") {
            overlay_toggle_menu();
        } else if (st.op == "console") {
            overlay_toggle_console();
        } else if (st.op == "photo") {
            play_photo_toggle();
        } else if (float x, y, z; st.op == "travel" && sscanf(st.arg.c_str(), "%f,%f,%f", &x, &y, &z) == 3) {
            play_travel({"the spot", x, y, z});
        } else if (st.op == "travel") {
            if (const WorldData* w = world_data())
                for (auto& pl : w->places)
                    if (pl.name == st.arg) { play_travel({pl.name, pl.x, pl.y, pl.z, pl.from_air}); break; }
        } else if (st.op == "benchmark") {
            benchmark_start(atoi(st.arg.c_str()));
        } else if (BenchView v; st.op == "view") {
            v.on = sscanf(st.arg.c_str(), "%f,%f,%f,%f,%f", &v.x, &v.y, &v.z, &v.yaw, &v.pitch) == 5;
            play_bench_view(v);
        } else if (st.op == "fault") {
            recover_test(st.arg);
        } else if (st.op == "skip") {
            sheikah_effects_test(st.arg);
        } else if (st.op == "run") {
            logf("ui script: %s", console_run(st.arg).c_str());
        } else if (st.op == "shot") {
            platform_screenshot((st.arg + ".png").c_str());
        }
#ifdef SHEIKAH_LATTE
        else if (st.op == "grab") latte_grab(st.arg + ".png");
#endif
        logf("ui script: %s %s", st.op.c_str(), st.arg.c_str());
    }
}
void ui_take_events(std::vector<UiEvent>& out) {
    out.clear();
    std::lock_guard lk(g_ui_mtx);
    out.swap(g_ui_events);
}
