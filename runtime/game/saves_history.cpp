#include "play.h"
#include "core/runtime.h"
#include "menu/ui.h"
#include "world_data.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <utility>

namespace {
constexpr int kSlots = 8;
std::mutex g_mtx;
std::string g_armed;
int g_other_slot = -1;
std::vector<std::string> g_pictures;

fs::path game_dir() { return saves_folder() / "80000001"; }
fs::path root() { return saves_profile_root() / "checkpoints"; }

std::vector<uint8_t> bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
uint32_t be(const std::vector<uint8_t>& d, size_t at) { return d[at] << 24 | d[at + 1] << 16 | d[at + 2] << 8 | d[at + 3]; }

std::string checksum(const std::vector<uint8_t>& d) {
    uint64_t h = 0xcbf29ce484222325;
    for (uint8_t b : d) h = (h ^ b) * 0x100000001b3;
    char s[20];
    snprintf(s, sizeof s, "%016llx", (unsigned long long)h);
    return s;
}

bool read_caption(const fs::path& dir, SaveSlot& s) {
    const auto d = bytes(dir / "caption.sav");
    if (d.size() < 24 || d.size() > 65536) return false;
    static const uint32_t place = crc32_of("SaveLocationName"), hard = crc32_of("AoC_HardMode_Enabled");
    uint32_t kind = ~0u;
    std::string where, area;
    for (size_t i = 12; i + 12 <= d.size(); i += 8) {
        const uint32_t k = be(d, i), v = be(d, i + 4);
        if (k == 0x4ACB5004) kind = v;
        else if (k == 0x0BA7CF40) s.saved = v;
        else if (k == hard) s.master = v != 0;
        else if (k == place) where.append((const char*)&d[i + 4], 4);
        else if (k == 0xF26F1A02) area.append((const char*)&d[i + 4], 4);
    }
    if (kind > 1 || !s.saved) return false;
    s.automatic = kind == 1;
    s.place = world_text(s.place_key = where.c_str());
    s.region = world_text(s.region_key = area.c_str());
    s.picture = dir / "caption.jpg";
    return true;
}

int read_seconds(const std::vector<uint8_t>& d) {
    static const uint32_t time = crc32_of("PlayReport_PlayTime");
    for (size_t i = 12; i + 12 <= d.size(); i += 8)
        if (be(d, i) == time) return be(d, i + 4) < 360000000 ? (int)be(d, i + 4) : -1;
    return -1;
}
}

std::vector<SaveSlot> saves_slots(bool times) {
    std::vector<SaveSlot> out;
    for (int i = 0; i < kSlots; i++) {
        SaveSlot s;
        const fs::path dir = game_dir() / std::to_string(i);
        if (!read_caption(dir, s)) continue;
        s.slot = i;
        if (times) s.seconds = read_seconds(bytes(dir / "game_data.sav"));
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<SaveSlot> saves_checkpoints(bool times) {
    std::vector<SaveSlot> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(root(), ec)) {
        SaveSlot s;
        if (!e.is_directory(ec) || !read_caption(e.path(), s)) continue;
        s.id = u8s(e.path().filename());
        if (times) s.seconds = read_seconds(bytes(e.path() / "game_data.sav"));
        out.push_back(std::move(s));
    }
    std::sort(out.begin(), out.end(), [](const SaveSlot& a, const SaveSlot& b) { return a.saved > b.saved; });
    return out;
}

std::vector<std::string> saves_slot_checksums() {
    std::vector<std::string> out;
    for (int i = 0; i < kSlots; i++)
        if (const auto d = bytes(game_dir() / std::to_string(i) / "game_data.sav"); !d.empty()) out.push_back(checksum(d));
    return out;
}

int saves_picture_number(const std::string& id) {
    std::lock_guard lk(g_mtx);
    auto it = std::find(g_pictures.begin(), g_pictures.end(), id);
    if (it == g_pictures.end()) it = g_pictures.insert(it, id);
    return 1000 + (int)(it - g_pictures.begin());
}

fs::path saves_numbered_picture(const std::string& name) {
    const size_t cut = name.rfind("/caption.jpg");
    if (cut == std::string::npos) return {};
    const size_t from = name.rfind('/', cut - 1) + 1;
    const int n = cut > from ? atoi(name.substr(from, cut - from).c_str()) - 1000 : -1;
    std::lock_guard lk(g_mtx);
    return n >= 0 && n < (int)g_pictures.size() ? root() / u8p(g_pictures[n]) / "caption.jpg" : fs::path();
}

void saves_load_instead(const std::string& id, int slot) {
    std::lock_guard lk(g_mtx);
    g_armed = id;
    g_other_slot = slot;
}

void saves_keep_manual() {
    std::lock_guard lk(g_mtx);
    for (int i = 0; i < kSlots; i++) {
        const fs::path dir = game_dir() / std::to_string(i);
        SaveSlot s;
        if (!read_caption(dir, s) || s.automatic) continue;
        const std::string id = checksum(bytes(dir / "game_data.sav"));
        std::error_code ec;
        const fs::path to = root() / id, half = root() / ("." + id);
        if (fs::exists(to, ec)) continue;
        fs::create_directories(half, ec);
        for (const char* f : {"game_data.sav", "caption.sav", "caption.jpg"})
            if (!ec && fs::exists(dir / f)) fs::copy_file(dir / f, half / f, fs::copy_options::overwrite_existing, ec);
        if (!ec && checksum(bytes(half / "game_data.sav")) == id) fs::rename(half, to, ec);
        else if (!ec) ec = std::make_error_code(std::errc::io_error);
        if (ec) {
            logf("saves: slot %d could not be kept: %s", i, ec.message().c_str());
            fs::remove_all(half, ec);
        } else logf("saves: slot %d kept as checkpoint %s", i, id.c_str());
    }
}

void saves_choose_checkpoint(const std::string& id) {
    std::lock_guard lk(g_mtx);
    g_armed = g_armed == id ? "" : id;
}
std::string saves_chosen_checkpoint() {
    std::lock_guard lk(g_mtx);
    return g_armed;
}

fs::path saves_checkpoint_for(const fs::path& file) {
    std::lock_guard lk(g_mtx);
    if (file.filename() != "game_data.sav") return file;
    if (const int slot = std::exchange(g_other_slot, -1); slot >= 0) {
        logf("saves: slot %d loaded through %s", slot, u8s(file.parent_path().filename()).c_str());
        return game_dir() / std::to_string(slot) / "game_data.sav";
    }
    if (g_armed.empty()) return file;
    const fs::path from = root() / u8p(g_armed);
    SaveSlot want, slot;
    if (!read_caption(from, want) || !fs::exists(from / "game_data.sav")) {
        overlay_notify("The checkpoint could not be read", 5000);
        g_armed.clear();
        return file;
    }
    if (read_caption(file.parent_path(), slot) && slot.master != want.master) {
        overlay_notify("Load a save of the same difficulty to open the checkpoint", 6000);
        return file;
    }
    logf("saves: checkpoint %s loaded through %s", g_armed.c_str(), u8s(file.parent_path().filename()).c_str());
    g_armed.clear();
    return from / "game_data.sav";
}
