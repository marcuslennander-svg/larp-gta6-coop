#pragma once
// IPv4 endpoint, header-only so the session logic stays free of Winsock.
#include <cstdint>
#include <cstdio>
#include <string>

namespace coop::net {

struct Addr {
    uint32_t ip = 0;     // network byte order
    uint16_t port = 0;   // host byte order
    bool operator==(const Addr&) const = default;
    std::string str() const {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%u.%u.%u.%u:%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF,
                      (ip >> 24) & 0xFF, port);
        return buf;
    }
};

}  // namespace coop::net
