// UPnP: the Rust upnp.rs tests, plus a full open/close against a fake gateway on loopback.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/upnp.h"
#include "test.h"

using namespace coop::upnp;
using namespace coop::upnp::detail;

TEST(upnp_parses_igd_description_with_relative_control_url) {
    const std::string xml = R"(
<root>
  <device>
    <serviceList>
      <service>
        <serviceType>urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1</serviceType>
        <controlURL>/ctl/CmnIfCfg</controlURL>
      </service>
      <service>
        <serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>
        <controlURL>/ctl/IPConn</controlURL>
      </service>
    </serviceList>
  </device>
</root>)";
    auto r = parse_igd_service_xml("http://192.168.1.1:5000/rootDesc.xml", xml);
    CHECK(r.has_value());
    CHECK_EQ(r->first, std::string("urn:schemas-upnp-org:service:WANIPConnection:1"));
    CHECK_EQ(r->second, std::string("http://192.168.1.1:5000/ctl/IPConn"));
}

TEST(upnp_prefers_wanip2_and_honours_urlbase) {
    const std::string xml =
        "<root><URLBase>http://10.0.0.1:49000/</URLBase><device><serviceList>"
        "<service><serviceType>urn:schemas-upnp-org:service:WANPPPConnection:1</serviceType>"
        "<controlURL>ppp</controlURL></service>"
        "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:2</serviceType>"
        "<controlURL>upnp/control/ip2</controlURL></service>"
        "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
        "<controlURL>/ip1</controlURL></service>"
        "</serviceList></device></root>";
    auto r = parse_igd_service_xml("http://10.0.0.1:1900/desc.xml", xml);
    CHECK(r.has_value());
    CHECK_EQ(r->first, std::string("urn:schemas-upnp-org:service:WANIPConnection:2"));
    CHECK_EQ(r->second, std::string("http://10.0.0.1:49000/upnp/control/ip2"));
    CHECK(!parse_igd_service_xml("http://10.0.0.1/", "<root><service><serviceType>x</serviceType>"
                                                    "<controlURL>/a</controlURL></service></root>"));
}

TEST(upnp_extracts_namespaced_soap_tags) {
    const std::string resp =
        "<s:Envelope><s:Body><u:GetExternalIPAddressResponse><NewExternalIPAddress>198.51.100.25"
        "</NewExternalIPAddress></u:GetExternalIPAddressResponse></s:Body></s:Envelope>";
    CHECK_EQ(extract_xml_tag(resp, "NewExternalIPAddress").value_or(""), std::string("198.51.100.25"));
    CHECK_EQ(extract_xml_tag("<a:ErrorCode>725</a:ErrorCode>", "errorcode").value_or(""), std::string("725"));
    CHECK(!extract_xml_tag("<empty/>", "empty"));
}

TEST(upnp_decodes_chunked_http_body) {
    const std::string raw =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
    auto r = parse_http_response(raw);
    CHECK(r.has_value());
    CHECK_EQ(r->first, 200);
    CHECK_EQ(r->second, std::string("hello world"));
    CHECK(!parse_http_response("HTTP/1.1 200 OK\r\n"));
    CHECK(!parse_http_response("garbage\r\n\r\n"));
}

TEST(upnp_detects_cgnat_and_private_ips) {
    CHECK(cgnat_or_private_warning("100.64.1.5") != nullptr);
    CHECK(cgnat_or_private_warning("192.168.0.10") != nullptr);
    CHECK(cgnat_or_private_warning("172.20.0.1") != nullptr);
    CHECK(cgnat_or_private_warning("198.51.100.7") == nullptr);
}

TEST(upnp_urls_and_headers) {
    auto u = parse_http_url("http://192.168.1.1:5000/rootDesc.xml");
    CHECK(u && u->host == "192.168.1.1" && u->port == 5000 && u->path == "/rootDesc.xml");
    auto d = parse_http_url("http://router.lan");
    CHECK(d && d->port == 80 && d->path == "/");
    CHECK(!parse_http_url("https://x/"));
    CHECK(!parse_http_url("http://x:99999/"));
    CHECK_EQ(resolve_url("http://1.2.3.4:80/a/b/desc.xml", "ctl").value_or(""), std::string("http://1.2.3.4:80/a/b/ctl"));
    CHECK_EQ(resolve_url("http://1.2.3.4/x", "http://5.6.7.8/y").value_or(""), std::string("http://5.6.7.8/y"));
    CHECK_EQ(extract_header("HTTP/1.1 200 OK\r\nCACHE: x\r\nLocation: http://a/b\r\n", "LOCATION").value_or(""),
             std::string("http://a/b"));
    CHECK_EQ(xml_escape("a<b>&\"'"), std::string("a&lt;b&gt;&amp;&quot;&apos;"));
}

// ---------------------------------------------------------------------------------------
// Fake gateway on 127.0.0.1: answers M-SEARCH, serves a description, and handles the SOAP
// calls. AddPortMapping with a timed lease answers error 725 to exercise the lease=0 retry.

namespace {

struct FakeIgd {
    SOCKET udp = INVALID_SOCKET, tcp = INVALID_SOCKET;
    uint16_t udp_port = 0, tcp_port = 0;
    std::atomic<bool> stop{false};
    std::thread t_udp, t_tcp;
    std::mutex mu;
    std::vector<std::string> actions;  // SOAP action + body
    int searches = 0;

    static uint16_t bound_port(SOCKET s) {
        sockaddr_in a{};
        int len = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
        return ntohs(a.sin_port);
    }

    bool start() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        sockaddr_in lo{};
        lo.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &lo.sin_addr);
        udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (bind(udp, reinterpret_cast<sockaddr*>(&lo), sizeof lo) != 0) return false;
        if (bind(tcp, reinterpret_cast<sockaddr*>(&lo), sizeof lo) != 0 || listen(tcp, 8) != 0) return false;
        udp_port = bound_port(udp);
        tcp_port = bound_port(tcp);
        t_udp = std::thread([this] { serve_udp(); });
        t_tcp = std::thread([this] { serve_tcp(); });
        return true;
    }

    ~FakeIgd() {
        stop = true;
        closesocket(udp);
        closesocket(tcp);
        if (t_udp.joinable()) t_udp.join();
        if (t_tcp.joinable()) t_tcp.join();
    }

    void serve_udp() {
        char buf[2048];
        while (!stop) {
            sockaddr_in from{};
            int len = sizeof from;
            int n = recvfrom(udp, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n <= 0) {
                if (stop) return;
                continue;
            }
            if (std::string(buf, static_cast<size_t>(n)).rfind("M-SEARCH", 0) != 0) continue;
            {
                std::lock_guard lk(mu);
                ++searches;
            }
            const std::string reply = "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: upnp:rootdevice\r\n"
                                      "Location: http://127.0.0.1:" +
                                      std::to_string(tcp_port) + "/igd/rootDesc.xml\r\n\r\n";
            sendto(udp, reply.data(), static_cast<int>(reply.size()), 0, reinterpret_cast<sockaddr*>(&from), len);
        }
    }

    static void send_all(SOCKET c, const std::string& s) {
        size_t off = 0;
        while (off < s.size()) {
            int n = send(c, s.data() + off, static_cast<int>(s.size() - off), 0);
            if (n <= 0) return;
            off += static_cast<size_t>(n);
        }
    }

    void serve_tcp() {
        while (!stop) {
            SOCKET c = accept(tcp, nullptr, nullptr);
            if (c == INVALID_SOCKET) {
                if (stop) return;
                continue;
            }
            std::string req;
            char buf[4096];
            size_t want = std::string::npos;
            while (true) {
                int n = recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                req.append(buf, static_cast<size_t>(n));
                size_t sep = req.find("\r\n\r\n");
                if (sep == std::string::npos) continue;
                if (want == std::string::npos) {
                    size_t cl = req.find("Content-Length: ");
                    want = sep + 4 + (cl != std::string::npos && cl < sep ? std::stoul(req.substr(cl + 16)) : 0);
                }
                if (req.size() >= want) break;
            }
            send_all(c, respond(req));
            shutdown(c, SD_SEND);
            closesocket(c);
        }
    }

    std::string respond(const std::string& req) {
        auto ok = [](const std::string& body) {
            return "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: " + std::to_string(body.size()) +
                   "\r\n\r\n" + body;
        };
        if (req.rfind("GET /igd/rootDesc.xml", 0) == 0) {
            return ok(
                "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device><serviceList>"
                "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                "<controlURL>ctl/IPConn</controlURL></service></serviceList></device></root>");
        }
        const size_t body_at = req.find("\r\n\r\n");
        const std::string body = body_at == std::string::npos ? "" : req.substr(body_at + 4);
        const size_t sa = req.find("SOAPACTION: \"urn:schemas-upnp-org:service:WANIPConnection:1#");
        if (req.rfind("POST /igd/ctl/IPConn ", 0) != 0 || sa == std::string::npos)
            return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        const size_t name_at = sa + std::string("SOAPACTION: \"urn:schemas-upnp-org:service:WANIPConnection:1#").size();
        const std::string action = req.substr(name_at, req.find('"', name_at) - name_at);
        {
            std::lock_guard lk(mu);
            actions.push_back(action + " " + body);
        }
        if (action == "AddPortMapping" && body.find("<NewLeaseDuration>0<") == std::string::npos) {
            const std::string fault =
                "<s:Envelope><s:Body><s:Fault><detail><UPnPError><errorCode>725</errorCode>"
                "<errorDescription>OnlyPermanentLeasesSupported</errorDescription></UPnPError></detail></s:Fault>"
                "</s:Body></s:Envelope>";
            return "HTTP/1.1 500 Internal Server Error\r\nContent-Length: " + std::to_string(fault.size()) +
                   "\r\n\r\n" + fault;
        }
        if (action == "GetExternalIPAddress") {
            // chunked, split inside the address
            return "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                   "2A\r\n<u:R><NewExternalIPAddress>198.51.100.2</N\r\n"
                   "1A\r\newExternalIPAddress></u:R>\r\n0\r\n\r\n";
        }
        return ok("<s:Envelope><s:Body><u:" + action + "Response/></s:Body></s:Envelope>");
    }

    std::vector<std::string> seen() {
        std::lock_guard lk(mu);
        return actions;
    }
};

DiscoverOptions fake_opts(const FakeIgd& g, int timeout_ms = 2000) {
    DiscoverOptions o;
    o.ssdp_addr = "127.0.0.1:" + std::to_string(g.udp_port);
    o.bind_ip = "127.0.0.1";
    o.timeout_ms = timeout_ms;
    return o;
}

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

}  // namespace

TEST(upnp_opens_and_removes_a_mapping_on_a_fake_gateway) {
    FakeIgd g;
    CHECK(g.start());
    std::string err;
    auto m = open_udp_port(27960, 3600, "larp <coop>", fake_opts(g), &err);
    if (!m) std::printf("  open failed: %s\n", err.c_str());
    CHECK(m.has_value());
    if (!m) return;
    CHECK_EQ(m->external_ip, std::string("198.51.100.2"));
    CHECK_EQ(m->external_port, 27960);
    CHECK_EQ(m->lease_secs, 0u);  // the router only takes permanent leases (725)
    CHECK_EQ(m->gateway.local_ip, std::string("127.0.0.1"));
    CHECK_EQ(m->gateway.control_url, "http://127.0.0.1:" + std::to_string(g.tcp_port) + "/igd/ctl/IPConn");
    auto a = g.seen();
    CHECK_EQ(a.size(), 3u);
    if (a.size() == 3) {
        CHECK(has(a[0], "AddPortMapping") && has(a[0], "<NewLeaseDuration>3600<"));
        CHECK(has(a[1], "AddPortMapping") && has(a[1], "<NewLeaseDuration>0<"));
        CHECK(has(a[1], "<NewExternalPort>27960<") && has(a[1], "<NewInternalPort>27960<"));
        CHECK(has(a[1], "<NewInternalClient>127.0.0.1<") && has(a[1], "<NewProtocol>UDP<"));
        CHECK(has(a[1], "larp &lt;coop&gt;"));
        CHECK(has(a[2], "GetExternalIPAddress"));
    }
    CHECK(remove_udp_mapping(m->gateway, 27960, &err));
    a = g.seen();
    CHECK(!a.empty() && has(a.back(), "DeletePortMapping") && has(a.back(), "<NewExternalPort>27960<"));
}

TEST(upnp_reports_when_no_gateway_answers) {
    // A loopback port nobody listens on: ICMP port-unreachable must not end discovery early.
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in lo{};
    lo.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &lo.sin_addr);
    bind(s, reinterpret_cast<sockaddr*>(&lo), sizeof lo);
    int len = sizeof lo;
    getsockname(s, reinterpret_cast<sockaddr*>(&lo), &len);
    const uint16_t dead_port = ntohs(lo.sin_port);
    closesocket(s);

    DiscoverOptions o;
    o.ssdp_addr = "127.0.0.1:" + std::to_string(dead_port);
    o.bind_ip = "127.0.0.1";
    o.timeout_ms = 400;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!discover_gateway(o, &err));
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms >= 350 && ms < 2000);
    CHECK(has(err, "no UPnP Internet Gateway Device responded"));
}

TEST(upnp_mapper_opens_in_the_background_and_closes) {
    FakeIgd g;
    CHECK(g.start());
    std::mutex mu;
    std::vector<std::string> logs, toasts;
    {
        Mapper m({[&](coop::LogLevel, const std::string& s) {
                      std::lock_guard lk(mu);
                      logs.push_back(s);
                  },
                  [&](const std::string& s) {
                      std::lock_guard lk(mu);
                      toasts.push_back(s);
                  }},
                 fake_opts(g));
        CHECK(!m.external());
        m.open(27961, "tok");
        m.open(27961, "tok");  // already mapped by the time it runs: no second mapping
        for (int i = 0; i < 400 && m.busy(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK_EQ(m.external().value_or(""), std::string("198.51.100.2:27961"));
        m.tick();  // permanent lease: nothing to renew
        m.close();
        // the destructor finishes the close before returning
    }
    auto a = g.seen();
    int adds = 0;
    for (auto& s : a) adds += has(s, "AddPortMapping") ? 1 : 0;
    CHECK_EQ(adds, 2);  // 3600 refused, then 0
    CHECK(!a.empty() && has(a.back(), "DeletePortMapping"));
    std::lock_guard lk(mu);
    bool ready = false, removed = false;
    for (auto& s : logs) {
        ready |= has(s, "UPnP READY: 198.51.100.2:27961 -> 127.0.0.1:27961 (lease=0s)");
        removed |= has(s, "Removed UPnP mapping on UDP 27961");
    }
    CHECK(ready);
    CHECK(removed);
    CHECK(!toasts.empty() && toasts.front() == "Hosting live! UPnP 198.51.100.2:27961");
}
