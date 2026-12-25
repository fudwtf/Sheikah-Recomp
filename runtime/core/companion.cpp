#include "runtime.h"
#include "menu/ui.h"

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "os/net.h"

std::string console_json(const std::string& line);

namespace {
std::atomic<bool> g_running{false};

void serve() {
    if (!net::start()) { g_running = false; return; }
    const int port = settings().companion_port;
    const net::Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    net::own_port(s);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (sockaddr*)&a, sizeof a) || listen(s, 8)) {
        logf("companion: port %d is taken", port);
        overlay_notify("Companion apps cannot connect: port " + std::to_string(port) + " is in use", 5000);
        net::shut(s);
        settings().companion = false;
        g_running = false;
        return;
    }
    logf("companion: 127.0.0.1:%d", port);
    struct Client { net::Socket s; std::string in; bool first = true; };
    std::vector<Client> clients;
    while (settings().companion && settings().companion_port == port) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        net::Socket most = s;
        for (auto& c : clients) {
            FD_SET(c.s, &r);
            most = std::max(most, c.s);
        }
        timeval t{0, 250000};
        if (select((int)most + 1, &r, nullptr, nullptr, &t) <= 0) continue;
        if (FD_ISSET(s, &r)) {
            const net::Socket c = accept(s, nullptr, nullptr);
            if (c != net::kNone && clients.size() < 16) clients.push_back({c, {}});
            else if (c != net::kNone) net::shut(c);
        }
        for (size_t i = 0; i < clients.size();) {
            Client& c = clients[i];
            bool keep = true;
            if (FD_ISSET(c.s, &r)) {
                char b[1024];
                const int n = recv(c.s, b, sizeof b, 0);
                keep = n > 0 && c.in.size() + n < 8192;
                if (keep) c.in.append(b, n);
                for (size_t e; keep && (e = c.in.find('\n')) != std::string::npos;) {
                    std::string line = c.in.substr(0, e);
                    c.in.erase(0, e + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (c.first && line.find(" HTTP/") != std::string::npos) { keep = false; break; }
                    c.first = false;
                    const std::string out = console_json(line) + "\n";
                    keep = send(c.s, out.data(), (int)out.size(), net::kQuiet) == (int)out.size();
                }
            }
            if (keep) i++;
            else {
                net::shut(c.s);
                clients.erase(clients.begin() + i);
            }
        }
    }
    for (auto& c : clients) net::shut(c.s);
    net::shut(s);
    logf("companion: off");
    g_running = false;
}
}

void companion_tick() {
    if (settings().companion && !g_running.exchange(true)) std::thread(serve).detach();
}
