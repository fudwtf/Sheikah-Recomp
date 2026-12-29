#include "core/runtime.h"
#include "game/achievements.h"
#include "menu/bench.h"
#include "menu/ui.h"
#include "core/words.h"
#include "os/os.h"
#include "dirty.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

void sheikah_audio_stream_data(const uint8_t* data, size_t size, bool speech);
void sheikah_audio_sensor_bank(const uint8_t* data, size_t size);

namespace {
constexpr int32_t FS_OK = 0, FS_END = -2, FS_EXISTS = -5, FS_NOT_FOUND = -6, FS_NOT_DIR = -8, FS_PERMISSION = -10;
constexpr uint32_t FS_STAT_DIR = 0x80000000u, FS_STAT_FILE = 0x01000000u;

std::error_code put_in_place(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (int i = 0; i < 20; i++) {
        fs::rename(from, to, ec);
        if (!ec) return ec;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    return ec;
}

struct Handle {
    FILE* file = nullptr;
    const uint8_t* map = nullptr;
    uint64_t map_size = 0, pos = 0;
    std::vector<fs::directory_entry> dir;
    size_t dir_pos = 0;
    fs::path path, target;
    bool writes = false;
    bool music = false, speech = false;
    bool is_file() const { return file || map; }
};

std::mutex g_fs_mtx;
std::unordered_map<uint32_t, Handle> g_handles;
uint32_t g_next_handle = 1;

uint32_t add_handle(Handle h) {
    std::lock_guard lk(g_fs_mtx);
    uint32_t id = g_next_handle++;
    g_handles[id] = std::move(h);
    return id;
}
Handle* get_handle(uint32_t id) {
    std::lock_guard lk(g_fs_mtx);
    auto it = g_handles.find(id);
    return it == g_handles.end() ? nullptr : &it->second;
}

void write_stat(uint32_t st, const fs::path& p) {
    memset(g_mem + st, 0, 0x64);
    std::error_code ec;
    bool dir = fs::is_directory(p, ec);
    wr32(st + 0x00, dir ? FS_STAT_DIR : FS_STAT_FILE);
    wr32(st + 0x04, 0x666);
    wr32(st + 0x10, dir ? 0 : (uint32_t)fs::file_size(p, ec));
}

bool is_music(const fs::path& p) {
    return os::starts_with(u8s(p.filename()), "BGM") && os::same_text(u8s(p.extension()), ".bfstm");
}

bool is_speech(const fs::path& p) {
    return os::same_text(u8s(p.extension()), ".bfstm") && std::any_of(p.begin(), p.end(), [](const fs::path& part) { return os::same_text(u8s(part), "Voice"); });
}

int32_t open_file(const fs::path& p, const std::string& mode, uint32_t out_handle) {
    std::error_code ec;
    static const bool no_mmap = getenv("SHEIKAH_NO_MMAP") != nullptr;
    auto under = [](const fs::path& f, const fs::path& dir) {
        if (dir.empty()) return false;
        const std::string d = u8s(dir.lexically_normal()), x = u8s(f.lexically_normal());
        return x.size() > d.size() && os::starts_with(x, d);
    };
    if (mode == "r" && !no_mmap && !under(p, g_cfg.user_root)) {
        uint64_t size = 0;
        if (const uint8_t* view = os::map_file(p, size)) {
            Handle h;
            h.map = view;
            h.map_size = size;
            h.path = p;
            h.music = is_music(p);
            h.speech = is_speech(p);
#ifdef SHEIKAH_LATTE
            if (h.music || h.speech) sheikah_audio_stream_data(view, (size_t)std::min<uint64_t>(size, 0x80000), h.speech);
            if (os::same_text(u8s(p.filename()), "Bootup.pack")) sheikah_audio_sensor_bank(view, (size_t)size);
#endif
            wr32(out_handle, add_handle(std::move(h)));
            return FS_OK;
        }
    }
    const bool writes = mode[0] != 'r' || mode.find('+') != std::string::npos;
    if (mode[0] != 'r') fs::create_directories(p.parent_path(), ec);
    std::string how = mode;
    if (how.find('b') == std::string::npos) how += 'b';
    fs::path at = p;
    if (mode[0] == 'w') at += ".new";
    FILE* f = os::open_file(at, how.c_str());
    if (!f) return FS_NOT_FOUND;
    setvbuf(f, nullptr, _IOFBF, 256 * 1024);
    Handle h;
    h.file = f;
    h.writes = writes;
    h.path = at;
    if (at != p) h.target = p;
    h.music = is_music(p);
    h.speech = is_speech(p);
    wr32(out_handle, add_handle(std::move(h)));
    return FS_OK;
}

struct GuestVolume {
    const char* key = nullptr;
    std::string rest;
};

GuestVolume split_volume(const std::string& guest) {
    auto tail = [&](size_t n) {
        size_t i = n;
        while (i < guest.size() && guest[i] == '/') i++;
        return guest.substr(i);
    };
    if (guest.compare(0, 12, "/vol/content") == 0 && (guest.size() == 12 || guest[12] == '/')) return {"content", tail(12)};
    if (guest.compare(0, 8, "/vol/aoc") == 0) {
        size_t slash = guest.find('/', 8);
        return {"aoc", slash == std::string::npos ? std::string() : tail(slash)};
    }
    return {};
}

bool read_only_volume(const std::string& guest) { return split_volume(guest).key != nullptr; }

std::vector<fs::path> volume_layers(const GuestVolume& v) {
    std::vector<fs::path> out;
    fs::path rel = u8p(v.rest);
    if (!strcmp(v.key, "content")) {
        if (!g_cfg.update_dir.empty()) out.push_back(g_cfg.update_dir / "content" / rel);
        out.push_back(g_cfg.base_dir / "content" / rel);
    } else if (!g_cfg.dlc_dir.empty())
        out.push_back(g_cfg.dlc_dir / "content" / rel);
    return out;
}

int32_t open_dir(const std::string& guest, const fs::path& p, uint32_t out_handle) {
    std::error_code ec;
    GuestVolume v = split_volume(guest);
    if (!v.key) {
        if (!fs::is_directory(p, ec)) return fs::exists(p, ec) ? FS_NOT_DIR : FS_NOT_FOUND;
        Handle h;
        h.path = p;
        for (auto& e : fs::directory_iterator(p, ec)) h.dir.push_back(e);
        wr32(out_handle, add_handle(std::move(h)));
        return FS_OK;
    }
    std::map<std::string, fs::directory_entry> merged;
    bool found = false;
    auto lower = [](std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; };
    std::vector<fs::path> layers = volume_layers(v);
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        if (!fs::is_directory(*it, ec)) continue;
        found = true;
        for (auto& e : fs::directory_iterator(*it, ec)) merged[lower(u8s(e.path().filename()))] = e;
    }
    std::vector<std::pair<std::string, fs::path>> modded;
    if (mods_list_dir(v.key, v.rest, modded)) {
        found = true;
        for (auto& [name, host] : modded) merged[name] = fs::directory_entry(host, ec);
    }
    if (!found) return fs::exists(p, ec) ? FS_NOT_DIR : FS_NOT_FOUND;
    Handle h;
    h.path = p;
    for (auto& [name, e] : merged) h.dir.push_back(e);
    wr32(out_handle, add_handle(std::move(h)));
    return FS_OK;
}

fs::path save_path(uint32_t slot, const std::string& rel) {
    char dir[16];
    snprintf(dir, sizeof dir, slot == 0xFF ? "common" : "%08x", slot == 0xFF ? 0 : 0x80000000u + slot);
    std::string r = rel;
    while (!r.empty() && r[0] == '/') r.erase(0, 1);
    return saves_folder() / dir / u8p(r);
}
}

namespace {
std::mutex g_resolve_mtx;
std::unordered_map<std::string, fs::path> g_resolve_cache;
fs::path resolve_uncached(const std::string& guest);
}

namespace {
fs::path game_file(const GuestVolume& v, const std::string& guest) {
    std::vector<fs::path> layers = volume_layers(v);
    std::error_code ec;
    for (size_t i = 0; i + 1 < layers.size(); i++)
        if (const fs::path p = os::any_case(layers[i]); fs::exists(p, ec)) return p;
    return layers.empty() ? g_cfg.user_root / "unmapped" / u8p(guest) : os::any_case(layers.back());
}
}

fs::path unmodded_guest_path(const std::string& guest) {
    const GuestVolume v = split_volume(guest);
    return v.key ? game_file(v, guest) : resolve_guest_path(guest);
}

fs::path resolve_guest_path(const std::string& guest) {
    if (!read_only_volume(guest)) return resolve_uncached(guest);
    {
        std::lock_guard lk(g_resolve_mtx);
        auto it = g_resolve_cache.find(guest);
        if (it != g_resolve_cache.end()) return it->second;
    }
    fs::path p = resolve_uncached(guest);
    std::lock_guard lk(g_resolve_mtx);
    if (g_resolve_cache.size() < 200000) g_resolve_cache.emplace(guest, p);
    return p;
}

namespace {
fs::path resolve_uncached(const std::string& guest) {
    const std::string& p = guest;
    auto strip = [&](const char* prefix) {
        size_t n = strlen(prefix);
        if (p.compare(0, n, prefix) == 0) { std::string rest = p.substr(n); while (!rest.empty() && rest[0] == '/') rest.erase(0, 1); return rest; }
        return std::string("\x01");
    };
    std::string rest;
    if (GuestVolume v = split_volume(p); v.key) {
        fs::path modded;
        if (mods_resolve(v.key, v.rest, modded)) {
            logf("mods: %s -> %s", p.c_str(), u8s(modded).c_str());
            return modded;
        }
        if (fs::path spoken = voice_file(v.key, v.rest); !spoken.empty()) return spoken;
        return game_file(v, p);
    }
    if ((rest = strip("/vol/save")) != "\x01") return saves_folder() / u8p(rest);
    if ((rest = strip("/vol/code")) != "\x01") return g_cfg.update_dir / "code" / u8p(rest);
    return g_cfg.user_root / "unmapped" / u8p(p);
}
}

HLE_FUNC(coreinit, FSInit) {}
HLE_FUNC(coreinit, FSShutdown) {}
HLE_FUNC(coreinit, FSAddClient) { RET(0); }
HLE_FUNC(coreinit, FSDelClient) { RET(0); }
HLE_FUNC(coreinit, FSInitCmdBlock) { memset(g_mem + ARG(0), 0, 0xA80); }
HLE_FUNC(coreinit, FSSetCmdPriority) { RET(0); }
HLE_FUNC(coreinit, FSSetStateChangeNotification) {}
HLE_FUNC(coreinit, FSGetLastError) { RET(0); }
HLE_FUNC(coreinit, FSGetLastErrorCodeForViewer) { RET(0); }
HLE_FUNC(coreinit, FSGetVolumeState) { RET(1); }
HLE_FUNC(coreinit, FSGetCwd) {
    const char* cwd = "/vol/content";
    if (ARG(2) && ARG(3)) { strncpy((char*)g_mem + ARG(2), cwd, ARG(3)); }
    RET(0);
}

HLE_FUNC(coreinit, FSOpenFile) {
    std::string path = guest_str(ARG(2)), mode = guest_str(ARG(3), 8);
    boot_note_file(path);
    if (mode.empty()) mode = "r";
    if ((mode[0] != 'r' || mode.find('+') != std::string::npos) && read_only_volume(path)) {
        logf("fs: refused to open %s for writing (%s): game files are read-only", path.c_str(), mode.c_str());
        RET(FS_PERMISSION);
    }
    fs::path host = resolve_guest_path(path);
    int32_t r = open_file(host, mode, ARG(4));
    static const bool log_all = getenv("SHEIKAH_LOG_FS") != nullptr;
    if (g_cfg.trace_hle || log_all || r) logf("fs: open %s (%s) -> %d", path.c_str(), mode.c_str(), r);
    RET(r);
}
HLE_FUNC(coreinit, FSCloseFile) {
    std::lock_guard lk(g_fs_mtx);
    auto it = g_handles.find(ARG(2));
    if (it != g_handles.end()) {
        if (it->second.file) {
            const Handle& h = it->second;
            if (!h.target.empty()) {
                os::write_through(h.file);
            }
            const bool whole = !ferror(h.file);
            fclose(h.file);
            if (!h.target.empty()) {
                std::error_code ec;
                if (whole) ec = put_in_place(h.path, h.target);
                if (!whole || ec) {
                    logf("save: %s could not be written, the one before is kept (%s)", u8s(h.target).c_str(), ec ? ec.message().c_str() : "disk error");
                    overlay_notify(tr("The game could not be saved. Another program may be using the save file."), 8000);
                }
            }
            if (h.writes && (h.target.empty() ? h.path : h.target).filename() == "game_data.sav") saves_note_written();
        }
        if (it->second.map) os::unmap_file(it->second.map, it->second.map_size);
        g_handles.erase(it);
    }
    RET(0);
}
HLE_FUNC(coreinit, FSReadFile) {
    Handle* h = get_handle(ARG(5));
    if (!h || !h->is_file()) RET(FS_NOT_FOUND);
    uint32_t size = ARG(3), count = ARG(4);
    mem_commit(ARG(2), size * count);
    size_t n;
    if (h->map) {
        uint64_t want = (uint64_t)size * count;
        n = (size_t)(h->pos >= h->map_size ? 0 : std::min<uint64_t>(want, h->map_size - h->pos));
        memcpy(g_mem + ARG(2), h->map + h->pos, n);
        h->pos += n;
    } else
        n = fread(g_mem + ARG(2), 1, (size_t)size * count, h->file);
    dirty::note_write(ARG(2), (uint32_t)n);
#ifdef SHEIKAH_LATTE
    if (h->music || h->speech) sheikah_audio_stream_data(g_mem + ARG(2), n, h->speech);
#endif
    if (g_cfg.trace_hle)
        logf("fs: read %s: %u x %u -> %zu bytes at %08X [%08X]", u8s(h->path.filename()).c_str(), size, count, n,
             ARG(2), n >= 4 ? rd32(ARG(2)) : 0);
    RET(size ? (uint32_t)(n / size) : 0);
}
HLE_FUNC(coreinit, FSWriteFile) {
    Handle* h = get_handle(ARG(5));
    if (!h || !h->file) RET(FS_NOT_FOUND);
    uint32_t size = ARG(3), count = ARG(4);
    size_t n = fwrite(g_mem + ARG(2), 1, (size_t)size * count, h->file);
    RET(size ? (uint32_t)(n / size) : 0);
}
HLE_FUNC(coreinit, FSSetPosFile) {
    Handle* h = get_handle(ARG(2));
    if (!h || !h->is_file()) RET(FS_NOT_FOUND);
    if (h->map) h->pos = ARG(3);
    else os::seek_file(h->file, ARG(3));
    RET(0);
}
HLE_FUNC(coreinit, FSFlushFile) {
    if (Handle* h = get_handle(ARG(2)); h && h->file) fflush(h->file);
    RET(0);
}
HLE_FUNC(coreinit, FSGetStatFile) {
    Handle* h = get_handle(ARG(2));
    if (!h) RET(FS_NOT_FOUND);
    if (h->file) fflush(h->file);
    write_stat(ARG(3), h->path);
    RET(0);
}
HLE_FUNC(coreinit, FSGetStat) {
    fs::path p = resolve_guest_path(guest_str(ARG(2)));
    std::error_code ec;
    if (!fs::exists(p, ec)) RET(FS_NOT_FOUND);
    write_stat(ARG(3), p);
    RET(0);
}
HLE_FUNC(coreinit, FSMakeDir) {
    std::error_code ec;
    std::string guest = guest_str(ARG(2));
    if (read_only_volume(guest)) RET(FS_PERMISSION);
    fs::path p = resolve_guest_path(guest);
    if (fs::exists(p, ec)) RET(FS_EXISTS);
    fs::create_directories(p, ec);
    RET(0);
}
HLE_FUNC(coreinit, FSRemove) {
    std::error_code ec;
    std::string guest = guest_str(ARG(2));
    if (read_only_volume(guest)) RET(FS_PERMISSION);
    RET(fs::remove(resolve_guest_path(guest), ec) ? FS_OK : FS_NOT_FOUND);
}

HLE_FUNC(coreinit, FSOpenDir) {
    std::string guest = guest_str(ARG(2));
    RET(open_dir(guest, resolve_guest_path(guest), ARG(3)));
}
HLE_FUNC(coreinit, FSReadDir) {
    Handle* h = get_handle(ARG(2));
    if (!h) RET(FS_NOT_FOUND);
    if (h->dir_pos >= h->dir.size()) RET(FS_END);
    const auto& e = h->dir[h->dir_pos++];
    write_stat(ARG(3), e.path());
    std::string name = u8s(e.path().filename());
    memset(g_mem + ARG(3) + 0x64, 0, 256);
    memcpy(g_mem + ARG(3) + 0x64, name.c_str(), std::min<size_t>(name.size(), 255));
    RET(0);
}
HLE_FUNC(coreinit, FSCloseDir) {
    std::lock_guard lk(g_fs_mtx);
    g_handles.erase(ARG(2));
    RET(0);
}

HLE_FUNC(nn_save, SAVEInit) { RET(0); }
HLE_FUNC(nn_save, SAVEShutdown) { RET(0); }
HLE_FUNC(nn_save, SAVEInitSaveDir) {
    std::error_code ec;
    fs::create_directories(save_path(ARG(0) & 0xFF, ""), ec);
    RET(0);
}
HLE_FUNC(nn_save, SAVEFlushQuota) { RET(0); }
HLE_FUNC(nn_save, SAVEMakeDir) {
    std::error_code ec;
    fs::path p = save_path(ARG(2) & 0xFF, guest_str(ARG(3)));
    if (fs::exists(p, ec)) RET(FS_EXISTS);
    fs::create_directories(p, ec);
    RET(0);
}
HLE_FUNC(nn_save, SAVEOpenDir) { RET(open_dir(std::string(), save_path(ARG(2) & 0xFF, guest_str(ARG(3))), ARG(4))); }
HLE_FUNC(nn_save, SAVEOpenFile) {
    std::string rel = guest_str(ARG(3)), mode = guest_str(ARG(4), 8);
    boot_note_save(rel);
    fs::path host = save_path(ARG(2) & 0xFF, rel);
    if (const fs::path picture = saves_numbered_picture(rel); !picture.empty()) host = picture;
    if (mode.empty() || mode[0] == 'r') host = saves_checkpoint_for(host);
    int32_t r = open_file(host, mode.empty() ? "r" : mode, ARG(5));
#ifdef SHEIKAH_LATTE
    bench_note_save(rel, r == 0);
#endif
    if (!r && (mode.empty() || mode[0] == 'r') && rel.ends_with("game_data.sav")) achievements_save_loaded();
    logf("save: open slot %u %s (%s) -> %d", ARG(2) & 0xFF, rel.c_str(), mode.c_str(), r);
    RET(r);
}
HLE_FUNC(nn_save, SAVERemove) {
    std::error_code ec;
    RET(fs::remove_all(save_path(ARG(2) & 0xFF, guest_str(ARG(3))), ec) ? FS_OK : FS_NOT_FOUND);
}
HLE_FUNC(nn_save, SAVEGetStat) {
    const std::string rel = guest_str(ARG(3));
    fs::path p = save_path(ARG(2) & 0xFF, rel);
    if (const fs::path picture = saves_numbered_picture(rel); !picture.empty()) p = picture;
    std::error_code ec;
    if (!fs::exists(p, ec)) RET(FS_NOT_FOUND);
    write_stat(ARG(4), p);
    RET(0);
}
