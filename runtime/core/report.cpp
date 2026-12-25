#include "runtime.h"
#include "menu/ui.h"
#include "os/os.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <thread>
#include <zlib.h>

namespace {
struct Entry { std::string name; uint32_t crc, packed, size, at; };

void put(std::string& o, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) o += (char)(v >> (8 * i));
}

std::string deflated(const std::string& in) {
    z_stream z{};
    if (deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    std::string out(deflateBound(&z, (uLong)in.size()), 0);
    z.next_in = (Bytef*)in.data();
    z.avail_in = (uInt)in.size();
    z.next_out = (Bytef*)out.data();
    z.avail_out = (uInt)out.size();
    deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

std::string without_user(std::string t) {
    const char* own = getenv("USERPROFILE");
    if (!own) own = getenv("HOME");
    if (!own || !*own) return t;
    std::string home = own;
    for (int i = 0; i < 2; i++) {
        for (size_t at = 0; (at = t.find(home, at)) != std::string::npos;) t.replace(at, home.size(), "~");
        std::replace(home.begin(), home.end(), '\\', '/');
    }
    return t;
}
}

std::string sheikah_gpu_name();

std::string system_text() {
    std::string t = "Sheikah Recomp " SHEIKAH_VERSION "\nSystem: " + std::string(os::kName) + "\nGraphics card: " + sheikah_gpu_name() + "\nProcessor: " + os::processor() + ", " +
                    std::to_string(std::thread::hardware_concurrency()) + " threads\nMemory: " + std::to_string(os::memory_total() >> 20) + " MB\n";
    for (auto& m : mods_info())
        if (m.enabled) t += "Mod: " + m.name + " " + m.version + "\n";
    return t;
}

bool problem_report(std::string& said) {
    std::string zip, dir;
    std::vector<Entry> all;
    auto add = [&](const std::string& name, const std::string& data) {
        const std::string packed = deflated(data);
        const Entry e{name, (uint32_t)crc32(0, (const Bytef*)data.data(), (uInt)data.size()), (uint32_t)packed.size(), (uint32_t)data.size(), (uint32_t)zip.size()};
        put(zip, 0x04034b50, 4);
        for (uint32_t v : {20u, 0x800u, 8u, 0u, 0x21u}) put(zip, v, 2);
        for (uint32_t v : {e.crc, e.packed, e.size}) put(zip, v, 4);
        put(zip, (uint32_t)name.size(), 2);
        put(zip, 0, 2);
        zip += name + packed;
        all.push_back(e);
    };
    add("runtime.log", without_user(read_file(g_cfg.user_root / "runtime.log")));
    if (const std::string before = read_file(g_cfg.user_root / "runtime.previous.log"); !before.empty()) add("runtime.previous.log", without_user(before));
    if (const std::string crash = read_file(g_cfg.user_root / "crash.log"); !crash.empty()) add("crash.log", without_user(crash));
    add("settings.ini", without_user(read_file(g_cfg.user_root / "settings.ini")));
    add("system.txt", system_text());
    for (auto& e : all) {
        put(dir, 0x02014b50, 4);
        for (uint32_t v : {20u, 20u, 0x800u, 8u, 0u, 0x21u}) put(dir, v, 2);
        for (uint32_t v : {e.crc, e.packed, e.size}) put(dir, v, 4);
        put(dir, (uint32_t)e.name.size(), 2);
        for (int i = 0; i < 4; i++) put(dir, 0, 2);
        put(dir, 0, 4);
        put(dir, e.at, 4);
        dir += e.name;
    }
    const uint32_t at = (uint32_t)zip.size();
    zip += dir;
    put(zip, 0x06054b50, 4);
    put(zip, 0, 4);
    put(zip, (uint32_t)all.size(), 2);
    put(zip, (uint32_t)all.size(), 2);
    put(zip, (uint32_t)dir.size(), 4);
    put(zip, at, 4);
    put(zip, 0, 2);
    char name[64];
    const time_t t = time(nullptr);
    strftime(name, sizeof name, "problem-report-%Y%m%d-%H%M%S.zip", localtime(&t));
    std::ofstream f(g_cfg.user_root / name, std::ios::binary);
    f.write(zip.data(), (std::streamsize)zip.size());
    f.close();
    said = f ? std::string(name) + " is in the data folder." : "The report could not be written.";
    logf("report: %s", said.c_str());
    return (bool)f;
}
