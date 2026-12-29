#include "runtime.h"
#include "game/achievements.h"

#include <chrono>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {
using namespace std::chrono_literals;

constexpr size_t kMostWaiting = 4096;

std::mutex g_mtx;
std::deque<std::string> g_waiting;
std::vector<std::string> g_told;

std::string_view without_frame(std::string_view line) { return line.substr(0, line.find(",\"frame\"")); }

void remember(const std::string& line) {
    if (line.find("\"save_loaded\"") != std::string::npos) return;
    for (const std::string& old : g_told)
        if (without_frame(old) == without_frame(line)) return;
    g_told.push_back(line);
}

#ifdef _WIN32
class Line {
public:
    ~Line() { close(); }

    static std::wstring address() {
        wchar_t name[512];
        const DWORD n = GetEnvironmentVariableW(L"RL_SESSION", name, 512);
        return n && n < 512 ? std::wstring(name, n) : std::wstring();
    }

    bool open() {
        const std::wstring name = address();
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(name.c_str(), 500))
            pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        return pipe != INVALID_HANDLE_VALUE;
    }

    bool write(const std::string& text) {
        for (size_t at = 0; at < text.size();) {
            DWORD n = 0;
            if (!WriteFile(pipe, text.data() + at, (DWORD)(text.size() - at), &n, nullptr) || !n) return false;
            at += n;
        }
        return true;
    }

    bool drain() {
        char scrap[4096];
        for (DWORD there = 0, n = 0;;) {
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &there, nullptr)) return false;
            if (!there) return true;
            if (!ReadFile(pipe, scrap, std::min<DWORD>(there, sizeof scrap), &n, nullptr)) return false;
        }
    }

    void close() {
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE pipe = INVALID_HANDLE_VALUE;
};
#else
class Line {
public:
    ~Line() { close(); }

    static std::string address() {
        const char* e = getenv("RL_SESSION");
        return e && strlen(e) < sizeof(sockaddr_un::sun_path) ? e : "";
    }

    bool open() {
        sockaddr_un to{};
        to.sun_family = AF_UNIX;
        strcpy(to.sun_path, address().c_str());
        at = socket(AF_UNIX, SOCK_STREAM, 0);
        if (at < 0) return false;
        fcntl(at, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
        const int on = 1;
        setsockopt(at, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
        if (!connect(at, (sockaddr*)&to, sizeof to)) return true;
        close();
        return false;
    }

    bool write(const std::string& text) {
#ifdef MSG_NOSIGNAL
        constexpr int quiet = MSG_NOSIGNAL;
#else
        constexpr int quiet = 0;
#endif
        for (size_t done = 0; done < text.size();) {
            const ssize_t n = send(at, text.data() + done, text.size() - done, quiet);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            done += (size_t)n;
        }
        return true;
    }

    bool drain() {
        char scrap[4096];
        for (;;) {
            const ssize_t n = recv(at, scrap, sizeof scrap, MSG_DONTWAIT);
            if (n > 0 || (n < 0 && errno == EINTR)) continue;
            return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        }
    }

    void close() {
        if (at >= 0) ::close(at);
        at = -1;
    }

private:
    int at = -1;
};
#endif

bool send_waiting(Line& line) {
    for (;;) {
        std::string next;
        {
            std::lock_guard lk(g_mtx);
            if (g_waiting.empty()) return true;
            next = g_waiting.front();
        }
        if (!line.write(next + "\n")) return false;
        std::lock_guard lk(g_mtx);
        remember(next);
        g_waiting.pop_front();
    }
}

void talk() {
    const std::string hello = R"({"t":"hello","sdk":1,"console":"","memory":false,"game":"sheikah-recomp","version":")" SHEIKAH_VERSION R"("})";
    bool told = false;
    for (;; std::this_thread::sleep_for(2s)) {
        Line line;
        if (!line.open() || !line.write(hello + "\n")) continue;
        if (!told) logf("achievements: connected to RecompLauncher");
        if (told) {
            std::lock_guard lk(g_mtx);
            g_waiting.insert(g_waiting.begin(), g_told.begin(), g_told.end());
        }
        told = true;
        while (line.drain() && send_waiting(line)) std::this_thread::sleep_for(50ms);
    }
}
}

bool launcher_line_open() {
    static const bool on = [] {
        if (Line::address().empty()) return false;
        std::thread(talk).detach();
        return true;
    }();
    return on;
}

void launcher_line_send(std::string line) {
    if (!launcher_line_open()) return;
    std::lock_guard lk(g_mtx);
    if (g_waiting.size() < kMostWaiting) g_waiting.push_back(std::move(line));
}
