#include "net/udp.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#include <mutex>

namespace coop::net {
namespace {

void ensure_wsa() {
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    });
}

sockaddr_in to_sa(const Addr& a) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = a.ip;
    sa.sin_port = htons(a.port);
    return sa;
}

}  // namespace

std::optional<Addr> resolve(const std::string& host_port) {
    ensure_wsa();
    auto colon = host_port.rfind(':');
    if (colon == std::string::npos || colon == 0) return std::nullopt;
    std::string host = host_port.substr(0, colon), port = host_port.substr(colon + 1);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return std::nullopt;
    auto* sa = reinterpret_cast<sockaddr_in*>(res->ai_addr);
    Addr a{sa->sin_addr.s_addr, ntohs(sa->sin_port)};
    freeaddrinfo(res);
    if (a.port == 0) return std::nullopt;
    return a;
}

UdpSocket::~UdpSocket() {
    if (valid()) closesocket(static_cast<SOCKET>(sock_));
}

UdpSocket::UdpSocket(UdpSocket&& o) noexcept : sock_(o.sock_) { o.sock_ = ~uintptr_t(0); }

UdpSocket& UdpSocket::operator=(UdpSocket&& o) noexcept {
    if (this != &o) {
        if (valid()) closesocket(static_cast<SOCKET>(sock_));
        sock_ = o.sock_;
        o.sock_ = ~uintptr_t(0);
    }
    return *this;
}

std::optional<UdpSocket> UdpSocket::bind(uint16_t port, std::string* error, uint32_t ip) {
    ensure_wsa();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        if (error) *error = "socket() failed: " + std::to_string(WSAGetLastError());
        return std::nullopt;
    }
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = ip;
    sa.sin_port = htons(port);
    if (::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) {
        if (error) *error = "bind(" + std::to_string(port) + ") failed: " + std::to_string(WSAGetLastError());
        closesocket(s);
        return std::nullopt;
    }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    // Don't let ICMP port-unreachable replies break recvfrom on this socket.
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
    UdpSocket u;
    u.sock_ = static_cast<uintptr_t>(s);
    return u;
}

bool UdpSocket::send_to(std::span<const uint8_t> data, const Addr& to) {
    if (!valid()) return false;
    auto sa = to_sa(to);
    int n = sendto(static_cast<SOCKET>(sock_), reinterpret_cast<const char*>(data.data()),
                   static_cast<int>(data.size()), 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
    return n == static_cast<int>(data.size());
}

std::optional<std::pair<size_t, Addr>> UdpSocket::recv_from(std::span<uint8_t> buf) {
    if (!valid()) return std::nullopt;
    for (int tries = 0; tries < 8; ++tries) {
        sockaddr_in sa{};
        int len = sizeof sa;
        int n = recvfrom(static_cast<SOCKET>(sock_), reinterpret_cast<char*>(buf.data()),
                         static_cast<int>(buf.size()), 0, reinterpret_cast<sockaddr*>(&sa), &len);
        if (n >= 0) return std::pair{static_cast<size_t>(n), Addr{sa.sin_addr.s_addr, ntohs(sa.sin_port)}};
        int e = WSAGetLastError();
        if (e == WSAECONNRESET || e == WSAEMSGSIZE) continue;  // skip and read the next one
        return std::nullopt;                                    // WSAEWOULDBLOCK or a real error
    }
    return std::nullopt;
}

bool UdpSocket::wait_readable(int timeout_ms) {
    if (!valid()) return false;
    WSAPOLLFD p{static_cast<SOCKET>(sock_), POLLRDNORM, 0};
    return WSAPoll(&p, 1, timeout_ms) > 0 && (p.revents & POLLRDNORM);
}

uint16_t UdpSocket::local_port() const {
    sockaddr_in sa{};
    int len = sizeof sa;
    if (!valid() || getsockname(static_cast<SOCKET>(sock_), reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

}  // namespace coop::net
