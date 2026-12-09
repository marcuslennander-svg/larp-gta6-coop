#include "net/upnp.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

namespace coop::upnp {
namespace {

constexpr const char* kSearchTargets[] = {
    "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
    "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
    "urn:schemas-upnp-org:service:WANIPConnection:1",
    "urn:schemas-upnp-org:service:WANPPPConnection:1",
};
constexpr int kHttpTimeoutMs = 3000;
constexpr size_t kMaxHttpBytes = 256 * 1024;

void ensure_wsa() {
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    });
}

void set_err(std::string* err, std::string msg) {
    if (err) *err = std::move(msg);
}

std::string lower(std::string_view s) {
    std::string o(s);
    for (auto& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool iequals(std::string_view a, std::string_view b) { return a.size() == b.size() && lower(a) == lower(b); }

std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string wsa_error(int code) { return "WSA error " + std::to_string(code); }

std::optional<sockaddr_in> ipv4_addr(const std::string& ip, uint16_t port) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) return std::nullopt;
    return sa;
}

std::optional<sockaddr_in> parse_ip_port(const std::string& s) {
    auto colon = s.rfind(':');
    if (colon == std::string::npos) return std::nullopt;
    int port = std::atoi(s.c_str() + colon + 1);
    if (port <= 0 || port > 65535) return std::nullopt;
    return ipv4_addr(s.substr(0, colon), static_cast<uint16_t>(port));
}

struct Socket {
    SOCKET s = INVALID_SOCKET;
    ~Socket() {
        if (s != INVALID_SOCKET) closesocket(s);
    }
};

// One HTTP request on a fresh connection ("Connection: close"); the response is read to EOF.
std::optional<std::pair<int, std::string>> http_exchange(const std::string& host, uint16_t port,
                                                         const std::string& request, std::string* err) {
    ensure_wsa();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        set_err(err, "DNS resolve " + host + ":" + std::to_string(port) + " failed");
        return std::nullopt;
    }
    sockaddr_in to = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);

    Socket sock;
    sock.s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock.s == INVALID_SOCKET) {
        set_err(err, "TCP socket failed: " + wsa_error(WSAGetLastError()));
        return std::nullopt;
    }
    const std::string where = host + ":" + std::to_string(port);
    u_long nb = 1;
    ioctlsocket(sock.s, FIONBIO, &nb);
    if (connect(sock.s, reinterpret_cast<sockaddr*>(&to), sizeof to) != 0) {
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK) {
            set_err(err, "TCP connect " + where + " failed: " + wsa_error(e));
            return std::nullopt;
        }
        fd_set wr, ex;
        FD_ZERO(&wr);
        FD_ZERO(&ex);
        FD_SET(sock.s, &wr);
        FD_SET(sock.s, &ex);
        timeval tv{kHttpTimeoutMs / 1000, (kHttpTimeoutMs % 1000) * 1000};
        if (select(0, nullptr, &wr, &ex, &tv) <= 0 || !FD_ISSET(sock.s, &wr)) {
            set_err(err, "TCP connect " + where + " failed: no answer");
            return std::nullopt;
        }
    }
    nb = 0;
    ioctlsocket(sock.s, FIONBIO, &nb);
    DWORD tmo = kHttpTimeoutMs;
    setsockopt(sock.s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);
    setsockopt(sock.s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tmo), sizeof tmo);

    size_t sent = 0;
    while (sent < request.size()) {
        int n = send(sock.s, request.data() + sent, static_cast<int>(request.size() - sent), 0);
        if (n <= 0) {
            set_err(err, "HTTP write failed: " + wsa_error(WSAGetLastError()));
            return std::nullopt;
        }
        sent += static_cast<size_t>(n);
    }

    std::string raw;
    char tmp[2048];
    for (;;) {
        int n = recv(sock.s, tmp, sizeof tmp, 0);
        if (n > 0) {
            raw.append(tmp, static_cast<size_t>(n));
            if (raw.size() > kMaxHttpBytes) break;
            continue;
        }
        if (n == 0) break;
        int e = WSAGetLastError();
        if (e == WSAEINTR) continue;
        if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) break;
        if (raw.empty()) {
            set_err(err, "HTTP read failed: " + wsa_error(e));
            return std::nullopt;
        }
        break;
    }
    return detail::parse_http_response(raw, err);
}

// A SOAP call on the gateway's control URL; the body on 2xx, else (status, message).
struct SoapError {
    int status = 0;
    std::string msg;
};

std::optional<std::string> soap_action(const Gateway& gw, const std::string& action, const std::string& inner_xml,
                                       SoapError* fail) {
    const std::string envelope =
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body>" +
        inner_xml + "</s:Body></s:Envelope>";
    std::string err;
    auto url = detail::parse_http_url(gw.control_url, &err);
    if (!url) {
        *fail = {0, err};
        return std::nullopt;
    }
    const std::string req = "POST " + url->path + " HTTP/1.1\r\n" + "Host: " + url->host + ":" +
                            std::to_string(url->port) + "\r\n" +
                            "Content-Type: text/xml; charset=\"utf-8\"\r\n" +
                            "Content-Length: " + std::to_string(envelope.size()) + "\r\n" + "SOAPACTION: \"" +
                            gw.service_type + "#" + action + "\"\r\n" + "Connection: close\r\n\r\n" + envelope;
    auto resp = http_exchange(url->host, url->port, req, &err);
    if (!resp) {
        *fail = {0, err};
        return std::nullopt;
    }
    auto& [status, body] = *resp;
    if (status >= 200 && status < 300) return body;
    auto code = detail::extract_xml_tag(body, "errorCode").value_or("");
    auto desc = detail::extract_xml_tag(body, "errorDescription").value_or("");
    if (!code.empty() || !desc.empty()) *fail = {status, "UPnP error " + trim(code) + " (" + trim(desc) + ")"};
    else *fail = {status, body.substr(0, 240)};
    return std::nullopt;
}

std::string http_fail(const char* what, const SoapError& e) {
    return std::string(what) + " failed (HTTP " + std::to_string(e.status) + "): " + e.msg;
}

std::optional<Gateway> fetch_and_parse_gateway(const std::string& location, const std::string& local_ip,
                                               std::string* err) {
    auto url = detail::parse_http_url(location, err);
    if (!url) return std::nullopt;
    const std::string req = "GET " + url->path + " HTTP/1.1\r\n" + "Host: " + url->host + ":" +
                            std::to_string(url->port) + "\r\n" + "Connection: close\r\n" +
                            "User-Agent: larp-coop/0.1\r\n\r\n";
    auto resp = http_exchange(url->host, url->port, req, err);
    if (!resp) return std::nullopt;
    if (resp->first < 200 || resp->first >= 300) {
        set_err(err, "description XML returned HTTP " + std::to_string(resp->first));
        return std::nullopt;
    }
    auto svc = detail::parse_igd_service_xml(location, resp->second);
    if (!svc) {
        set_err(err, "no WANIPConnection/WANPPPConnection service in XML");
        return std::nullopt;
    }
    return Gateway{location, svc->second, svc->first, local_ip};
}

bool is_private(const uint8_t o[4]) {
    return o[0] == 10 || (o[0] == 172 && o[1] >= 16 && o[1] <= 31) || (o[0] == 192 && o[1] == 168);
}

}  // namespace

// ---------------------------------------------------------------------------------------
// Parsing (pure)

namespace detail {

std::optional<Url> parse_http_url(const std::string& url, std::string* err) {
    std::string t = trim(url);
    std::string rest;
    if (t.rfind("http://", 0) == 0 || t.rfind("HTTP://", 0) == 0) {
        rest = t.substr(7);
    } else {
        set_err(err, "unsupported URL scheme: " + t);
        return std::nullopt;
    }
    auto slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    Url u;
    u.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (auto colon = authority.rfind(':'); colon != std::string::npos) {
        const std::string p = authority.substr(colon + 1);
        char* end = nullptr;
        unsigned long v = std::strtoul(p.c_str(), &end, 10);
        if (p.empty() || *end != '\0' || v > 65535) {
            set_err(err, "invalid port in URL: " + t);
            return std::nullopt;
        }
        u.host = authority.substr(0, colon);
        u.port = static_cast<uint16_t>(v);
    } else {
        u.host = authority;
    }
    if (u.host.empty()) {
        set_err(err, "empty host in URL: " + t);
        return std::nullopt;
    }
    return u;
}

std::optional<std::string> resolve_url(const std::string& base, const std::string& rel) {
    if (rel.rfind("http://", 0) == 0 || rel.rfind("https://", 0) == 0) return rel;
    auto b = parse_http_url(base);
    if (!b) return std::nullopt;
    const std::string origin = "http://" + b->host + ":" + std::to_string(b->port);
    if (!rel.empty() && rel[0] == '/') return origin + rel;
    auto idx = b->path.rfind('/');
    const std::string dir = idx == std::string::npos ? "/" : b->path.substr(0, idx + 1);
    return origin + dir + rel;
}

std::optional<std::string> extract_header(std::string_view headers, std::string_view name) {
    size_t pos = 0;
    while (pos <= headers.size()) {
        size_t nl = headers.find('\n', pos);
        std::string_view line = headers.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (auto colon = line.find(':'); colon != std::string_view::npos) {
            if (iequals(trim(line.substr(0, colon)), name)) return trim(line.substr(colon + 1));
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return std::nullopt;
}

// <tag>, <tag ...>, <ns:tag> or <ns:tag ...>, case-insensitive; the text up to its </...tag>.
std::optional<std::string> extract_xml_tag(const std::string& xml, const std::string& tag) {
    const std::string lo = lower(xml), want = lower(tag);
    auto bare = [](std::string_view name) {
        auto c = name.rfind(':');
        return c == std::string_view::npos ? name : name.substr(c + 1);
    };
    size_t from = 0;
    while (true) {
        size_t open = lo.find('<', from);
        if (open == std::string::npos) return std::nullopt;
        size_t gt = lo.find('>', open);
        if (gt == std::string::npos) return std::nullopt;
        const std::string header = trim(std::string_view(lo).substr(open + 1, gt - open - 1));
        const std::string_view token = std::string_view(header).substr(0, header.find_first_of(" \t\r\n"));
        if (bare(token) == want && !header.empty() && header.front() != '/' && header.back() != '/') {
            const size_t start = gt + 1;
            size_t cur = start;
            while (true) {
                size_t cl = lo.find("</", cur);
                if (cl == std::string::npos) return std::nullopt;
                size_t cgt = lo.find('>', cl);
                if (cgt == std::string::npos) return std::nullopt;
                const std::string cname = trim(std::string_view(lo).substr(cl + 2, cgt - cl - 2));
                if (bare(cname) == want) return xml.substr(start, cl - start);
                cur = cgt + 1;
            }
        }
        from = gt + 1;
    }
}

std::optional<std::pair<std::string, std::string>> parse_igd_service_xml(const std::string& location_url,
                                                                          const std::string& xml) {
    std::string base = location_url;
    if (auto ub = extract_xml_tag(xml, "URLBase")) {
        if (auto t = trim(*ub); !t.empty()) base = t;
    }
    const std::string lo = lower(xml);
    size_t cursor = 0;
    int best_prio = 0;
    std::pair<std::string, std::string> best;
    while (true) {
        size_t start = lo.find("<service>", cursor);
        if (start == std::string::npos) break;
        size_t end_tag = lo.find("</service>", start);
        if (end_tag == std::string::npos) break;
        const size_t end = end_tag + std::string_view("</service>").size();
        const std::string block = xml.substr(start, end - start);
        cursor = end;
        auto st = extract_xml_tag(block, "serviceType");
        auto ctrl = extract_xml_tag(block, "controlURL");
        if (!st || !ctrl) continue;
        const std::string s = trim(*st);
        int prio = 0;
        if (iequals(s, "urn:schemas-upnp-org:service:WANIPConnection:2")) prio = 3;
        else if (iequals(s, "urn:schemas-upnp-org:service:WANIPConnection:1")) prio = 2;
        else if (iequals(s, "urn:schemas-upnp-org:service:WANPPPConnection:1")) prio = 1;
        if (!prio || prio <= best_prio) continue;
        if (auto url = resolve_url(base, trim(*ctrl))) {
            best_prio = prio;
            best = {s, *url};
        }
    }
    if (!best_prio) return std::nullopt;
    return best;
}

std::string decode_chunked(std::string_view data) {
    std::string out;
    while (!data.empty()) {
        size_t crlf = data.find("\r\n");
        if (crlf == std::string_view::npos) break;
        std::string size_line(data.substr(0, crlf));
        std::string hex = trim(size_line.substr(0, size_line.find(';')));
        char* end = nullptr;
        unsigned long long len = std::strtoull(hex.c_str(), &end, 16);
        if (hex.empty() || *end != '\0') break;
        data.remove_prefix(crlf + 2);
        if (len == 0 || len > data.size()) break;
        out.append(data.substr(0, static_cast<size_t>(len)));
        data.remove_prefix(static_cast<size_t>(len));
        if (data.substr(0, 2) == "\r\n") data.remove_prefix(2);
    }
    return out;
}

std::optional<std::pair<int, std::string>> parse_http_response(const std::string& raw, std::string* err) {
    size_t sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) {
        set_err(err, "malformed HTTP response (missing header separator)");
        return std::nullopt;
    }
    const std::string_view headers = std::string_view(raw).substr(0, sep);
    const std::string_view body = std::string_view(raw).substr(sep + 4);
    const std::string_view status_line = headers.substr(0, headers.find("\r\n"));
    // second whitespace-separated token
    size_t a = status_line.find(' ');
    int status = -1;
    if (a != std::string_view::npos) {
        while (a < status_line.size() && status_line[a] == ' ') ++a;
        size_t b = status_line.find(' ', a);
        std::string code(status_line.substr(a, b == std::string_view::npos ? std::string_view::npos : b - a));
        char* end = nullptr;
        long v = std::strtol(code.c_str(), &end, 10);
        if (!code.empty() && *end == '\0' && v >= 0 && v <= 65535) status = static_cast<int>(v);
    }
    if (status < 0) {
        set_err(err, "malformed HTTP status line: " + std::string(status_line));
        return std::nullopt;
    }
    const auto te = extract_header(headers, "transfer-encoding");
    const bool chunked = te && lower(*te).find("chunked") != std::string::npos;
    return std::pair{status, chunked ? decode_chunked(body) : std::string(body)};
}

std::string xml_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            case '\'': o += "&apos;"; break;
            default: o += c;
        }
    }
    return o;
}

}  // namespace detail

// ---------------------------------------------------------------------------------------
// Gateway calls

std::optional<std::string> detect_local_ipv4(std::string* err) {
    ensure_wsa();
    Socket s;
    s.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s.s == INVALID_SOCKET) {
        set_err(err, "udp socket failed: " + wsa_error(WSAGetLastError()));
        return std::nullopt;
    }
    auto to = ipv4_addr("8.8.8.8", 80);
    if (connect(s.s, reinterpret_cast<sockaddr*>(&*to), sizeof *to) != 0) {
        to = ipv4_addr("1.1.1.1", 80);
        if (connect(s.s, reinterpret_cast<sockaddr*>(&*to), sizeof *to) != 0) {
            set_err(err, "failed to query local route: " + wsa_error(WSAGetLastError()));
            return std::nullopt;
        }
    }
    sockaddr_in me{};
    int len = sizeof me;
    if (getsockname(s.s, reinterpret_cast<sockaddr*>(&me), &len) != 0) {
        set_err(err, "getsockname failed: " + wsa_error(WSAGetLastError()));
        return std::nullopt;
    }
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &me.sin_addr, buf, sizeof buf);
    const auto* o = reinterpret_cast<const uint8_t*>(&me.sin_addr.s_addr);
    if (me.sin_addr.s_addr == 0 || o[0] == 127) {
        set_err(err, std::string("non-LAN local address detected: ") + buf);
        return std::nullopt;
    }
    return std::string(buf);
}

const char* cgnat_or_private_warning(const std::string& ipv4) {
    uint8_t o[4];
    if (inet_pton(AF_INET, ipv4.c_str(), o) != 1) return "Router reported an external IP that is not IPv4.";
    if (o[0] == 100 && o[1] >= 64 && o[1] <= 127)
        return "CGNAT detected (100.64.0.0/10): your ISP uses carrier-grade NAT, so UPnP ports will not be "
               "reachable from the public internet. Use Tailscale or ZeroTier instead.";
    if (is_private(o))
        return "Double NAT detected (RFC1918 private WAN IP): your router sits behind another modem/router. Put "
               "the ISP modem in bridge mode, forward UDP on both routers, or use Tailscale.";
    if (o[0] == 127 || (o[0] == 169 && o[1] == 254) || (o[0] | o[1] | o[2] | o[3]) == 0)
        return "Non-routable external IP reported by router.";
    return nullptr;
}

std::optional<Gateway> discover_gateway(const DiscoverOptions& opt, std::string* err) {
    ensure_wsa();
    std::string local_ip = opt.bind_ip;
    if (local_ip.empty()) {
        auto ip = detect_local_ipv4(err);
        if (!ip) return std::nullopt;
        local_ip = *ip;
    }
    auto target = parse_ip_port(opt.ssdp_addr);
    if (!target) {
        set_err(err, "bad SSDP address " + opt.ssdp_addr);
        return std::nullopt;
    }
    Socket sock;
    sock.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock.s == INVALID_SOCKET) {
        set_err(err, "SSDP socket failed: " + wsa_error(WSAGetLastError()));
        return std::nullopt;
    }
    // ICMP "port unreachable" would otherwise end every later recvfrom with WSAECONNRESET.
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(sock.s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
    auto bind_at = ipv4_addr(local_ip, 0);
    if (!bind_at || bind(sock.s, reinterpret_cast<sockaddr*>(&*bind_at), sizeof *bind_at) != 0) {
        sockaddr_in any{};
        any.sin_family = AF_INET;
        if (bind(sock.s, reinterpret_cast<sockaddr*>(&any), sizeof any) != 0) {
            set_err(err, "SSDP bind failed: " + wsa_error(WSAGetLastError()));
            return std::nullopt;
        }
    }
    for (const char* st : kSearchTargets) {
        const std::string req = "M-SEARCH * HTTP/1.1\r\nHOST: " + opt.ssdp_addr +
                                "\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " + st +
                                "\r\nUSER-AGENT: larp-coop/0.1\r\n\r\n";
        sendto(sock.s, req.data(), static_cast<int>(req.size()), 0, reinterpret_cast<sockaddr*>(&*target),
               sizeof *target);
    }

    using SClock = std::chrono::steady_clock;
    const auto deadline = SClock::now() + std::chrono::milliseconds(opt.timeout_ms);
    std::vector<std::string> seen;
    std::string last_err = "no UPnP Internet Gateway Device responded on LAN (is UPnP enabled in router settings?)";
    char buf[4096];
    while (SClock::now() < deadline) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - SClock::now()).count();
        const long wait_ms = static_cast<long>(std::clamp<long long>(left, 1, 250));
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(sock.s, &rd);
        timeval tv{wait_ms / 1000, (wait_ms % 1000) * 1000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        int n = recvfrom(sock.s, buf, sizeof buf, 0, nullptr, nullptr);
        if (n <= 0) {
            int e = WSAGetLastError();
            if (e == WSAECONNRESET || e == WSAEWOULDBLOCK || e == WSAETIMEDOUT || e == WSAEMSGSIZE || e == WSAEINTR)
                continue;
            set_err(err, "SSDP recv failed: " + wsa_error(e));
            return std::nullopt;
        }
        auto location = detail::extract_header(std::string_view(buf, static_cast<size_t>(n)), "location");
        if (!location) continue;
        if (std::any_of(seen.begin(), seen.end(), [&](const std::string& s) { return iequals(s, *location); }))
            continue;
        seen.push_back(*location);
        std::string e;
        if (auto gw = fetch_and_parse_gateway(*location, local_ip, &e)) return gw;
        last_err = "gateway " + *location + " skipped: " + e;
    }
    set_err(err, last_err);
    return std::nullopt;
}

std::optional<std::string> get_external_ip(const Gateway& gw, std::string* err) {
    SoapError f;
    auto xml = soap_action(
        gw, "GetExternalIPAddress",
        "<u:GetExternalIPAddress xmlns:u=\"" + gw.service_type + "\"></u:GetExternalIPAddress>", &f);
    if (!xml) {
        set_err(err, http_fail("GetExternalIPAddress", f));
        return std::nullopt;
    }
    auto ip = detail::extract_xml_tag(*xml, "NewExternalIPAddress");
    if (!ip) {
        set_err(err, "router response missing <NewExternalIPAddress>");
        return std::nullopt;
    }
    std::string t = trim(*ip);
    in_addr a{};
    if (inet_pton(AF_INET, t.c_str(), &a) != 1) {
        set_err(err, "invalid external IP '" + t + "'");
        return std::nullopt;
    }
    return t;
}

namespace {
std::optional<std::string> add_once(const Gateway& gw, uint16_t ext, const std::string& ip, uint16_t in_port,
                                    uint32_t lease, const std::string& desc, SoapError* f) {
    const std::string body = "<u:AddPortMapping xmlns:u=\"" + gw.service_type + "\">" +
                             "<NewRemoteHost></NewRemoteHost>" +
                             "<NewExternalPort>" + std::to_string(ext) + "</NewExternalPort>" +
                             "<NewProtocol>UDP</NewProtocol>" +
                             "<NewInternalPort>" + std::to_string(in_port) + "</NewInternalPort>" +
                             "<NewInternalClient>" + ip + "</NewInternalClient>" +
                             "<NewEnabled>1</NewEnabled>" +
                             "<NewPortMappingDescription>" + detail::xml_escape(desc) +
                             "</NewPortMappingDescription>" +
                             "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>" +
                             "</u:AddPortMapping>";
    return soap_action(gw, "AddPortMapping", body, f);
}
}  // namespace

std::optional<uint32_t> add_udp_mapping(const Gateway& gw, uint16_t external_port, const std::string& internal_ip,
                                        uint16_t internal_port, uint32_t lease_secs, const std::string& desc,
                                        std::string* err) {
    SoapError f;
    if (add_once(gw, external_port, internal_ip, internal_port, lease_secs, desc, &f)) return lease_secs;
    if (lease_secs != 0 && f.msg.find("725") != std::string::npos) {
        SoapError f2;
        if (add_once(gw, external_port, internal_ip, internal_port, 0, desc, &f2)) return 0u;
        set_err(err, http_fail("AddPortMapping (lease=0 retry)", f2));
        return std::nullopt;
    }
    set_err(err, http_fail("AddPortMapping", f));
    return std::nullopt;
}

bool remove_udp_mapping(const Gateway& gw, uint16_t external_port, std::string* err) {
    const std::string body = "<u:DeletePortMapping xmlns:u=\"" + gw.service_type + "\">" +
                             "<NewRemoteHost></NewRemoteHost>" +
                             "<NewExternalPort>" + std::to_string(external_port) + "</NewExternalPort>" +
                             "<NewProtocol>UDP</NewProtocol>" + "</u:DeletePortMapping>";
    SoapError f;
    if (soap_action(gw, "DeletePortMapping", body, &f)) return true;
    set_err(err, http_fail("DeletePortMapping", f));
    return false;
}

std::optional<bool> has_udp_mapping(const Gateway& gw, uint16_t external_port, std::string* err) {
    const std::string body = "<u:GetSpecificPortMappingEntry xmlns:u=\"" + gw.service_type + "\">" +
                             "<NewRemoteHost></NewRemoteHost>" +
                             "<NewExternalPort>" + std::to_string(external_port) + "</NewExternalPort>" +
                             "<NewProtocol>UDP</NewProtocol>" + "</u:GetSpecificPortMappingEntry>";
    SoapError f;
    if (soap_action(gw, "GetSpecificPortMappingEntry", body, &f)) return true;
    if (f.msg.find("UPnP error 714 ") == 0) return false;  // NoSuchEntryInArray
    set_err(err, http_fail("GetSpecificPortMappingEntry", f));
    return std::nullopt;
}
std::optional<Mapping> open_udp_port(uint16_t port, uint32_t lease_secs, const std::string& desc,
                                     const DiscoverOptions& opt, std::string* err) {
    auto gw = discover_gateway(opt, err);
    if (!gw) return std::nullopt;
    auto lease = add_udp_mapping(*gw, port, gw->local_ip, port, lease_secs, desc, err);
    if (!lease) return std::nullopt;
    auto ext = get_external_ip(*gw, err);
    if (!ext) {
        if (err && err->find("UPnP error 501") != std::string::npos)
            *err += " - the router opened the port but won't say its internet address; routers often do "
                    "that when they sit behind another router or the ISP's CGNAT, and then the port can't be "
                    "reached from the internet (removed it again)";
        // Don't leave a mapping behind that nobody will renew or remove.
        remove_udp_mapping(*gw, port, nullptr);
        return std::nullopt;
    }
    return Mapping{*gw, *ext, port, *lease};
}

// ---------------------------------------------------------------------------------------
// Mapper

Mapper::Mapper(Hooks hooks, DiscoverOptions opt) : hooks_(std::move(hooks)), opt_(std::move(opt)) {}

Mapper::~Mapper() {
    {
        std::lock_guard lk(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Mapper::log(LogLevel lvl, const std::string& msg) const {
    if (hooks_.log) hooks_.log(lvl, msg);
}

void Mapper::toast(const std::string& msg) const {
    if (hooks_.toast) hooks_.toast(msg);
}

void Mapper::post(std::function<void()> job) {
    {
        std::lock_guard lk(mu_);
        jobs_.push_back(std::move(job));
        if (!thread_.joinable()) thread_ = std::thread([this] { loop(); });
    }
    cv_.notify_all();
}

void Mapper::loop() {
    std::unique_lock lk(mu_);
    while (true) {
        cv_.wait(lk, [this] { return quit_ || !jobs_.empty(); });
        if (jobs_.empty()) return;  // quit and nothing left to do
        auto job = std::move(jobs_.front());
        jobs_.pop_front();
        working_ = true;
        lk.unlock();
        job();
        lk.lock();
        working_ = false;
    }
}

void Mapper::open(uint16_t port, const std::string& token) {
    post([this, port, token] {
        {
            std::lock_guard lk(mu_);
            if (map_ && map_->external_port == port) return;
        }
        log(LogLevel::Info, "Mapping UPnP UDP " + std::to_string(port) + "...");
        std::string err;
        auto m = open_udp_port(port, kLeaseSecs, "larp-coop", opt_, &err);
        if (!m) {
            log(LogLevel::Warn, "UPnP failed: " + err + " (LAN/Tailscale/bot still work)");
            toast("Hosting locally on UDP " + std::to_string(port));
            return;
        }
        const std::string ext = m->external_ip + ":" + std::to_string(m->external_port);
        log(LogLevel::Info, "UPnP READY: " + ext + " -> " + m->gateway.local_ip + ":" + std::to_string(port) +
                                " (lease=" + std::to_string(m->lease_secs) + "s)");
        log(LogLevel::Info, "SHARE WITH FRIEND -> host = " + ext + " | token = " + token);
        if (const char* w = cgnat_or_private_warning(m->external_ip)) log(LogLevel::Warn, w);
        toast("Hosting live! UPnP " + ext);
        std::lock_guard lk(mu_);
        map_ = std::move(*m);
        renewed_ = std::chrono::steady_clock::now();
    });
}

void Mapper::close() {
    post([this] {
        std::optional<Mapping> m;
        {
            std::lock_guard lk(mu_);
            m = std::exchange(map_, std::nullopt);
        }
        if (!m) return;
        std::string err;
        if (remove_udp_mapping(m->gateway, m->external_port, &err))
            log(LogLevel::Info, "Removed UPnP mapping on UDP " + std::to_string(m->external_port));
        else
            log(LogLevel::Warn, "Removing the UPnP mapping on UDP " + std::to_string(m->external_port) +
                                    " failed: " + err + " (the router drops it when the lease ends)");
    });
}

void Mapper::tick() {
    {
        std::lock_guard lk(mu_);
        if (!map_ || map_->lease_secs == 0 || renew_queued_) return;
        if (std::chrono::steady_clock::now() - renewed_ < kRenewEvery) return;
        renew_queued_ = true;
    }
    post([this] {
        std::optional<Mapping> m;
        {
            std::lock_guard lk(mu_);
            renew_queued_ = false;
            m = map_;
        }
        if (!m) return;
        std::string err;
        auto lease = add_udp_mapping(m->gateway, m->external_port, m->gateway.local_ip, m->external_port,
                                     m->lease_secs, "larp-coop", &err);
        std::lock_guard lk(mu_);
        renewed_ = std::chrono::steady_clock::now();  // a failed renewal is retried after the next interval, as in Rust
        if (!lease) {
            log(LogLevel::Warn, "UPnP lease renewal failed: " + err);
        } else if (map_ && map_->external_port == m->external_port) {
            map_->lease_secs = *lease;
        }
    });
}

std::optional<std::string> Mapper::external() const {
    std::lock_guard lk(mu_);
    if (!map_) return std::nullopt;
    return map_->external_ip + ":" + std::to_string(map_->external_port);
}

bool Mapper::busy() const {
    std::lock_guard lk(mu_);
    return working_ || !jobs_.empty();
}

}  // namespace coop::upnp
