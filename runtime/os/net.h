#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace net {
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNone = INVALID_SOCKET;
constexpr int kQuiet = 0;
inline bool start() {
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}
inline void shut(Socket s) { closesocket(s); }
inline void own_port(Socket s) {
    BOOL only = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&only, sizeof only);
}
inline void answer_within(Socket s, unsigned ms) {
    DWORD timeout = ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
}
#else
using Socket = int;
constexpr Socket kNone = -1;
#ifdef MSG_NOSIGNAL
constexpr int kQuiet = MSG_NOSIGNAL;
#else
constexpr int kQuiet = 0;
#endif
inline bool start() { return true; }
inline void shut(Socket s) { ::close(s); }
inline void own_port(Socket s) {
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
}
inline void answer_within(Socket s, unsigned ms) {
    timeval tv{(time_t)(ms / 1000), (suseconds_t)(ms % 1000 * 1000)};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}
#endif
}
