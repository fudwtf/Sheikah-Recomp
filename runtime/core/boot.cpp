#include "runtime.h"
#include "menu/ui.h"
#include "cemu/prepare.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

using Clock = std::chrono::steady_clock;

namespace {
std::atomic<int64_t> g_t0{0};
double now_s() {
    const int64_t t0 = g_t0;
    return t0 ? std::chrono::duration<double>(Clock::now().time_since_epoch() - Clock::duration(t0)).count() : 0.0;
}

enum class Phase { Boot, StageLoading, Done };
std::mutex g_mtx;
Phase g_phase = Phase::Boot;
double g_boot_t = 0, g_title_pack_t = -1, g_stage_t = -1, g_last_stream_t = -1, g_done_t = -1;
const char* g_status = "Loading game...";
std::string g_detail;

constexpr double kTitleFallback = 12.0;
constexpr double kGiveUp = 150.0;

void finish(const char* why) {
    if (g_phase == Phase::Done) return;
    g_phase = Phase::Done;
    g_done_t = now_s();
    g_status = "Ready";
    logf("boot: loading finished (%s) after %.1f s", why, g_done_t);
}
}

void boot_begin() { g_t0 = Clock::now().time_since_epoch().count(); }

void boot_note_file(const std::string& guest) {
    std::lock_guard lk(g_mtx);
    if (g_phase == Phase::Done) return;
    double t = now_s();
    if (g_phase == Phase::Boot && g_title_pack_t < 0 && guest.find("/Pack/Title.pack") != std::string::npos) {
        g_title_pack_t = t;
    }
    bool stage = guest.find("/Map/") != std::string::npos || guest.find("/Event/Demo") != std::string::npos;
    if (stage && g_phase == Phase::Boot) {
        g_phase = Phase::StageLoading;
        g_stage_t = t;
        logf("boot: stage loading started (%s)", guest.c_str());
    }
    if (g_phase == Phase::StageLoading &&
        (guest.find("/Actor/") != std::string::npos || guest.find("/Model/") != std::string::npos ||
         guest.find("/Map/") != std::string::npos || guest.find("/Terrain/") != std::string::npos))
        g_last_stream_t = t;
}

void boot_note_save(const std::string& rel) {
    std::lock_guard lk(g_mtx);
    if (g_phase == Phase::Boot && rel.find("option.sav") != std::string::npos) finish("title screen");
}

void boot_tick() {
    std::lock_guard lk(g_mtx);
    double t = now_s();
    if (prepare_is_active()) g_boot_t = t;
    switch (g_phase) {
        case Phase::Boot:
            if (t - g_boot_t > kGiveUp) finish("timeout");
            else if (g_title_pack_t >= 0 && t - g_title_pack_t > kTitleFallback) finish("title screen");
            break;
        case Phase::StageLoading: {
            double quiet = t - std::max(g_last_stream_t, g_stage_t);
            if ((t - g_stage_t > 4.0 && quiet > 2.5) || t - g_stage_t > 45.0) finish("world loaded");
            break;
        }
        case Phase::Done: break;
    }
}

void boot_dismiss() {
    std::lock_guard lk(g_mtx);
    finish("dismissed");
}

bool boot_loading_done() {
    std::lock_guard lk(g_mtx);
    return g_phase == Phase::Done;
}
double boot_seconds_since_done() {
    std::lock_guard lk(g_mtx);
    return g_phase == Phase::Done ? now_s() - g_done_t : -1.0;
}
void boot_set_detail(const std::string& text) {
    std::lock_guard lk(g_mtx);
    g_detail = text;
}
void boot_status(char* out, size_t size) {
    if (!size) return;
    std::lock_guard lk(g_mtx);
    snprintf(out, size, "%s", g_detail.empty() ? g_status : g_detail.c_str());
}

namespace {
struct ImageSlot {
    fs::path path;
    bool ready = false, taken = false, failed = false;
    LoadingImage img;
};
std::mutex g_img_mtx;
std::vector<ImageSlot> g_images;
std::string g_font;

void box_blur(std::vector<uint8_t>& px, int w, int h, int r) {
    if (r <= 0) return;
    std::vector<uint8_t> tmp(px.size());
    auto pass = [&](const uint8_t* src, uint8_t* dst, int len, int count, size_t step, size_t line) {
        const int win = 2 * r + 1;
        for (int l = 0; l < count; l++) {
            const uint8_t* s = src + l * line;
            uint8_t* d = dst + l * line;
            for (int c = 0; c < 3; c++) {
                int acc = 0;
                for (int i = -r; i <= r; i++) acc += s[std::clamp(i, 0, len - 1) * step + c];
                for (int i = 0; i < len; i++) {
                    d[i * step + c] = (uint8_t)(acc / win);
                    acc += s[std::min(i + r + 1, len - 1) * step + c] - s[std::max(i - r, 0) * step + c];
                }
            }
        }
    };
    for (int it = 0; it < 3; it++) {
        pass(px.data(), tmp.data(), w, h, 3, (size_t)w * 3);
        pass(tmp.data(), px.data(), h, w, (size_t)w * 3, 3);
    }
}

bool decode(const fs::path& p, LoadingImage& out) {
    std::string u = u8s(p);
    std::string ext = u8s(p.extension());
    for (auto& c : ext) c = (char)tolower(c);
    if (ext == ".jpg" || ext == ".jpeg") {
        if (!picture_read(p, out)) { logf("loading screen: cannot read %s", u.c_str()); return false; }
        box_blur(out.rgb, out.w, out.h, 1);
        return true;
    }
    SDL_Surface* s = ext == ".bmp" ? SDL_LoadBMP(u.c_str()) : SDL_LoadPNG(u.c_str());
    if (!s) { logf("loading screen: cannot read %s: %s", u.c_str(), SDL_GetError()); return false; }
    int w = s->w, h = s->h;
    if (w > 1920) {
        h = (int)std::lround((double)h * 1920 / w);
        w = 1920;
        SDL_Surface* scaled = SDL_ScaleSurface(s, w, h, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(s);
        s = scaled;
        if (!s) return false;
    }
    SDL_Surface* rgb = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGB24);
    SDL_DestroySurface(s);
    if (!rgb) return false;
    out.w = rgb->w;
    out.h = rgb->h;
    out.rgb.resize((size_t)out.w * out.h * 3);
    for (int y = 0; y < out.h; y++)
        memcpy(out.rgb.data() + (size_t)y * out.w * 3, (uint8_t*)rgb->pixels + (size_t)y * rgb->pitch, (size_t)out.w * 3);
    SDL_DestroySurface(rgb);
    box_blur(out.rgb, out.w, out.h, std::max(2, out.w / 480));
    return true;
}

fs::path find_asset_dir(const char* name) {
    std::vector<fs::path> roots;
    if (const char* e = getenv("SHEIKAH_ASSETS")) roots.push_back(u8p(e));
    if (const char* base = SDL_GetBasePath()) {
        fs::path b = u8p(base);
        roots.push_back(b);
        roots.push_back(b / "..");
        roots.push_back(b / ".." / "..");
    }
    std::error_code ec;
    roots.push_back(fs::current_path(ec));
    roots.push_back(fs::current_path(ec) / "..");
    for (auto& r : roots)
        for (const fs::path& d : {r / name, r / "assets" / name})
            if (fs::is_directory(d, ec)) return fs::weakly_canonical(d, ec);
    return {};
}
}

static fs::path own_picture() {
    std::error_code ec;
    for (const char* n : {"splash.png", "splash.jpg"})
        if (fs::is_regular_file(g_cfg.user_root / n, ec)) return g_cfg.user_root / n;
    std::vector<fs::path> found;
    if (settings().start_picture == 1) {
        for (auto& e : fs::directory_iterator(g_cfg.user_root / "screenshots", ec)) {
            const std::string x = u8s(e.path().extension());
            if (e.is_regular_file(ec) && (x == ".png" || x == ".jpg")) found.push_back(e.path());
        }
        if (!found.empty()) return found[(size_t)time(nullptr) % found.size()];
    }
    if (settings().start_picture == 2) {
        fs::path best;
        fs::file_time_type when{};
        for (auto& e : fs::recursive_directory_iterator(saves_folder(), ec))
            if (e.path().filename() == "caption.jpg" && (best.empty() || e.last_write_time(ec) > when)) {
                best = e.path();
                when = e.last_write_time(ec);
            }
        return best;
    }
    return {};
}

fs::path sheikah_asset_dir(const char* name) { return find_asset_dir(name); }

void loading_assets_start() {
    fs::path img_dir = find_asset_dir("images"), font_dir = find_asset_dir("fonts");
    std::error_code ec;
    std::vector<fs::path> files;
    if (!img_dir.empty())
        for (auto& e : fs::directory_iterator(img_dir, ec)) {
            std::string ext = u8s(e.path().extension());
            for (auto& c : ext) c = (char)tolower(c);
            if (e.is_regular_file(ec) && (ext == ".png" || ext == ".bmp")) files.push_back(e.path());
        }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        std::string x = u8s(a.filename()), y = u8s(b.filename());
        if (x.size() != y.size() && isdigit((unsigned char)x[0]) && isdigit((unsigned char)y[0])) return x.size() < y.size();
        return x < y;
    });
    if (const fs::path own = own_picture(); !own.empty()) files = {own};
    if (!font_dir.empty())
        for (auto& e : fs::directory_iterator(font_dir, ec)) {
            std::string ext = u8s(e.path().extension());
            for (auto& c : ext) c = (char)tolower(c);
            if (ext == ".otf" || ext == ".ttf") { g_font = u8s(e.path()); break; }
        }
    logf("loading screen: %zu images in %s, font %s", files.size(),
         img_dir.empty() ? "(no images folder)" : u8s(img_dir).c_str(), g_font.empty() ? "(none)" : g_font.c_str());
    {
        std::lock_guard lk(g_img_mtx);
        for (auto& f : files) g_images.push_back(ImageSlot{f});
    }
    if (files.empty()) return;
    static std::atomic<size_t> next{0};
    unsigned workers = std::min<size_t>(2, files.size());
    for (unsigned w = 0; w < workers; w++)
        std::thread([] {
            for (;;) {
                size_t i = next++;
                fs::path p;
                {
                    std::lock_guard lk(g_img_mtx);
                    if (i >= g_images.size()) return;
                    p = g_images[i].path;
                }
                LoadingImage img;
                bool ok = decode(p, img);
                std::lock_guard lk(g_img_mtx);
                g_images[i].ready = ok;
                g_images[i].failed = !ok;
                g_images[i].img = std::move(img);
            }
        }).detach();
}

int loading_image_count() {
    std::lock_guard lk(g_img_mtx);
    return (int)g_images.size();
}

bool loading_image_take(int index, LoadingImage& out) {
    std::lock_guard lk(g_img_mtx);
    if (index < 0 || index >= (int)g_images.size()) return false;
    ImageSlot& s = g_images[index];
    if (!s.ready || s.taken) return false;
    s.taken = true;
    out = std::move(s.img);
    s.img = {};
    return true;
}

std::string loading_font_path() { return g_font; }
