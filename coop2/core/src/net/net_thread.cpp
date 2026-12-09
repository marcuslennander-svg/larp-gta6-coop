#include "net/net_thread.h"

#include <winsock2.h>
#include <windows.h>
#include <timeapi.h>

#include <chrono>

namespace coop::net {

namespace {
constexpr DWORD kTimerMs = 4;  // timers (ping, keep-alive, resends) run at least this often
}

uint64_t NetThread::now_us() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

bool NetThread::start(SessionConfig cfg, uint16_t bind_port, NetHooks hooks, std::unique_ptr<PeerStore> host_store,
                      std::unique_ptr<PeerStore> joiner_backup, std::string* error, uint32_t bind_ip) {
    if (running_) return true;
    auto s = UdpSocket::bind(bind_port, error, bind_ip);
    if (!s) return false;
    sock_ = std::move(*s);
    port_ = sock_.local_port();
    host_store_ = std::move(host_store);
    joiner_backup_ = std::move(joiner_backup);
    hooks_ = std::move(hooks);
    session_ = std::make_unique<Session>(
        std::move(cfg), [this](std::span<const uint8_t> d, const Addr& to) { return sock_.send_to(d, to); },
        host_store_.get(), joiner_backup_.get());

    WSAEVENT se = WSACreateEvent();
    if (se == WSA_INVALID_EVENT || WSAEventSelect(static_cast<SOCKET>(sock_.handle()), se, FD_READ) != 0) {
        if (error) *error = "WSAEventSelect failed: " + std::to_string(WSAGetLastError());
        if (se != WSA_INVALID_EVENT) WSACloseEvent(se);
        sock_ = UdpSocket();
        session_.reset();
        return false;
    }
    sock_event_ = se;
    // Made once and kept: the game thread may call wake() while the thread stops.
    if (!wake_event_) wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    quit_ = false;
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void NetThread::stop(const std::string& reason) {
    if (!running_) return;
    stop_reason_ = reason;
    quit_ = true;
    SetEvent(static_cast<HANDLE>(wake_event_));
    if (thread_.joinable()) thread_.join();
    running_ = false;
    WSACloseEvent(static_cast<WSAEVENT>(sock_event_));
    sock_event_ = nullptr;
    sock_ = UdpSocket();
    session_.reset();
    host_store_.reset();
    joiner_backup_.reset();
}

void NetThread::post(std::function<void(Session&)> fn) {
    {
        std::lock_guard lk(post_mu_);
        posted_.push_back(std::move(fn));
    }
    if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
}

void NetThread::wake() {
    if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
}

void NetThread::run() {
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    SetThreadDescription(GetCurrentThread(), L"coop2-net");
    Session& s = *session_;
    std::vector<uint8_t> buf(4096);
    LocalTick in;
    auto emit = [&] {
        for (auto& e : s.drain_events())
            if (hooks_.on_event) hooks_.on_event(e);
    };

    while (!quit_) {
        WSAResetEvent(static_cast<WSAEVENT>(sock_event_));
        while (auto got = sock_.recv_from(buf)) {
            s.on_datagram(std::span<const uint8_t>(buf.data(), got->first), got->second, now_us());
        }
        std::vector<std::function<void(Session&)>> cmds;
        {
            std::lock_guard lk(post_mu_);
            cmds.swap(posted_);
        }
        for (auto& c : cmds) c(s);

        in.frames.clear();
        in.outfit_dirty = false;
        if (hooks_.gather) hooks_.gather(in);
        const uint64_t t = now_us();
        s.tick(t, in);
        if (hooks_.publish) hooks_.publish(s, t / 1000);
        emit();

        HANDLE hs[2] = {static_cast<HANDLE>(sock_event_), static_cast<HANDLE>(wake_event_)};
        WaitForMultipleObjects(2, hs, FALSE, kTimerMs);
    }
    // Run whatever was posted last (a final rename or cash send), then say goodbye.
    {
        std::lock_guard lk(post_mu_);
        for (auto& c : posted_) c(s);
        posted_.clear();
    }
    s.disconnect(stop_reason_.empty() ? "disconnected" : stop_reason_);
    emit();
    timeEndPeriod(1);
}

}  // namespace coop::net
