#pragma once
// The network thread (blueprint part 2): owns the UDP socket and the Session, wakes on
// a datagram, on a new local frame (wake()), or every few ms for timers. Runs with a
// 1 ms timer resolution so state goes out within a millisecond of being captured.
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/session.h"
#include "net/udp.h"

namespace coop::net {

struct NetHooks {
    // Net thread: fill in what the game produced since the last call.
    std::function<void(LocalTick&)> gather;
    // Net thread, after each tick: read remote state out of the session.
    std::function<void(Session&, uint64_t now_ms)> publish;
    // Net thread: one session event.
    std::function<void(const Event&)> on_event;
};

class NetThread {
public:
    NetThread() = default;
    ~NetThread() { stop("shutdown"); }
    NetThread(const NetThread&) = delete;
    NetThread& operator=(const NetThread&) = delete;

    // Binds the socket (host: cfg port, joiner: 0 = any) and starts the thread.
    // bind_ip: network order, 0 = all interfaces (tests use loopback).
    bool start(SessionConfig cfg, uint16_t bind_port, NetHooks hooks, std::unique_ptr<PeerStore> host_store,
               std::unique_ptr<PeerStore> joiner_backup, std::string* error, uint32_t bind_ip = 0);
    // Sends Disconnect to the peer (if any), flushes saves, joins the thread.
    void stop(const std::string& reason);
    bool running() const { return running_.load(); }
    uint16_t local_port() const { return port_; }

    // Any thread: run fn on the net thread with the session (commands from menus etc.).
    void post(std::function<void(Session&)> fn);
    // Any thread: a new local frame is ready; tick now instead of at the next timer.
    void wake();

    static uint64_t now_us();

private:
    void run();

    std::thread thread_;
    std::atomic<bool> running_{false}, quit_{false};
    std::string stop_reason_;
    UdpSocket sock_;
    uint16_t port_ = 0;
    std::unique_ptr<Session> session_;
    std::unique_ptr<PeerStore> host_store_, joiner_backup_;
    NetHooks hooks_;
    void* sock_event_ = nullptr;  // WSAEVENT
    void* wake_event_ = nullptr;  // auto-reset event
    std::mutex post_mu_;
    std::vector<std::function<void(Session&)>> posted_;
};

}  // namespace coop::net
