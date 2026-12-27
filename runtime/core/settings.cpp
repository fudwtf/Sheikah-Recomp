#include "runtime.h"
#include "menu/ui.h"
#include "os/os.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <mutex>
#include <sstream>
#include <utility>

std::atomic<bool> g_settings_dirty{false};

std::string menu_preset_name(const Settings& s);
void menu_preset_named(Settings& s, const std::string& name);

namespace {
Settings g_settings;
std::mutex g_save_mtx;

struct ButtonInfo { const char* name; uint32_t bit; };
constexpr ButtonInfo kButtons[PB_COUNT] = {
    {"A", 0x8000}, {"B", 0x4000}, {"X", 0x2000}, {"Y", 0x1000}, {"L", 0x0020}, {"R", 0x0010},
    {"ZL", 0x0080}, {"ZR", 0x0040}, {"Plus", 0x0008}, {"Minus", 0x0004}, {"Up", 0x0200},
    {"Down", 0x0100}, {"Left", 0x0800}, {"Right", 0x0400}, {"L3", 0x00040000}, {"R3", 0x00020000},
};
const char* kStickKeyNames[MK_COUNT] = {"move_up", "move_down", "move_left", "move_right", "camera_up", "camera_down",
                                        "camera_left", "camera_right", "walk", "tilt", "gyro_up", "gyro_down", "gyro_left",
                                        "gyro_right", "turn_left", "turn_right", "level", "subtab_prev", "subtab_next", "console", "durability", "item_prev", "item_next"};
const char* kHudKeys[HUD_COUNT] = {"hearts", "stamina", "abilities", "minimap", "sensors", "enemy_bars", "awareness", "prompts",
                                   "master_mode"};

bool g_by_letter = false;

int parse_int(const std::string& v, int def) {
    try { return std::stoi(v); } catch (...) { return def; }
}
float parse_float(const std::string& v, float def) {
    try { return std::stof(v); } catch (...) { return def; }
}
bool parse_bool(const std::string& v) { return v == "1" || v == "true" || v == "yes" || v == "on"; }

struct IntKey { const char* key; int Settings::* at; int lo, hi; };
const IntKey kInts[] = {
    {"fullscreen_mode", &Settings::fullscreen_mode, 0, 2},
    {"monitor", &Settings::monitor, 0, 16},
    {"gfx.frame_rate", &Settings::fps_limit, -1, 1000},
    {"gfx.scale", &Settings::render_scale, 50, 200},
    {"gfx.shadow_size", &Settings::shadow_res, 0, 4},
    {"gfx.anisotropy", &Settings::anisotropy, 0, 4},
    {"gfx.texture_sharpness", &Settings::tex_sharpness, 0, 3},
    {"gfx.haze", &Settings::haze, 75, 150},
    {"gfx.aa", &Settings::anti_aliasing, 0, 3},
    {"gfx.grass_distance", &Settings::grass_distance, 0, 5},
    {"gfx.upscaler", &Settings::upscaler, 0, 4},
    {"gfx.upscale_quality", &Settings::upscale_quality, 0, 6},
    {"gfx.dlss_model", &Settings::dlss_model, 0, 4},
    {"gfx.frame_gen", &Settings::frame_gen, 0, 2},
    {"gfx.frame_gen_times", &Settings::frame_gen_times, 2, 4},
    {"gfx.frame_gen_base", &Settings::fg_base_fps, 0, 120},
    {"gfx.rt_samples", &Settings::rt_samples, 0, 3},
    {"gfx.rt_distance", &Settings::rt_distance, 0, 2},
    {"gfx.rt_resolution", &Settings::rt_resolution, 0, 1},
    {"gfx.sharpening", &Settings::sharpening, 0, 100},
    {"gfx.fov", &Settings::fov, 70, 150},
    {"gfx.bloom", &Settings::bloom, 0, 200},
    {"gfx.reflex", &Settings::reflex, 0, 2},
    {"gfx.color_vision", &Settings::color_vision, 0, 3},
    {"gfx.color_vision_strength", &Settings::color_vision_strength, 10, 100},
    {"gfx.exposure", &Settings::color_exposure, -20, 20},
    {"gfx.contrast", &Settings::color_contrast, -50, 50},
    {"gfx.saturation", &Settings::color_saturation, -100, 100},
    {"gfx.temperature", &Settings::color_temperature, -100, 100},
    {"gfx.tint", &Settings::color_tint, -100, 100},
    {"gfx.lut_strength", &Settings::color_lut_strength, 0, 100},
    {"hdr.mode", &Settings::hdr, 0, 2},
    {"hdr.tonemapper", &Settings::hdr_tonemapper, 0, 1},
    {"hdr.peak", &Settings::hdr_peak, 80, 10000},
    {"hdr.game", &Settings::hdr_game, 80, 1000},
    {"hdr.ui", &Settings::hdr_ui, 80, 1000},
    {"hdr.exposure", &Settings::hdr_exposure, 50, 200},
    {"hdr.highlights", &Settings::hdr_highlights, 0, 100},
    {"hdr.shadows", &Settings::hdr_shadows, 0, 100},
    {"hdr.contrast", &Settings::hdr_contrast, 0, 100},
    {"hdr.saturation", &Settings::hdr_saturation, 0, 100},
    {"hdr.bright_colour", &Settings::hdr_highlight_saturation, 0, 100},
    {"hdr.flare", &Settings::hdr_flare, 0, 100},
    {"hdr.gamma", &Settings::hdr_gamma, 0, 2},
    {"hdr.hue", &Settings::hdr_hue, 0, 100},
    {"hdr.blowout", &Settings::hdr_blowout, 0, 100},
    {"hdr.sdr_blend", &Settings::hdr_sdr_blend, 0, 60},
    {"hdr.game_tint", &Settings::hdr_vanilla_saturation, 0, 100},
    {"hdr.bloom", &Settings::hdr_bloom, 0, 200},
    {"hdr.gamut", &Settings::hdr_gamut, 0, 1},
    {"vsync", &Settings::vsync, 0, 3},
    {"gfx.stars", &Settings::stars, 0, 3},
    {"menu_size", &Settings::ui_size, 80, 150},
    {"master_volume", &Settings::master_volume, 0, 200},
    {"music_volume", &Settings::music_volume, 0, 100},
    {"sensor_volume", &Settings::sensor_volume, 0, 100},
    {"audio_output", &Settings::audio_output, 0, 2},
    {"extended_memory", &Settings::more_memory, 0, 2},
    {"text_speed", &Settings::text_speed, 0, 2},
    {"start_background", &Settings::start_picture, 0, 2},
    {"text_size", &Settings::text_size, 85, 150},
    {"menu_speed", &Settings::menu_speed, 70, 300},
    {"sharper_menus", &Settings::sharper_menus, 0, 4},
    {"day_length", &Settings::day_length, 24, 96},
    {"rain_frequency", &Settings::rain_frequency, 0, 4},
    {"storm_frequency", &Settings::storm_frequency, 0, 4},
    {"rain_intensity", &Settings::rain_intensity, 0, 2},
    {"hud.size", &Settings::hud_size, 0, 150},
    {"rumble_level", &Settings::rumble_strength, 10, 100},
    {"deadzone_left", &Settings::deadzone_left, 0, 40},
    {"deadzone_right", &Settings::deadzone_right, 0, 40},
    {"stick_rotation", &Settings::stick_rotation, 0, 3},
    {"stick_camera_x", &Settings::stick_camera_x, 100, 600},
    {"stick_camera_y", &Settings::stick_camera_y, 100, 600},
    {"mouse_speed", &Settings::mouse_sens, 10, 1000},
    {"mouse_speed_y", &Settings::mouse_sens_y, 50, 200},
    {"mouse_speed_aim", &Settings::mouse_sens_aim, 25, 200},
    {"shrine_stick_speed", &Settings::shrine_stick_speed, 25, 400},
    {"shrine_stick_flip", &Settings::shrine_stick_invert, 0, 3},
    {"motion_speed", &Settings::motion_sens, 25, 400},
    {"motion_speed_y", &Settings::motion_sens_y, 50, 200},
    {"motion_invert", &Settings::motion_invert, 0, 3},
    {"motion_from", &Settings::motion_from, 0, 3},
    {"button_layout", &Settings::button_layout, 0, 5},
    {"button_icons", &Settings::button_icons, 0, 6},
    {"guard_crouch", &Settings::guard_crouch, 0, 2},
    {"guard_scope", &Settings::guard_scope, 0, 2},
    {"companion_port", &Settings::companion_port, 1024, 65535},
    {"cheat.weapon_wear", &Settings::durability, 0, 100000},
    {"cheat.arrow_speed", &Settings::arrow_speed, 0, 4000},
    {"cheat.master_damage", &Settings::master_damage, 0, 2},
};

struct BoolKey { const char* key; bool Settings::* at; };
const BoolKey kBools[] = {
    {"loading_screen", &Settings::loading_screen},
    {"start_first", &Settings::start_first},
    {"precompile", &Settings::precompile},
    {"handheld_setup", &Settings::handheld_setup}, {"fullscreen", &Settings::fullscreen}, {"fullscreen_size", &Settings::fullscreen_size},
    {"async_shaders", &Settings::async_shaders},
    {"show_fps", &Settings::show_fps},
    {"perf_overlay_full", &Settings::perf_full},
    {"archive_manual_saves", &Settings::retain_saves},
    {"menu_remember", &Settings::menu_remember},
    {"transparent_menu", &Settings::transparent_menu},
    {"reverb", &Settings::reverb},
    {"movie_audio", &Settings::movie_audio},
    {"mute_in_background", &Settings::mute_unfocused},
    {"console", &Settings::console},
    {"companion", &Settings::companion},
    {"auto_continue", &Settings::auto_continue},
    {"equip_sets", &Settings::equip_sets},
    {"keep_crouch", &Settings::keep_crouch},
    {"map_rate", &Settings::map_rate},
    {"menu_wrap", &Settings::menu_wrap},
    {"show_durability", &Settings::show_durability},
    {"hud.dynamic", &Settings::hud_dynamic},
    {"rumble", &Settings::rumble},
    {"freecam_sticks", &Settings::freecam_sticks},
    {"guide_menu", &Settings::guide_menu},
    {"background_input", &Settings::background_input},
    {"keyboard_off", &Settings::keyboard_off},
    {"dpad_move", &Settings::dpad_move},
    {"xbox_menu", &Settings::xbox_menu},
    {"prompts_follow", &Settings::prompts_follow},
    {"stick_debounce", &Settings::stick_debounce},
    {"stick_camera", &Settings::stick_camera},
    {"menu_mouse", &Settings::menu_mouse},
    {"mouse_look", &Settings::mouse_look},
    {"mouse_invert_y", &Settings::mouse_invert_y},
    {"mouse_bow", &Settings::mouse_bow},
    {"quick_sort", &Settings::quick_sort},
    {"quick_drop", &Settings::quick_drop},
    {"replace_chest", &Settings::replace_chest},
    {"replace_ground", &Settings::replace_ground},
    {"shrine_keys", &Settings::shrine_keys},
    {"shrine_drag", &Settings::shrine_drag},
    {"motion_lean", &Settings::motion_lean},
    {"toggle_zl", &Settings::toggle_zl},
    {"toggle_zr", &Settings::toggle_zr},
    {"toggle_run", &Settings::toggle_run},
    {"gfx.wide_view", &Settings::wide_view},
    {"gfx.cutscenes_16_9", &Settings::cutscenes_16_9},
    {"hud.edges", &Settings::hud_edges},
    {"gfx.depth_of_field", &Settings::depth_of_field},
    {"gfx.finer_ao", &Settings::finer_ao},
    {"gfx.mirror", &Settings::mirror},
    {"gfx.rt", &Settings::rt},
    {"gfx.rt_shadows", &Settings::rt_shadows},
    {"gfx.rt_reflections", &Settings::rt_reflections},
    {"gfx.rt_opaque", &Settings::rt_opaque},
    {"gfx.rt_indirect", &Settings::rt_indirect},
    {"gfx.rt_offscreen", &Settings::rt_offscreen},
    {"gfx.ao", &Settings::ambient_occlusion},
    {"gfx.grass_on", &Settings::grass_on},
    {"gfx.ground_cover", &Settings::ground_cover},
    {"gfx.lens_flare", &Settings::lens_flare},
    {"gfx.light_shafts", &Settings::light_shafts},
    {"gfx.local_lights", &Settings::local_lights},
    {"gfx.tone_mapper", &Settings::tone_mapper},
    {"gfx.map_blur", &Settings::map_blur},
    {"cheat.enemy_health", &Settings::enemy_health},
    {"cheat.link_health", &Settings::link_health},
    {"korok_sensor", &Settings::korok_sensor},
    {"archive_on_load_screen", &Settings::native_save_history},
    {"save_backups", &Settings::save_backups},
    {"cheat.health", &Settings::infinite_hearts},
    {"cheat.stamina", &Settings::infinite_stamina},
    {"cheat.arrows", &Settings::infinite_arrows},
    {"cheat.amiibo", &Settings::infinite_amiibo},
    {"cheat.lightning", &Settings::infinite_urbosa},
    {"cheat.wind", &Settings::infinite_revali},
    {"cheat.fire", &Settings::infinite_daruk},
    {"cheat.water", &Settings::infinite_mipha},
    {"cheat.motorcycle", &Settings::infinite_motorcycle},
    {"cheat.motorcycle_everywhere", &Settings::motorcycle_everywhere},
    {"opt.stamps", &Settings::more_stamps},
    {"cheat.master_no_one_hit", &Settings::master_no_one_hit},
    {"cheat.master_no_stun_lock", &Settings::master_no_stun_lock},
    {"cheat.master_regen", &Settings::master_regen},
    {"cheat.master_random_fire", &Settings::master_random_fire},
    {"cheat.master_short_notice", &Settings::master_short_notice},
    {"cheat.no_yiga", &Settings::no_yiga},
    {"cheat.no_skeletons", &Settings::no_skeletons},
    {"cheat.no_keese", &Settings::no_keese},
    {"cheat.no_chuchus", &Settings::no_chuchus},
    {"cheat.no_octoroks", &Settings::no_octoroks},
    {"cheat.no_lizalfos", &Settings::no_lizalfos},
    {"cheat.no_animals", &Settings::no_animals},
};

bool apply_old(Settings& s, const std::string& k, const std::string& v) {
    const int n = parse_int(v, 0);
    auto pick = [n](std::initializer_list<int> l) { return l.begin()[std::clamp(n, 0, (int)l.size() - 1)]; };
    if (k == "gfx.resolution") s.legacy_res = std::clamp(n, 0, 4);
    else if (k == "gfx.render_scale") { if (s.legacy_res == 4) { s.legacy_res = -1; s.render_scale = std::clamp(n, 50, 200); } }
    else if (k == "gfx.fps_cap") s.fps_limit = pick({30, 60, 120, 0, 72, 90, 144, 165, 240, 360, -1});
    else if (k == "gfx.shadows") s.shadow_res = pick({0, 1, 2, 2});
    else if (k == "gfx.lod_bias") s.tex_sharpness = std::clamp(n - 2, 0, 3);
    else if (k == "gfx.color_grading") {
        s.color_exposure = pick({0, 0, 0, -2});
        s.color_contrast = pick({0, 15, 15, 25});
        s.color_saturation = pick({0, 0, 30, -15});
        s.color_temperature = pick({0, 0, 0, 15});
        s.color_tint = pick({0, 0, 0, -5});
    }
    else if (k == "gfx.remove_fog") s.haze = parse_bool(v) ? 75 : 100;
    else if (k == "gfx.anti_aliasing") s.anti_aliasing = pick({0, 1, 1, 2, 3});
    else if (k == "gfx.aspect_ratio") s.wide_view = n != 1;
    else if (k == "gfx.grass") s.grass_distance = pick({1, 1, 0, 4, 4, 4});
    else if (k == "gfx.ambient_occlusion") s.finer_ao = n != 0;
    else if (k == "gfx.hdr") s.hdr = parse_bool(v) ? 1 : 2;
    else if (k == "gfx.hdr_paper") s.hdr_game = s.hdr_ui = std::clamp(n, 80, 1000);
    else if (k == "gfx.hdr_peak") s.hdr_peak = std::clamp(n, 80, 10000);
    else if (k == "gfx.hdr_highlights") {}
    else if (k == "hd_memory") { if (parse_bool(v)) s.more_memory = 1; }
    else if (k == "cheat.unbreakable") { if (parse_bool(v)) s.durability = 0; }
    else if (k == "opt.wear") { if (s.durability) s.durability = pick({100, 100, 50, 50, 33, 20, 10}); }
    else if (k == "opt.no_regen") s.master_regen = !parse_bool(v);
    else if (k == "invert_y") s.mouse_invert_y = parse_bool(v);
    else if (k == "cheat.champions") s.infinite_urbosa = s.infinite_revali = s.infinite_daruk = s.infinite_mipha = parse_bool(v);
    else if (k == "ui_scale") s.ui_size = std::clamp((int)std::lround(parse_float(v, 1) * 100), 80, 150);
    else if (k == "start_picture") { if (n == 2) s.start_picture = 2; }
    else if (k == "fast_text") s.text_speed = parse_bool(v) ? 2 : 0;
    else if (k == "keyboard") s.keyboard_off = !parse_bool(v);
    else if (k == "deadzone") {
        static const int steps[] = {0, 3, 5, 8, 10, 12, 15, 20, 25, 30, 40};
        const int want = (int)std::lround(parse_float(v, 0.1f) * 100);
        for (int d : steps)
            if (std::abs(d - want) < std::abs(s.deadzone_left - want)) s.deadzone_left = d;
        s.deadzone_right = s.deadzone_left;
    }
    else if (k == "rumble_strength") s.rumble_strength = std::clamp((int)std::lround(parse_float(v, 1) * 10) * 10, 10, 100);
    else if (k == "mouse_sensitivity") {
        const int want = (int)std::lround(parse_float(v, 1) * 12) * 25;
        s.mouse_sens = want < 25 ? 10 : want > 700 ? (want > 900 ? 1000 : 800) : want >= 400 ? (want + 50) / 100 * 100 : want;
    }
    else if (k == "camera_sensitivity" || k == "opt.camera_speed") {
        const float by = k[0] == 'c' ? parse_float(v, 1) : pick({50, 75, 90, 100, 110, 125, 140, 150, 175, 200, 250, 300}) / 100.0f;
        if (by > 1.05f) {
            s.stick_camera = true;
            s.stick_camera_x = s.stick_camera_y = std::clamp((int)std::lround(by * 4) * 25, 100, 600);
        }
    }
    else if (k == "motion_source") s.motion_from = pick({3, 0, 2});
    else if (k == "face_layout") {
        g_by_letter = n != 0;
    }
    else if (k == "opt.day") s.day_length = n == 5 ? 48 : n == 6 ? 96 : 24;
    else if (k == "opt.menu_speed") s.menu_speed = pick({80, 100, 125, 150, 200, 300});
    else if (k == "opt.hud_hearts") s.hud_hide[HUD_HEARTS] = n != 0;
    else if (k == "opt.hud_stamina") s.hud_hide[HUD_STAMINA] = n != 0;
    else if (k == "opt.hud_master") s.hud_hide[HUD_MASTER] = n != 0;
    else if (k == "scaling" || k == "upscale_filter" || k == "downscale_filter" || k == "loading_fade" || k == "image_interval" ||
             k == "trigger_threshold" || k == "invert_x" || k == "gfx.full_gpu_sync" || k == "gfx.reflections" || k == "gfx.hud_mode" ||
             k == "gfx.shadow_distance" || k == "gfx.cutscene_fps" || k == "controller" || k == "pause_unfocused" || k == "opt.weather" || k == "custom_cursor" || k == "skip_travel" || k.rfind("radio.", 0) == 0 || k.rfind("cheat.", 0) == 0 || k.rfind("map.", 0) == 0) {}
    else return false;
    return true;
}

bool apply_table(Settings& s, const std::string& k, const std::string& v) {
    for (auto& e : kInts)
        if (k == e.key) { s.*e.at = std::clamp(parse_int(v, s.*e.at), e.lo, e.hi); return true; }
    for (auto& e : kBools)
        if (k == e.key) { s.*e.at = parse_bool(v); return true; }
    return apply_old(s, k, v);
}

bool is_default(const std::string& k, const std::string& v) {
    static const Settings plain;
    for (auto& e : kInts)
        if (k == e.key) return parse_int(v, plain.*e.at) == plain.*e.at;
    for (auto& e : kBools)
        if (k == e.key) return parse_bool(v) == plain.*e.at;
    return k == "gfx.draw_distance" && parse_int(v, 1) == plain.draw_distance;
}
}

const char* pad_button_name(int b) { return b >= 0 && b < PB_COUNT ? kButtons[b].name : "?"; }
uint32_t pad_button_bit(int b) { return b >= 0 && b < PB_COUNT ? kButtons[b].bit : 0; }

void Settings::reset_input_defaults() {
    auto mouse = [](int b) { return kMouseBase + b; };
    keys = {};
    for (auto& k : keys) k = {kUnbound, kUnbound};
    keys[PB_A] = {SDL_SCANCODE_E, kUnbound};
    keys[PB_B] = {SDL_SCANCODE_LSHIFT, kUnbound};
    keys[PB_X] = {SDL_SCANCODE_SPACE, kUnbound};
    keys[PB_Y] = {mouse(SDL_BUTTON_LEFT), kUnbound};
    keys[PB_L] = {SDL_SCANCODE_Q, kUnbound};
    keys[PB_R] = {SDL_SCANCODE_R, kUnbound};
    keys[PB_ZL] = {mouse(SDL_BUTTON_RIGHT), kUnbound};
    keys[PB_ZR] = {SDL_SCANCODE_F, kUnbound};
    keys[PB_PLUS] = {SDL_SCANCODE_TAB, SDL_SCANCODE_ESCAPE};
    keys[PB_MINUS] = {SDL_SCANCODE_M, kUnbound};
    keys[PB_UP] = {SDL_SCANCODE_3, SDL_SCANCODE_UP};
    keys[PB_DOWN] = {SDL_SCANCODE_4, SDL_SCANCODE_DOWN};
    keys[PB_LEFT] = {SDL_SCANCODE_2, SDL_SCANCODE_LEFT};
    keys[PB_RIGHT] = {SDL_SCANCODE_1, SDL_SCANCODE_RIGHT};
    keys[PB_L3] = {SDL_SCANCODE_LCTRL, kUnbound};
    keys[PB_R3] = {mouse(SDL_BUTTON_MIDDLE), kUnbound};
    stick_keys = {SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_I, SDL_SCANCODE_K,
                  SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_C, SDL_SCANCODE_T, SDL_SCANCODE_I, SDL_SCANCODE_K,
                  SDL_SCANCODE_J, SDL_SCANCODE_L, SDL_SCANCODE_U, SDL_SCANCODE_O, SDL_SCANCODE_P, kUnbound, kUnbound, SDL_SCANCODE_GRAVE, SDL_SCANCODE_LCTRL, kWheelUp, kWheelDown};
    stick_pads.fill(kUnbound);
    stick_pads[MK_DURABILITY] = SDL_GAMEPAD_BUTTON_LEFT_STICK;

    pad[PB_A] = SDL_GAMEPAD_BUTTON_EAST;
    pad[PB_B] = SDL_GAMEPAD_BUTTON_SOUTH;
    pad[PB_X] = SDL_GAMEPAD_BUTTON_NORTH;
    pad[PB_Y] = SDL_GAMEPAD_BUTTON_WEST;
    pad[PB_L] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
    pad[PB_R] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    pad[PB_ZL] = kAxisBase + SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
    pad[PB_ZR] = kAxisBase + SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    pad[PB_PLUS] = SDL_GAMEPAD_BUTTON_START;
    pad[PB_MINUS] = SDL_GAMEPAD_BUTTON_BACK;
    pad[PB_UP] = SDL_GAMEPAD_BUTTON_DPAD_UP;
    pad[PB_DOWN] = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    pad[PB_LEFT] = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
    pad[PB_RIGHT] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
    pad[PB_L3] = SDL_GAMEPAD_BUTTON_LEFT_STICK;
    pad[PB_R3] = SDL_GAMEPAD_BUTTON_RIGHT_STICK;

    pad2.fill(kUnbound);
    for (int id = 0; id < kActions; id++) follow_button(id);
}

void Settings::follow_button(int id) {
    const int b = action_button(id);
    act_keys[id] = keys[b];
    act_pads[id] = {pad[b], pad2[b]};
}

Settings& settings() { return g_settings; }

std::string settings_scancode_name(int code) {
    if (code == kUnbound) return "-";
    if (code >= kMouseBase) {
        switch (code - kMouseBase) {
            case SDL_BUTTON_LEFT: return "Mouse Left";
            case SDL_BUTTON_RIGHT: return "Mouse Right";
            case SDL_BUTTON_MIDDLE: return "Mouse Middle";
            case SDL_BUTTON_X1: return "Mouse 4";
            case SDL_BUTTON_X2: return "Mouse 5";
            case kWheelUp - kMouseBase: return "Wheel Up";
            case kWheelDown - kMouseBase: return "Wheel Down";
            default: return "Mouse " + std::to_string(code - kMouseBase);
        }
    }
    const char* n = SDL_GetScancodeName((SDL_Scancode)code);
    return n && *n ? n : "Key " + std::to_string(code);
}

std::string settings_pad_name(int code) {
    if (code == kUnbound) return "-";
    const int icons = g_settings.button_icons;
    if (!icons || icons == 4 || (icons == 6 && !g_pad_family)) {
        switch (code) {
            case kAxisBase + SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return "ZL";
            case kAxisBase + SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return "ZR";
            case SDL_GAMEPAD_BUTTON_EAST: return "A (right)";
            case SDL_GAMEPAD_BUTTON_SOUTH: return "B (bottom)";
            case SDL_GAMEPAD_BUTTON_NORTH: return "X (top)";
            case SDL_GAMEPAD_BUTTON_WEST: return "Y (left)";
            case SDL_GAMEPAD_BUTTON_BACK: return "- (Minus)";
            case SDL_GAMEPAD_BUTTON_START: return "+ (Plus)";
            case SDL_GAMEPAD_BUTTON_GUIDE: return "Home";
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "L";
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "R";
            case SDL_GAMEPAD_BUTTON_MISC1: return "Capture";
            default: break;
        }
    }
    if (code >= kAxisBase) {
        switch (code - kAxisBase) {
            case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return "Left Trigger";
            case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return "Right Trigger";
            default: return "Axis " + std::to_string(code - kAxisBase);
        }
    }
    switch ((SDL_GamepadButton)code) {
        case SDL_GAMEPAD_BUTTON_SOUTH: return "South (bottom)";
        case SDL_GAMEPAD_BUTTON_EAST: return "East (right)";
        case SDL_GAMEPAD_BUTTON_WEST: return "West (left)";
        case SDL_GAMEPAD_BUTTON_NORTH: return "North (top)";
        case SDL_GAMEPAD_BUTTON_BACK: return "Back / Select";
        case SDL_GAMEPAD_BUTTON_GUIDE: return "Guide / Home";
        case SDL_GAMEPAD_BUTTON_START: return "Start";
        case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "Left Stick Click";
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "Right Stick Click";
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "Left Shoulder";
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "Right Shoulder";
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-Pad Up";
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-Pad Down";
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-Pad Left";
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-Pad Right";
        case SDL_GAMEPAD_BUTTON_MISC1: return "Misc / Capture";
        case SDL_GAMEPAD_BUTTON_TOUCHPAD: return "Touchpad";
        case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return "Paddle R1";
        case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return "Paddle L1";
        case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return "Paddle R2";
        case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return "Paddle L2";
        default: return "Button " + std::to_string(code);
    }
}

void settings_apply(Settings& s, const std::string& key, const std::string& v) {
    static const std::map<std::string, std::string> former = {{"native_save_history", "archive_on_load_screen"}, {"retain_manual_saves", "archive_manual_saves"}, {"shrine_stick_invert", "shrine_stick_flip"}, {"hdr.vanilla_saturation", "hdr.game_tint"}, {"hdr.highlight_saturation", "hdr.bright_colour"}};
    const auto now = former.find(key);
    const std::string& k = now == former.end() ? key : now->second;
    if (apply_table(s, k, v)) return;
    if (k == "base") { if (g_cfg.base_dir.empty()) g_cfg.base_dir = u8p(v); }
    else if (k == "update") { if (g_cfg.update_dir.empty()) g_cfg.update_dir = u8p(v); }
    else if (k == "dlc") { if (g_cfg.dlc_dir.empty()) g_cfg.dlc_dir = u8p(v); }
    else if (k == "mod") {
        if (v.size() > 2 && v[1] == ':') s.mods.emplace_back(v.substr(2), v[0] == '1');
    }
    else if (k == "mod_choice") {
        const size_t group = v.find('|'), at = group == std::string::npos ? group : v.find('|', group + 1);
        if (at != std::string::npos) s.mod_choices[v.substr(0, at)] = v.substr(at + 1);
    }
    else if (k == "language") s.language = v.size() <= 4 ? v : "";
    else if (k == "menu_language") s.menu_language = v.size() == 2 ? v : "";
    else if (k == "voice_language") s.voice_language = v.size() == 4 ? v : "";
    else if (k == "amiibo_reader") s.amiibo_reader = v;
    else if (k == "window_w") s.window_w = std::clamp(parse_int(v, 1280), 640, 7680);
    else if (k == "window_h") s.window_h = std::clamp(parse_int(v, 720), 360, 4320);
    else if (k == "dsu_server") s.dsu_server = v;
    else if (k == "graphics_card") s.graphics_card = v;
    else if (k == "save_profile") s.save_profile = v;
    else if (k == "save_dir") s.save_dir = v;
    else if (k.rfind("hdr.look", 0) == 0 && k.size() == 9 && k[8] >= '1' && k[8] <= '3') s.hdr_look[k[8] - '1'] = v;
    else if (k.rfind("hud.hide_", 0) == 0) {
        for (int i = 0; i < HUD_COUNT; i++)
            if (k.substr(9) == kHudKeys[i]) s.hud_hide[i] = parse_bool(v);
    }
    else if (k.rfind("key.", 0) == 0 || k.rfind("pad.", 0) == 0 || k.rfind("pa2.", 0) == 0) {
        std::string b = k.substr(4);
        for (int i = 0; i < PB_COUNT; i++) {
            if (b != kButtons[i].name) continue;
            if (k[2] == '2') s.pad2[i] = parse_int(v, kUnbound);
            else if (k[0] == 'p') s.pad[i] = parse_int(v, s.pad[i]);
            else {
                auto comma = v.find(',');
                s.keys[i][0] = parse_int(v.substr(0, comma), s.keys[i][0]);
                s.keys[i][1] = comma == std::string::npos ? kUnbound : parse_int(v.substr(comma + 1), kUnbound);
            }
        }
    } else if (k == "gfx.preset") {
        if (v == "Automatic") hardware_recommend(s);
        else menu_preset_named(s, v);
    } else if (k == "gfx.draw_distance") s.draw_distance = std::clamp(parse_int(v, 1), 0, 4);
    else if (k == "gfx.contact_shadows") s.contact_shadows = parse_int(v, 0) == 1 ? 100 : std::clamp(parse_int(v, 0), 0, 100);
    else if (k == "gfx.lut") s.color_lut = v;
    else if (k.rfind("opt.", 0) == 0) {
        if (k == "opt.mm_regen") s.master_regen = parse_int(v, 1);
    } else if (k.rfind("stick.", 0) == 0 || k.rfind("stipad.", 0) == 0) {
        const bool pad = k[3] == 'p';
        for (int i = 0; i < MK_COUNT; i++)
            if (k.substr(pad ? 7 : 6) == kStickKeyNames[i]) (pad ? s.stick_pads : s.stick_keys)[i] = parse_int(v, kUnbound);
    } else if (k.rfind("act.", 0) == 0) {
        const int id = parse_int(k.substr(4), -1);
        int n[4] = {kUnbound, kUnbound, kUnbound, kUnbound};
        if (id >= 0 && id < kActions && sscanf(v.c_str(), "%d,%d,%d,%d", n, n + 1, n + 2, n + 3) == 4) {
            s.act_keys[id] = {n[0], n[1]};
            s.act_pads[id] = {n[2], n[3]};
        }
    }
}

bool g_first_setup = false;

void settings_load() {
    Settings& s = g_settings;
    s.reset_input_defaults();
    std::ifstream f(g_cfg.user_root / "settings.ini");
    std::string line;
    bool icons = false, acts = false, toned = false, picture = false, own = false;
    std::string preset, preset_saved;
    std::vector<std::pair<std::string, std::string>> chosen;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#' || line[0] == ';') continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        v.erase(v.find_last_not_of(" \r") + 1);
        if (k == "gfx.preset" || k == "gfx.preset_saved") { (k == "gfx.preset" ? preset : preset_saved) = v; continue; }
        icons |= k == "button_icons";
        acts |= k == "act_bindings";
        toned |= k == "tone_checked";
        picture |= k.rfind("gfx.", 0) == 0;
        own |= k.rfind("key.", 0) == 0;
        settings_apply(s, k, v);
        chosen.emplace_back(std::move(k), std::move(v));
    }
    const bool outside = !own && !os::launcher_data().empty();
    if (preset.empty() && !preset_saved.empty()) preset = "Automatic";
    const bool preset_picked = !preset.empty() && preset != preset_saved;
    const auto recommend = [&] {
        hardware_recommend(s);
        if (preset_picked) menu_preset_named(s, preset);
        if (!outside) return;
        const int scale = s.render_scale;
        for (auto& [k, v] : chosen)
            if (k.rfind("gfx.", 0) == 0 && !is_default(k, v)) settings_apply(s, k, v);
        if (s.render_scale < 100) s.render_scale = std::min(s.render_scale, scale);
    };
    if (std::exchange(g_by_letter, false)) {
        std::swap(s.pad[PB_A], s.pad[PB_B]);
        std::swap(s.pad[PB_X], s.pad[PB_Y]);
    }
    if (!icons && s.button_layout == 3) s.button_icons = 2;
    else if (!icons && getenv("RECOMPLAUNCHER_PAD")) s.button_icons = 6;
    if (!acts)
        for (int id = 0; id < kActions; id++) s.follow_button(id);
    if (!toned && !s.light_shafts && !s.ambient_occlusion && !s.local_lights && s.bloom == 0) s.tone_mapper = true;
    if (platform_handheld()) {
        if (!s.handheld_setup) {
            s.handheld_setup = true;
            recommend();
            s.fullscreen = true;
            s.fullscreen_size = false;
            s.fps_limit = 60;
            s.fov = 80;
            s.hud_edges = true;
            s.sharper_menus = 4;
            logf("settings: this is a PC handheld, its own settings are used the first time");
        } else if (preset_picked) settings_apply(s, "gfx.preset", preset);
        if (s.fps_limit <= 0) s.fps_limit = 60;
    } else if (!picture || outside) {
        recommend();
        g_first_setup = true;
        logf("settings: first start, %s", hardware_summary().c_str());
    } else if (preset_picked) {
        settings_apply(s, "gfx.preset", preset);
        logf("settings: the graphics preset %s was picked outside the game", preset.c_str());
    }
}

std::string settings_text() {
    const Settings& s = g_settings;
    std::ostringstream o;
    o << "# Sheikah Recomp settings (edit while the game is closed, or use the in-game menu: F1)\n";
    o << "base=" << u8s(g_cfg.base_dir) << "\n";
    o << "update=" << u8s(g_cfg.update_dir) << "\n";
    o << "dlc=" << u8s(g_cfg.dlc_dir) << "\n";
    o << "language=" << s.language << "\nmenu_language=" << s.menu_language << "\nvoice_language=" << s.voice_language << "\namiibo_reader=" << s.amiibo_reader << "\nwindow_w=" << s.window_w << "\nwindow_h=" << s.window_h
      << "\ngraphics_card=" << s.graphics_card << "\ndsu_server=" << s.dsu_server << "\nsave_profile=" << s.save_profile << "\nsave_dir=" << s.save_dir << "\n";
    for (int i = 0; i < HUD_COUNT; i++)
        if (s.hud_hide[i]) o << "hud.hide_" << kHudKeys[i] << "=1\n";
    for (int i = 0; i < 3; i++)
        if (!s.hdr_look[i].empty()) o << "hdr.look" << i + 1 << "=" << s.hdr_look[i] << "\n";
    for (int i = 0; i < PB_COUNT; i++)
        o << "key." << kButtons[i].name << "=" << s.keys[i][0] << "," << s.keys[i][1] << "\n";
    for (int i = 0; i < PB_COUNT; i++) o << "pad." << kButtons[i].name << "=" << s.pad[i] << "\n";
    for (int i = 0; i < PB_COUNT; i++)
        if (s.pad2[i] != kUnbound) o << "pa2." << kButtons[i].name << "=" << s.pad2[i] << "\n";
    static const Settings plain = [] { Settings d; d.reset_input_defaults(); return d; }();
    for (int i = 0; i < MK_COUNT; i++)
        if (s.stick_pads[i] != plain.stick_pads[i]) o << "stipad." << kStickKeyNames[i] << "=" << s.stick_pads[i] << "\n";
    o << "act_bindings=1\ntone_checked=1\n";
    for (int i = 0; i < kActions; i++)
        if (s.act_keys[i] != plain.act_keys[i] || s.act_pads[i] != plain.act_pads[i])
            o << "act." << i << "=" << s.act_keys[i][0] << "," << s.act_keys[i][1] << "," << s.act_pads[i][0] << "," << s.act_pads[i][1] << "\n";
    for (int i = 0; i < MK_COUNT; i++) o << "stick." << kStickKeyNames[i] << "=" << s.stick_keys[i] << "\n";
    o << "gfx.preset=" << menu_preset_name(s) << "\ngfx.preset_saved=" << menu_preset_name(s) << "\n";
    if (s.legacy_res >= 0) o << "gfx.resolution=" << s.legacy_res << "\n";
    o << "gfx.draw_distance=" << s.draw_distance << "\ngfx.contact_shadows=" << s.contact_shadows << "\ngfx.lut=" << s.color_lut << "\n";
    for (auto& e : kInts)
        if (s.legacy_res < 0 || e.at != &Settings::render_scale) o << e.key << "=" << s.*e.at << "\n";
    for (auto& e : kBools) o << e.key << "=" << s.*e.at << "\n";
    for (auto& [id, on] : s.mods) o << "mod=" << (on ? 1 : 0) << ":" << id << "\n";
    for (auto& [key, name] : s.mod_choices) o << "mod_choice=" << key << "|" << name << "\n";
    return o.str();
}

void settings_save() {
    std::lock_guard lk(g_save_mtx);
    std::error_code ec;
    fs::create_directories(g_cfg.user_root, ec);
    const std::string text = settings_text();
    fs::path tmp = g_cfg.user_root / "settings.ini.tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        f << text;
    }
    fs::rename(tmp, g_cfg.user_root / "settings.ini", ec);
    if (ec) {
        std::ofstream f(g_cfg.user_root / "settings.ini", std::ios::binary);
        f << text;
    }
}

void settings_changed() {
    settings_save();
    g_settings_dirty = true;
}
