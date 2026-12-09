#pragma once
// UPnP IGD port mapping for the host ("UPnP Auto Port-Forward"), a port of the Rust
// coop-proto upnp.rs: SSDP M-SEARCH for an Internet Gateway Device, its description XML for
// the WANIPConnection / WANPPPConnection control URL, then SOAP AddPortMapping,
// GetExternalIPAddress and DeletePortMapping over plain HTTP.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "proto/config.h"

namespace coop::upnp {

struct Gateway {
    std::string location_url;
    std::string control_url;
    std::string service_type;
    std::string local_ip;  // this PC's address on the gateway's network
};

struct Mapping {
    Gateway gateway;
    std::string external_ip;
    uint16_t external_port = 0;
    uint32_t lease_secs = 0;  // 0 = permanent (the router refused a timed lease)
};

// Where discovery looks. Tests point it at a fake gateway on loopback.
struct DiscoverOptions {
    std::string ssdp_addr = "239.255.255.250:1900";
    std::string bind_ip;  // empty = this PC's LAN address
    int timeout_ms = 2500;
};

// This PC's LAN address from the routing table (a "connected" UDP socket; nothing is sent).
std::optional<std::string> detect_local_ipv4(std::string* err = nullptr);
// A warning when the router's external address can't be reached from the internet.
const char* cgnat_or_private_warning(const std::string& ipv4);

std::optional<Gateway> discover_gateway(const DiscoverOptions& opt, std::string* err);
std::optional<std::string> get_external_ip(const Gateway& gw, std::string* err);
// Maps external UDP port -> internal_ip:internal_port. Returns the lease in use: when the
// router answers error 725 (only permanent leases) it retries with 0.
std::optional<uint32_t> add_udp_mapping(const Gateway& gw, uint16_t external_port, const std::string& internal_ip,
                                        uint16_t internal_port, uint32_t lease_secs, const std::string& desc,
                                        std::string* err);
bool remove_udp_mapping(const Gateway& gw, uint16_t external_port, std::string* err);
// Whether the router has a UDP mapping on external_port (GetSpecificPortMappingEntry);
// nullopt when it doesn't answer clearly. Some routers answer DeletePortMapping with OK even
// when nothing was mapped, so this is how a test checks a removal.
std::optional<bool> has_udp_mapping(const Gateway& gw, uint16_t external_port, std::string* err);
// Discover, map the port to this PC, read the external address.
std::optional<Mapping> open_udp_port(uint16_t port, uint32_t lease_secs, const std::string& desc,
                                     const DiscoverOptions& opt, std::string* err);

namespace detail {
struct Url {
    std::string host;
    uint16_t port = 80;
    std::string path;
};
std::optional<Url> parse_http_url(const std::string& url, std::string* err = nullptr);
std::optional<std::string> resolve_url(const std::string& base, const std::string& rel_or_abs);
std::optional<std::string> extract_header(std::string_view headers, std::string_view name);
std::optional<std::string> extract_xml_tag(const std::string& xml, const std::string& tag);
// (service type, absolute control URL) of the best WAN connection service in a description.
std::optional<std::pair<std::string, std::string>> parse_igd_service_xml(const std::string& location_url,
                                                                          const std::string& xml);
std::optional<std::pair<int, std::string>> parse_http_response(const std::string& raw, std::string* err = nullptr);
std::string decode_chunked(std::string_view data);
std::string xml_escape(const std::string& s);
}  // namespace detail

// Keeps the host's mapping in the background so the worker never waits on the router.
// Jobs run in order on one thread: open, renew (every 45 min), close.
class Mapper {
public:
    struct Hooks {
        std::function<void(LogLevel, const std::string&)> log;
        std::function<void(const std::string&)> toast;
    };
    explicit Mapper(Hooks hooks, DiscoverOptions opt = {});
    // Finishes queued jobs first, so a close() just before still removes the mapping.
    ~Mapper();
    Mapper(const Mapper&) = delete;
    Mapper& operator=(const Mapper&) = delete;

    void open(uint16_t port, const std::string& token);
    void close();
    void tick();  // call often; renews a timed lease every 45 minutes
    std::optional<std::string> external() const;  // "ip:port" once mapped
    bool busy() const;

    static constexpr uint32_t kLeaseSecs = 3600;
    static constexpr std::chrono::minutes kRenewEvery{45};

private:
    void post(std::function<void()> job);
    void loop();
    void log(LogLevel lvl, const std::string& msg) const;
    void toast(const std::string& msg) const;

    Hooks hooks_;
    DiscoverOptions opt_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool quit_ = false;
    bool working_ = false;
    bool renew_queued_ = false;
    std::optional<Mapping> map_;
    std::chrono::steady_clock::time_point renewed_{};
    std::thread thread_;
};

}  // namespace coop::upnp
