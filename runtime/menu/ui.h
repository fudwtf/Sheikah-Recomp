#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

enum PadButton : int {
    PB_A, PB_B, PB_X, PB_Y, PB_L, PB_R, PB_ZL, PB_ZR, PB_PLUS, PB_MINUS,
    PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT, PB_L3, PB_R3, PB_COUNT
};
const char* pad_button_name(int b);
uint32_t pad_button_bit(int b);

constexpr int kUnbound = -1;
constexpr int kMouseBase = 1000;
constexpr int kWheelUp = kMouseBase + 20, kWheelDown = kMouseBase + 21;
constexpr int kAxisBase = 1000;

enum MoveKey : int {
    MK_UP, MK_DOWN, MK_LEFT, MK_RIGHT, MK_CAM_UP, MK_CAM_DOWN, MK_CAM_LEFT, MK_CAM_RIGHT, MK_WALK, MK_TILT,
    MK_GYRO_UP, MK_GYRO_DOWN, MK_GYRO_LEFT, MK_GYRO_RIGHT, MK_TURN_LEFT, MK_TURN_RIGHT, MK_LEVEL,
    MK_SUBTAB_PREV, MK_SUBTAB_NEXT, MK_CONSOLE, MK_DURABILITY,
    MK_ITEM_PREV, MK_ITEM_NEXT, MK_COUNT
};
constexpr int kActions = 41;
const char* action_name(int id);
int action_button(int id);

enum HudPart : int {
    HUD_HEARTS, HUD_STAMINA, HUD_ABILITIES, HUD_MINIMAP, HUD_SENSORS, HUD_ENEMY_BARS, HUD_AWARENESS, HUD_PROMPTS, HUD_MASTER, HUD_COUNT
};

struct Settings {
    bool loading_screen = true;
    bool start_first = true;
    int start_picture = 0;
    bool precompile = true;
    std::string language;
    std::string voice_language; std::string menu_language;
    std::string amiibo_reader;

    bool fullscreen = false;
    int window_w = 1280, window_h = 720;
    int fullscreen_mode = 0;
    bool fullscreen_size = false;
    int monitor = 0;
    int vsync = 2;
    bool async_shaders = true;
    bool transparent_menu = false;
    bool show_fps = false;
    bool perf_full = false;
    int ui_size = 100;
    bool menu_remember = false;

    int master_volume = 100;
    int music_volume = 100;
    int sensor_volume = 100;
    std::string graphics_card;
    int audio_output = 0;
    bool reverb = true;
    bool movie_audio = true;
    bool mute_unfocused = false;

    bool console = false;
    bool companion = false;
    int companion_port = 7777;
    bool auto_continue = false;
    int text_speed = 0;
    int text_size = 100;
    int sharper_text = 0, sharper_menus = 0;
    bool equip_sets = false;
    bool keep_crouch = false;
    bool map_rate = false;
    bool menu_wrap = false;
    bool show_durability = false;
    int menu_speed = 100;
    int day_length = 24;
    int rain_frequency = 0, storm_frequency = 0, rain_intensity = 0;
    int hud_size = 100;
    bool hud_dynamic = false;
    std::array<bool, HUD_COUNT> hud_hide{};

    bool rumble = true;
    int rumble_strength = 100;
    bool freecam_sticks = true;
    bool guide_menu = true;
    bool background_input = false;
    bool keyboard_off = false;
    bool dpad_move = false;
    bool xbox_menu = false;
    int deadzone_left = 10, deadzone_right = 10;
    int stick_rotation = 0;
    bool stick_debounce = false;
    bool stick_camera = false;
    int stick_camera_x = 200, stick_camera_y = 200;
    bool menu_mouse = false;
    bool mouse_look = true;
    int mouse_sens = 300;
    int mouse_sens_y = 100;
    int mouse_sens_aim = 100;
    bool mouse_invert_y = false;
    bool mouse_bow = false;
    bool quick_sort = false, quick_drop = false, replace_chest = false, replace_ground = false;
    bool shrine_keys = true;
    bool shrine_drag = true;
    int shrine_stick_speed = 100;
    int shrine_stick_invert = 0;
    int motion_sens = 100;
    int motion_sens_y = 100;
    int motion_invert = 0;
    bool motion_lean = false;
    int motion_from = 0;
    std::string dsu_server = "127.0.0.1:26760";
    int button_layout = 0;
    int button_icons = 0;
    bool prompts_follow = false;
    std::array<std::array<int, 2>, PB_COUNT> keys{};
    std::array<int, PB_COUNT> pad{};
    std::array<int, PB_COUNT> pad2 = [] { std::array<int, PB_COUNT> a{}; a.fill(kUnbound); return a; }();
    std::array<int, MK_COUNT> stick_keys{}, stick_pads{};
    std::array<std::array<int, 2>, kActions> act_keys{}, act_pads{};
    bool toggle_zl = false, toggle_zr = false, toggle_run = false;
    int guard_crouch = 0, guard_scope = 0;

    int legacy_res = -1;
    int fps_limit = 60;
    bool handheld_setup = false;
    int render_scale = 100;
    int shadow_res = 1;
    int anisotropy = 1;
    int draw_distance = 1;
    int tex_sharpness = 0;
    int haze = 100;
    int anti_aliasing = 1;
    bool depth_of_field = true;
    bool wide_view = true;
    bool cutscenes_16_9 = false;
    bool hud_edges = false;
    int grass_distance = 0;
    int upscaler = 0;
    int upscale_quality = 1;
    int dlss_model = 0;
    int frame_gen = 0, frame_gen_times = 2;
    bool rt = false, rt_shadows = true, rt_reflections = true, rt_opaque = true, rt_indirect = true, rt_offscreen = true;
    int rt_samples = 2, rt_distance = 2, rt_resolution = 0;
    int fg_base_fps = 0;
    int reflex = 0;
    bool mirror = false;
    bool finer_ao = false;
    int contact_shadows = 0;
    int sharpening = 0;
    int fov = 100;
    int bloom = 100;
    bool ambient_occlusion = true;
    bool grass_on = true;
    bool ground_cover = true;
    bool lens_flare = true;
    bool light_shafts = true;
    bool local_lights = true;
    bool tone_mapper = true;
    bool map_blur = true;
    int stars = 0;
    int color_exposure = 0, color_contrast = 0, color_saturation = 0, color_temperature = 0, color_tint = 0;
    std::string color_lut;
    int color_lut_strength = 100;
    int color_vision = 0;
    int color_vision_strength = 100;

    int hdr = 0;
    int hdr_tonemapper = 1;
    int hdr_peak = 1000;
    int hdr_game = 203, hdr_ui = 203;
    int hdr_exposure = 100;
    int hdr_highlights = 50, hdr_shadows = 50, hdr_contrast = 50, hdr_saturation = 50, hdr_highlight_saturation = 50;
    int hdr_flare = 0;
    int hdr_gamma = 0;
    int hdr_hue = 70;
    int hdr_blowout = 65;
    int hdr_sdr_blend = 18;
    int hdr_vanilla_saturation = 100;
    int hdr_bloom = 100;
    int hdr_gamut = 0;
    std::array<std::string, 3> hdr_look;

    bool enemy_health = false;
    bool link_health = false;
    bool korok_sensor = false, native_save_history = false;

    bool infinite_hearts = false, infinite_stamina = false, infinite_arrows = false, infinite_amiibo = false;
    bool infinite_urbosa = false, infinite_revali = false, infinite_daruk = false, infinite_mipha = false;
    bool infinite_motorcycle = false, motorcycle_everywhere = false, more_stamps = false;
    int durability = 100, arrow_speed = 100;
    bool master_no_one_hit = false, master_no_stun_lock = true, master_regen = true, master_random_fire = true, master_short_notice = true;
    int master_damage = 0;
    bool no_yiga = false, no_skeletons = false, no_keese = false, no_chuchus = false, no_octoroks = false, no_lizalfos = false, no_animals = false;

    int weather = 0;
    bool freeze_time = false;
    bool infinite_rupees = false;

    bool save_backups = false;
    bool retain_saves = false;
    std::string save_profile, save_dir;
    int more_memory = 0;

    std::vector<std::pair<std::string, bool>> mods;
    std::map<std::string, std::string> mod_choices;

    void reset_input_defaults();
    void follow_button(int id);
};

constexpr int kRegionJPN = 1, kRegionUSA = 2, kRegionEUR = 4;
int game_region();
std::vector<std::string> game_languages();
std::string game_language_name(const std::string& code);
std::string game_language();
void menu_game_loads();
bool menu_other_card();
void voices_choose();
std::vector<std::string> voice_folders(bool complete = true);

Settings& settings();
double card_rank(const std::string& name, int kind, unsigned long long memory);
std::vector<std::string> cards_found();
void hardware_recommend(Settings& s);
std::string hardware_summary();
void settings_changed();
extern std::atomic<bool> g_hold_30fps, g_bench_uncap;
void overlay_stats(double& fps, uint64_t& frames);

struct VpadMotion { float acc[3], acc_mag, acc_accel, acc_xy[2], gyro[3], angle[3], dir[9]; };
extern bool (*g_vpad_motion)(VpadMotion& m);
extern void (*g_motion_sensor)(uint64_t ts_ns, int sensor, const float* data);
struct GyroInput { float pitch = 0, roll = 0, yaw = 0, mouse_x = 0, mouse_y = 0; bool held = false, level = false; };
GyroInput input_gyro();
struct PointerInput { bool on = false, left = false, right = false, moved = false, steer = false, held_moved = false; float x = 0, y = 0, dx = 0, dy = 0, wheel = 0; };
PointerInput input_pointer();
extern std::atomic<bool> g_pointer_wanted;
struct FreeInput { float forward = 0, side = 0, up = 0, mouse_x = 0, mouse_y = 0; bool fast = false, slow = false; std::vector<int> pressed; };
FreeInput input_free();
FreeInput input_free_mouse();
void input_tilt_mouse(float& x, float& y);
bool input_has_gyro();
std::string sheikah_motion_status();
extern std::atomic<bool> g_cutscene, g_map_framed, g_in_dungeon, g_motion_aiming, g_game_menu, g_wheel_zooms, g_tilt_device;
bool problem_report(std::string& said);

std::filesystem::path saves_folder();
std::filesystem::path saves_backup_root();
std::string saves_backup(const char* reason);
std::string saves_stage_import(const std::filesystem::path& picked);
bool saves_import_pending();
std::filesystem::path saves_other_copy();
bool saves_none_yet();
std::string saves_take_other_copy();
std::string saves_startup();
bool saves_reopen();
std::filesystem::path saves_profile_root();
std::string saves_profile();
std::filesystem::path saves_profile_folder(const std::string& name);
std::string saves_change_folder(const std::filesystem::path& picked);
bool saves_folder_changed();
std::vector<std::string> saves_profiles();
std::string saves_profile_create(const std::string& name, bool copy);
std::string saves_profile_rename(const std::string& from, const std::string& to);
bool saves_profile_delete(const std::string& name);
std::string saves_export(const std::filesystem::path& to);
void saves_note_written();
struct SaveSlot {
    int slot = -1, seconds = -1;
    int64_t saved = 0;
    bool automatic = false, master = false;
    std::string id, place, region, place_key, region_key;
    std::filesystem::path picture;
};
std::vector<SaveSlot> saves_slots(bool times = true);
std::vector<SaveSlot> saves_checkpoints(bool times = true);
std::vector<std::string> saves_slot_checksums();
int saves_picture_number(const std::string& id);
std::filesystem::path saves_numbered_picture(const std::string& name);
void saves_load_instead(const std::string& id, int slot);
void saves_keep_manual();
void saves_choose_checkpoint(const std::string& id);
std::string saves_chosen_checkpoint();
std::filesystem::path saves_checkpoint_for(const std::filesystem::path& file);
bool steam_add(std::string& said);
void companion_tick();
void settings_apply(Settings& s, const std::string& k, const std::string& v);
std::string settings_scancode_name(int code);
std::string settings_pad_name(int code);

struct LoadingImage {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
};
int loading_image_count();
bool loading_image_take(int index, LoadingImage& out);
bool picture_read(const std::filesystem::path& file, LoadingImage& out);
std::string loading_font_path();

bool boot_loading_done();
double boot_seconds_since_done();
void boot_status(char* out, size_t size);
void boot_set_detail(const std::string& text);

struct UiEvent {
    enum Type : uint8_t { MousePos, MouseButton, MouseWheel, Key, Text, Focus } type;
    bool down = false;
    int key = 0;
    float x = 0, y = 0;
    char text[8] = {};
};
void ui_script_tick(double t);
void ui_take_events(std::vector<UiEvent>& out);
extern std::atomic<bool> g_ui_wants_text;
extern std::atomic<int> g_ui_input_source, g_pad_family;
extern std::atomic<bool> g_pad_dualshock;
bool input_durability_pressed();

bool overlay_menu_open();
void overlay_toggle_menu();
void overlay_toggle_console();
void overlay_set_menu(bool open);
void overlay_notify(const std::string& text, int ms);
enum class CaptureKind { None, Key, Pad };
void input_begin_capture(CaptureKind kind, int button, int slot);
CaptureKind input_capture_pending();
void platform_request_quit();
void platform_request_restart(bool to_start = false);
bool start_screen_open();
bool overlay_settings_open();
struct GamePaths { std::filesystem::path base, update, dlc, builder; };
GamePaths game_paths();
void start_screen_show();
int start_screen_choice();
bool sheikah_rt_supported();
bool sheikah_rt_started();
std::string shaders_precompiled();
bool shaders_ask_again();
void shaders_clear_if_asked();
struct WindowSize { int w = 0, h = 0; };
std::vector<WindowSize> platform_window_sizes();
WindowSize platform_desktop_size();
WindowSize platform_picture_size();
int platform_handheld();

struct ModOption {
    std::string group, label, help;
    std::vector<std::string> names, values;
    int standard = 0;
    bool folders = false;
};
struct ModInfo {
    std::string id, name, version, author, description, folder, content_dir, aoc_dir, patch_pack, problem, warning;
    std::vector<ModOption> options;
    std::vector<std::string> packs;
    bool enabled = false;
    bool code_patches = false;
    bool patch_files = false;
    int load_position = 0;
    int content_files = 0, aoc_files = 0;
    std::vector<std::pair<std::string, int>> wins_over, loses_to, joined;
    int clashes = 0;
};
const std::vector<ModInfo>& mods_info();
std::string mods_folder();
bool mods_changed();
bool mods_need_memory();
void mods_open_folder();
void mods_refresh();
void mods_add(const std::filesystem::path& picked, bool may_download = false);
bool mods_add_waits();
void mods_add_allow();
void mods_remove(const std::string& id);
std::string mods_said();
int mod_option_chosen(const ModInfo& m, const ModOption& o);
void mod_option_choose(const ModInfo& m, const ModOption& o, int i);
