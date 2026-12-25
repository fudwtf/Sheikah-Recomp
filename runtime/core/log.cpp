#include "runtime.h"
#include "os/os.h"
#include <chrono>
#include <cstdlib>
#include <mutex>

static FILE* s_log = nullptr;
static std::mutex s_log_mtx;
static auto s_t0 = std::chrono::steady_clock::now();

void log_init(const fs::path& file) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path before = file;
    before.replace_filename("runtime.previous.log");
    fs::rename(file, before, ec);
    s_log = os::open_file(file, "w");
}

static void vlog(const char* prefix, const char* fmt, va_list ap) {
    char buf[4096];
    vsnprintf(buf, sizeof buf, fmt, ap);
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count();
    std::lock_guard lk(s_log_mtx);
    FILE* const screen = s_log ? stdout : stderr;
    fprintf(screen, "[%9.3f] %s%s\n", t, prefix, buf);
    fflush(screen);
    if (s_log) { fprintf(s_log, "[%9.3f] %s%s\n", t, prefix, buf); fflush(s_log); }
}

void logf(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vlog("", fmt, ap); va_end(ap);
}

void fatalf(const char* fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    logf("FATAL: %s", text);
    recover_stop(text);
}
