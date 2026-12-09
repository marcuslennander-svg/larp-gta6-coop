#pragma once
// Minimal non-blocking IPv4 UDP socket (Winsock).
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "net/addr.h"

namespace coop::net {

// "host:port" (IPv4 literal or DNS name) -> address; nullopt if it doesn't resolve.
std::optional<Addr> resolve(const std::string& host_port);

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& o) noexcept;
    UdpSocket& operator=(UdpSocket&& o) noexcept;

    // Binds ip:port (ip in network order, 0 = all interfaces; port 0 = any free port),
    // non-blocking. Error text on failure.
    static std::optional<UdpSocket> bind(uint16_t port, std::string* error = nullptr, uint32_t ip = 0);

    bool send_to(std::span<const uint8_t> data, const Addr& to);
    // One datagram, or nullopt when nothing is waiting. ICMP "port unreachable" resets
    // (WSAECONNRESET) are skipped like the Rust mod did.
    std::optional<std::pair<size_t, Addr>> recv_from(std::span<uint8_t> buf);
    // Waits up to timeout_ms for a datagram to arrive (0 = just check).
    bool wait_readable(int timeout_ms);
    uint16_t local_port() const;
    bool valid() const { return sock_ != ~uintptr_t(0); }
    uintptr_t handle() const { return sock_; }  // SOCKET

private:
    uintptr_t sock_ = ~uintptr_t(0);
};

}  // namespace coop::net
