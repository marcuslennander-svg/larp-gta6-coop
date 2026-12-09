#include "ui/overlay.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

#include "proto/hash.h"

namespace coop::ui {
namespace {

using namespace std::chrono_literals;

constexpr int kMenuW = 410, kMenuH = 590;
constexpr int kHudW = 410, kHudH = 34;
constexpr int kDebugH = 197;  // network debug panel under the HUD badge

std::mutex g_mu;
std::optional<MenuState> g_state;
std::atomic<bool> g_stop{false};
std::thread g_thread;

// --- Vice City theme: the same palette as the launcher ---
constexpr COLORREF rgb(int r, int g, int b) { return RGB(r, g, b); }
constexpr COLORREF C_BG = rgb(18, 10, 32);
constexpr COLORREF C_CARD = rgb(30, 19, 50);
constexpr COLORREF C_ROW = rgb(27, 17, 46);
constexpr COLORREF C_EDGE = rgb(56, 36, 88);
constexpr COLORREF C_FOOT = rgb(12, 7, 22);
constexpr COLORREF C_PINK = rgb(255, 61, 154);
constexpr COLORREF C_ORANGE = rgb(255, 150, 64);
constexpr COLORREF C_CYAN = rgb(46, 226, 214);
constexpr COLORREF C_GREEN = rgb(52, 222, 140);
constexpr COLORREF C_AMBER = rgb(255, 190, 80);
constexpr COLORREF C_RED = rgb(255, 92, 120);
constexpr COLORREF C_TEXT = rgb(250, 242, 255);
constexpr COLORREF C_MUTED = rgb(172, 156, 200);
constexpr COLORREF C_DIM = rgb(118, 100, 150);
// Sunset sky behind the menu header, top to bottom; pink to orange like the PLAY button.
constexpr COLORREF kSky[] = {rgb(28, 11, 58), rgb(88, 24, 116), rgb(214, 54, 130), rgb(255, 146, 86)};
constexpr COLORREF kNeon[] = {C_PINK, C_ORANGE};

COLORREF mix(COLORREF a, COLORREF b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    COLORREF out = 0;
    for (int shift : {0, 8, 16}) {
        float x = float((a >> shift) & 0xFF), y = float((b >> shift) & 0xFF);
        out |= (COLORREF(std::lround(x + (y - x) * t)) & 0xFF) << shift;
    }
    return out;
}

template <size_t N>
COLORREF ramp(const COLORREF (&stops)[N], float t) {
    static_assert(N >= 2);
    float pos = std::clamp(t, 0.0f, 1.0f) * float(N - 1);
    size_t i = std::min(size_t(std::floor(pos)), N - 2);
    return mix(stops[i], stops[i + 1], pos - float(i));
}

void fill(HDC dc, int l, int t, int r, int b, COLORREF col) {
    if (r <= l || b <= t) return;
    HBRUSH br = CreateSolidBrush(col);
    RECT rc{l, t, r, b};
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

template <size_t N>
void grad_h(HDC dc, int l, int t, int r, int b, const COLORREF (&stops)[N]) {
    float span = float(std::max(r - l - 1, 1));
    for (int x = l; x < r;) {
        int x1 = std::min(x + 2, r);
        fill(dc, x, t, x1, b, ramp(stops, float(x - l) / span));
        x = x1;
    }
}

template <size_t N>
void grad_v(HDC dc, int l, int t, int r, int b, const COLORREF (&stops)[N]) {
    float span = float(std::max(b - t - 1, 1));
    for (int y = t; y < b; ++y) fill(dc, l, y, r, y + 1, ramp(stops, float(y - t) / span));
}

// Paints `bg` over the corners so the rectangle reads as rounded.
void round_corners(HDC dc, int l, int t, int r, int b, int rad, COLORREF bg) {
    for (int i = 0; i < rad; ++i) {
        float d = float(rad - i) - 0.5f;
        int bite = int(std::lround(float(rad) - std::sqrt(std::max(float(rad * rad) - d * d, 0.0f))));
        if (bite <= 0) continue;
        fill(dc, l, t + i, l + bite, t + i + 1, bg);
        fill(dc, r - bite, t + i, r, t + i + 1, bg);
        fill(dc, l, b - 1 - i, l + bite, b - i, bg);
        fill(dc, r - bite, b - 1 - i, r, b - i, bg);
    }
}

// Striped synthwave sun; only rows between top and bottom are drawn.
void draw_sun(HDC dc, int cx, int cy, int rad, int top, int bottom) {
    static constexpr COLORREF kSun[] = {rgb(255, 226, 120), C_ORANGE, C_PINK};
    for (int y = std::max(cy - rad, top); y < std::min(cy + rad, bottom); ++y) {
        float rel = float(y - (cy - rad)) / float(2 * rad);
        if (rel > 0.34f) {  // gaps start a third of the way down and widen toward the horizon
            int gap = 1 + int((rel - 0.34f) * 9.0f);
            if ((y - cy + 2 * rad) % 7 < gap) continue;
        }
        float dy = float(y - cy) + 0.5f;
        int hw = int(std::sqrt(std::max(float(rad * rad) - dy * dy, 0.0f)));
        fill(dc, cx - hw, y, cx + hw, y + 1, ramp(kSun, rel * 1.6f));
    }
}

std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

// "VICE CITY" -> "V I C E   C I T Y", the launcher's letter-spaced labels.
std::wstring spaced(const std::wstring& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i) out += L' ';
        out += s[i];
    }
    return out;
}

void text(HDC dc, const std::wstring& s, int l, int t, int r, int b, UINT flags) {
    RECT rc{l, t, r, b};
    // DT_NOPREFIX: draw "&" literally instead of as a keyboard-shortcut underline.
    DrawTextW(dc, s.c_str(), int(s.size()), &rc, flags | DT_NOPREFIX);
}
void text(HDC dc, const std::string& s, int l, int t, int r, int b, UINT flags) { text(dc, wide(s), l, t, r, b, flags); }
void text(HDC dc, const char* s, int l, int t, int r, int b, UINT flags) { text(dc, wide(s), l, t, r, b, flags); }

HFONT font(int h, int weight) {
    return CreateFontW(h, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
}

std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

void draw_signal_bars(HDC dc, int x, int bottom, int bars) {
    COLORREF on = bars == 4 ? C_GREEN : bars == 3 ? rgb(170, 230, 90) : bars == 2 ? C_AMBER : bars == 1 ? C_RED : C_DIM;
    for (int i = 0; i < 4; ++i) {
        int h = 5 + i * 4;
        fill(dc, x + i * 6, bottom - h, x + i * 6 + 4, bottom, i < bars ? on : rgb(62, 44, 88));
    }
}

COLORREF grade_col(float v, float good, float ok) { return v <= good ? C_GREEN : v <= ok ? C_AMBER : C_RED; }

COLORREF tone_col(Tone t) {
    switch (t) {
        case Tone::Red: return C_RED;
        case Tone::Green: return C_GREEN;
        case Tone::Dim: return C_DIM;
        default: return C_CYAN;
    }
}

// Paints into an off-screen bitmap and copies it over, so the window never flickers.
template <class F>
void buffered(HDC hdc, int x, int y, int w, int h, F&& paint) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);
    paint(mem);
    BitBlt(hdc, x, y, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

struct Fonts {
    std::vector<HFONT> all;
    HFONT add(int h, int w) {
        all.push_back(font(h, w));
        return all.back();
    }
    ~Fonts() {
        for (HFONT f : all) DeleteObject(f);
    }
};

void paint_debug_panel(HDC hdc, int y_off, const MenuSnapshot& snap) {
    buffered(hdc, 0, y_off, kHudW, kDebugH, [&](HDC dc) {
        const int w = kHudW, h = kDebugH;
        Fonts f;
        HFONT f_title = f.add(13, 700), f_lbl = f.add(14, 400), f_val = f.add(15, 700);
        HGDIOBJ old_font = SelectObject(dc, f_title);
        fill(dc, 0, 0, w, h, C_BG);
        grad_v(dc, 0, 0, 4, h, kNeon);
        fill(dc, 4, h - 1, w, h, C_EDGE);
        fill(dc, w - 1, 0, w, h, C_EDGE);

        const NetDebug& n = snap.net;
        const bool live = snap.peer_connected;
        SetTextColor(dc, C_PINK);
        text(dc, spaced(L"NETWORK"), 14, 4, 200, 24, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, f_lbl);
        SetTextColor(dc, C_DIM);
        text(dc, fmt("game %.0f fps   [F9]", n.game_fps), 200, 4, w - 44, 24, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        draw_signal_bars(dc, w - 36, 22, signal_bars(snap.rtt_ms, n.jitter_ms, live));

        const std::string dash = "---";
        const float rtt = snap.rtt_ms.value_or(0.0f);
        struct Cell {
            const char* lbl;
            std::string val;
            COLORREF col;
        };
        const auto since = live ? n.ms_since_rx : std::nullopt;
        const Cell cells[10] = {
            {"Ping", live ? fmt_opt_ms(snap.rtt_ms) : dash, live ? grade_col(rtt, 80, 160) : C_DIM},
            {"Jitter", live ? fmt("%.1f ms", n.jitter_ms) : dash, live ? grade_col(n.jitter_ms, 8, 20) : C_DIM},
            {"Delay", live ? std::to_string(n.delay_ms) + " ms" : dash, live ? C_TEXT : C_DIM},
            {"Guessed", live ? fmt("%.1f %%", n.ext_pct_recent) : dash, live ? grade_col(n.ext_pct_recent, 2, 10) : C_DIM},
            {"P2 send", live && n.peer_send_ms > 0 ? fmt("%.0f ms", n.peer_send_ms) : dash, live ? C_TEXT : C_DIM},
            {"Last pkt", since ? std::to_string(*since) + " ms ago" : dash,
             since ? grade_col(float(*since), 100, 500) : C_DIM},
            {"In / Out",
             live ? fmt("%.0f/s  ", n.rx_per_sec) + std::to_string(n.rx_packets) + "/" + std::to_string(n.tx_packets) : dash,
             live ? C_TEXT : C_DIM},
            {"P2 dist", live && n.p2_distance_m ? fmt("%.1f m", *n.p2_distance_m) : dash, live ? C_TEXT : C_DIM},
            // How often Player 2's puppet is actually moved; should track the game fps.
            {"P2 moves", live ? fmt("%.0f/s", n.p2_moves_per_sec) : dash,
             !live ? C_DIM : n.p2_moves_per_sec >= 10 ? C_GREEN : C_RED},
            // Puppet delete/respawns this session: a climbing number means churn.
            {"Rebuilds", live ? std::to_string(n.p2_rebuilds) : dash, !live ? C_DIM : n.p2_rebuilds <= 3 ? C_TEXT : C_AMBER},
        };
        const int col_w = (w - 20) / 2;
        for (int i = 0; i < 10; ++i) {
            int cx = 14 + (i % 2) * col_w, cy = 28 + (i / 2) * 21;
            SelectObject(dc, f_lbl);
            SetTextColor(dc, C_MUTED);
            text(dc, cells[i].lbl, cx, cy, cx + 64, cy + 20, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, f_val);
            SetTextColor(dc, cells[i].col);
            text(dc, cells[i].val, cx + 62, cy, cx + col_w - 8, cy + 20,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // Ping sparkline (last 60 s).
        const int gx0 = 14, gx1 = w - 14, gy0 = 137, gy1 = h - 10;
        fill(dc, gx0, gy0, gx1, gy1, C_CARD);
        round_corners(dc, gx0, gy0, gx1, gy1, 4, C_BG);
        SelectObject(dc, f_lbl);
        if (!n.ping_history.empty()) {
            float peak = 50.0f;
            for (float v : n.ping_history) peak = std::max(peak, v);
            const float span = float(gy1 - gy0 - 2);
            const int bar_w = std::max((gx1 - gx0) / int(kPingHistory), 1);
            const int start = gx1 - bar_w * int(n.ping_history.size());
            int i = 0;
            for (float v : n.ping_history) {
                int bh = int(std::max(v / peak * span, 1.0f));
                int x = start + i++ * bar_w;
                fill(dc, x, gy1 - 1 - bh, x + bar_w - 1, gy1 - 1, grade_col(v, 80, 160));
            }
            SetTextColor(dc, C_MUTED);
            text(dc, fmt("ping 60s  peak %.0f ms", peak), gx0 + 6, gy0, gx1, gy0 + 16, DT_LEFT | DT_SINGLELINE);
        } else {
            SetTextColor(dc, C_DIM);
            text(dc, live ? "collecting ping..." : "waiting for Player 2...", gx0 + 8, gy0, gx1, gy1,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(dc, old_font);
    });
}

void paint_hud_badge(HDC hdc, int y_off, const MenuSnapshot& snap) {
    buffered(hdc, 0, y_off, kHudW, kHudH, [&](HDC dc) {
        Fonts f;
        HGDIOBJ old_font = SelectObject(dc, f.add(15, 700));
        // Left bar: red offline, green live, amber waiting. Neon line along the bottom.
        COLORREF accent = !snap.net_active ? C_RED : snap.peer_connected ? C_GREEN : C_AMBER;
        fill(dc, 0, 0, kHudW, kHudH, C_BG);
        fill(dc, 0, 0, 4, kHudH, accent);
        grad_h(dc, 4, kHudH - 2, kHudW, kHudH, kNeon);
        fill(dc, kHudW - 1, 0, kHudW, kHudH - 2, C_EDGE);

        const std::string me = snap.local_player_name.empty() ? "Player" : snap.local_player_name;
        if (snap.toast_active(Clock::now())) {
            SetTextColor(dc, C_AMBER);
            text(dc, snap.toast, 14, 0, kHudW - 50, kHudH - 2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            std::string label;
            if (!snap.net_active) label = "CO-OP OFFLINE  |  " + me;
            else if (snap.peer_connected)
                label = "LIVE  |  " + me + " & " + snap.peer_name + (snap.rtt_ms ? fmt(" (%.0fms)", *snap.rtt_ms) : "");
            else if (snap.role == Role::Host) label = "HOST  |  " + me + "  (Waiting for P2)";
            else label = "JOIN  |  " + me + " -> " + snap.host_addr;
            SetTextColor(dc, C_TEXT);
            text(dc, label, 14, 0, kHudW - 50, kHudH - 2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        SetTextColor(dc, C_CYAN);
        text(dc, "[F5]", kHudW - 48, 0, kHudW - 10, kHudH - 2, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old_font);
    });
}

void paint_menu(HDC hdc, const MenuState& st) {
    buffered(hdc, 0, 0, kMenuW, kMenuH, [&](HDC dc) {
        const MenuSnapshot& snap = st.snap;
        Fonts f;
        HFONT f_kicker = f.add(12, 700), f_title = f.add(27, 700), f_sub = f.add(15, 600), f_row = f.add(17, 600),
              f_small = f.add(14, 400);
        fill(dc, 0, 0, kMenuW, kMenuH, C_BG);

        // Header: sunset sky with a striped sun sinking into a teal horizon.
        constexpr int kHdrB = 60;
        grad_v(dc, 0, 0, kMenuW, kHdrB, kSky);
        draw_sun(dc, kMenuW - 74, kHdrB - 4, 40, 0, kHdrB);
        fill(dc, 0, kHdrB, kMenuW, kHdrB + 2, C_CYAN);

        std::wstring name = wide(snap.local_player_name);
        while (!name.empty() && iswspace(name.back())) name.pop_back();
        while (!name.empty() && iswspace(name.front())) name.erase(name.begin());
        std::wstring kicker = L"VICE CITY · LEONIDA";
        if (!name.empty()) {
            name = name.substr(0, 14);
            CharUpperBuffW(name.data(), DWORD(name.size()));
            kicker = L"VICE CITY · " + name;
        }
        HGDIOBJ old_font = SelectObject(dc, f_kicker);
        SetTextColor(dc, C_CYAN);
        text(dc, spaced(kicker), 16, 6, kMenuW - 118, 22, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, f_title);
        SetTextColor(dc, rgb(255, 255, 255));
        text(dc, "Co-op Menu", 15, 20, kMenuW - 118, kHdrB - 1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, f_small);
        SetTextColor(dc, rgb(255, 232, 246));
        text(dc, "[F5]", kMenuW - 52, 3, kMenuW - 10, 19, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        // Subheader: breadcrumb on the left, link status + signal meter on the right.
        const int sub_t = kHdrB + 2, sub_b = sub_t + 30;
        fill(dc, 0, sub_t, kMenuW, sub_b, C_CARD);
        fill(dc, 0, sub_b - 1, kMenuW, sub_b, C_EDGE);
        std::string status = !snap.net_active        ? "OFFLINE"
                             : snap.peer_connected   ? "LIVE: " + snap.peer_name
                             : snap.role == Role::Host ? "HOSTING :" + std::to_string(snap.listen_port)
                                                       : "JOINING...";
        COLORREF status_col = !snap.net_active ? C_RED : snap.peer_connected ? C_GREEN : C_AMBER;
        SetTextColor(dc, C_MUTED);
        text(dc, page_crumb(st.page), 16, sub_t, 230, sub_b, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, f_sub);
        SetTextColor(dc, status_col);
        text(dc, status, 230, sub_t, kMenuW - 46, sub_b, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_signal_bars(dc, kMenuW - 38, sub_b - 7, signal_bars(snap.rtt_ms, snap.net.jitter_ms, snap.peer_connected));

        // Rows: dark rounded cards, the selected one in the pink-to-orange neon.
        auto [title, rows] = st.rows();
        (void)title;
        SelectObject(dc, f_row);
        const int row_h = 36, top_y = sub_b + 8;
        const bool needs_scroll = rows.size() > kMaxVisibleRows;
        const int row_right = needs_scroll ? kMenuW - 18 : kMenuW - 10;
        for (size_t slot = 0; slot < kMaxVisibleRows && st.scroll + slot < rows.size(); ++slot) {
            const size_t idx = st.scroll + slot;
            const int y0 = top_y + int(slot) * row_h, y1 = y0 + row_h - 4;
            const bool selected = idx == st.cursor;
            if (selected) {
                grad_h(dc, 10, y0, row_right, y1, kNeon);
                SetTextColor(dc, rgb(255, 255, 255));
            } else {
                fill(dc, 10, y0, row_right, y1, C_ROW);
                SetTextColor(dc, C_TEXT);
            }
            round_corners(dc, 10, y0, row_right, y1, 6, C_BG);
            text(dc, rows[idx].label, 20, y0, row_right - 134, y1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (!selected) SetTextColor(dc, tone_col(value_tone(rows[idx].value)));
            text(dc, rows[idx].value, row_right - 150, y0, row_right - 12, y1,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        if (needs_scroll) {
            const int track_t = top_y, track_b = top_y + int(kMaxVisibleRows) * row_h - 4;
            fill(dc, kMenuW - 12, track_t, kMenuW - 8, track_b, C_EDGE);
            const float span = float(track_b - track_t);
            const int thumb_h = int(std::max(span * float(kMaxVisibleRows) / float(rows.size()), 18.0f));
            const float max_scroll = float(rows.size() - kMaxVisibleRows);
            const int thumb_t = track_t + int((span - float(thumb_h)) * float(st.scroll) / max_scroll);
            grad_v(dc, kMenuW - 12, thumb_t, kMenuW - 8, thumb_t + thumb_h, kNeon);
        }

        // Help line for the selected row + position counter.
        const int help_t = top_y + int(kMaxVisibleRows) * row_h;
        SelectObject(dc, f_small);
        SetTextColor(dc, C_MUTED);
        text(dc, row_help(st.page, st.cursor), 16, help_t, kMenuW - 60, help_t + 30,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SetTextColor(dc, C_DIM);
        text(dc, std::to_string(st.cursor + 1) + "/" + std::to_string(rows.size()), kMenuW - 60, help_t, kMenuW - 14,
             help_t + 30, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        // Toast + footer.
        fill(dc, 0, kMenuH - 74, kMenuW, kMenuH - 40, C_CARD);
        grad_v(dc, 0, kMenuH - 74, 4, kMenuH - 40, kNeon);
        SelectObject(dc, f_sub);
        const bool toast_on = (!snap.toast_until || Clock::now() < *snap.toast_until) && !snap.toast.empty();
        SetTextColor(dc, C_AMBER);
        text(dc, toast_on ? snap.toast : std::string("F6 Send $1k | F7 Car | F8 Log | F9 Debug Panel"), 16,
             kMenuH - 74, kMenuW - 12, kMenuH - 40, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        fill(dc, 0, kMenuH - 40, kMenuW, kMenuH, C_FOOT);
        fill(dc, 0, kMenuH - 40, kMenuW, kMenuH - 39, C_EDGE);
        SelectObject(dc, f_small);
        SetTextColor(dc, C_MUTED);
        text(dc, "UP/DN Move | LT/RT Value | ENTER Select | BKSP Back | F5 Hide", 14, kMenuH - 40, kMenuW - 12, kMenuH,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Thin frame below the header so the panel stands off the game picture.
        fill(dc, 0, kHdrB + 2, 1, kMenuH, C_EDGE);
        fill(dc, kMenuW - 1, kHdrB + 2, kMenuW, kMenuH, C_EDGE);
        fill(dc, 0, kMenuH - 1, kMenuW, kMenuH, C_EDGE);
        SelectObject(dc, old_font);
    });
}

int compact_height(bool hud, bool debug) { return (hud ? kHudH : 0) + (debug ? kDebugH : 0); }

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) {
            std::optional<MenuState> st;
            {
                std::lock_guard lk(g_mu);
                st = g_state;
            }
            if (st) {
                if (st->visible) {
                    paint_menu(hdc, *st);
                } else {
                    int y = 0;
                    if (st->snap.show_hud_badge) {
                        paint_hud_badge(hdc, 0, st->snap);
                        y = kHudH;
                    }
                    if (st->snap.show_debug_panel) paint_debug_panel(hdc, y, st->snap);
                }
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct FindCtx {
    DWORD pid;
    HWND overlay, found;
};

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    auto* c = reinterpret_cast<FindCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == c->pid && hwnd != c->overlay && IsWindowVisible(hwnd)) {
        RECT r{};
        if (GetWindowRect(hwnd, &r) && r.right - r.left >= 640 && r.bottom - r.top >= 360) {
            c->found = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

std::optional<RECT> find_game_window_rect(HWND overlay) {
    FindCtx c{GetCurrentProcessId(), overlay, nullptr};
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&c));
    RECT r{};
    if (c.found && GetWindowRect(c.found, &r)) return r;
    return std::nullopt;
}

bool key_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

struct Edge {
    bool was = false;
    bool pressed(bool now) {
        bool hit = now && !was;
        was = now;
        return hit;
    }
};

void overlay_loop() {
    // Wait until the game has made its own window and runs script frames: a window created
    // earlier can be picked up as the game's swap-chain window.
    while (!g_stop.load()) {
        {
            std::lock_guard lk(g_mu);
            if (g_state && g_state->snap.engine_active) break;
        }
        std::this_thread::sleep_for(100ms);
    }
    if (g_stop.load()) return;

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = L"Coop2OverlayMenuClass";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                wc.lpszClassName, L"Co-op Menu", WS_POPUP, 40, 40, kMenuW, kMenuH, nullptr, nullptr,
                                hinst, nullptr);
    if (!hwnd) return;
    SetLayeredWindowAttributes(hwnd, 0, 232, LWA_ALPHA);
    ShowWindow(hwnd, SW_HIDE);

    Edge f5, f9, up, dn, lt, rt, ok, bk;
    int last_mode = 0;  // 0 hidden, 1 HUD badge and/or debug panel, 2 full menu
    int last_compact_h = 0;
    auto last_pos_check = Clock::now() - 1s;
    auto last_redraw = Clock::now();

    while (!g_stop.load()) {
        MSG msg;
        while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        bool dirty = false;
        const bool focus = game_has_focus();
        const bool f5_hit = f5.pressed(focus && key_down(VK_F5));
        const bool f9_hit = f9.pressed(focus && key_down(VK_F9));
        bool menu_visible = false;
        int compact_h = 0;
        {
            std::lock_guard lk(g_mu);
            if (g_state) {
                MenuState& st = *g_state;
                if (f5_hit) {
                    st.visible = !st.visible;
                    dirty = true;
                }
                if (f9_hit) st.commands.push_back({Cmd::ToggleDebugPanel});
                if (st.visible) {
                    auto k = [&](int a, int b) { return focus && (key_down(a) || key_down(b)); };
                    if (up.pressed(k(VK_UP, VK_NUMPAD8))) st.on_up(), dirty = true;
                    if (dn.pressed(k(VK_DOWN, VK_NUMPAD2))) st.on_down(), dirty = true;
                    if (lt.pressed(k(VK_LEFT, VK_NUMPAD4))) st.on_left_right(-1), dirty = true;
                    if (rt.pressed(k(VK_RIGHT, VK_NUMPAD6))) st.on_left_right(1), dirty = true;
                    if (ok.pressed(k(VK_RETURN, VK_NUMPAD5))) st.on_select(), dirty = true;
                    if (bk.pressed(k(VK_BACK, VK_NUMPAD0))) st.on_back(), dirty = true;
                }
                menu_visible = st.visible;
                compact_h = compact_height(st.snap.show_hud_badge, st.snap.show_debug_panel);
            }
        }

        const bool hud = compact_h > 0;
        std::optional<RECT> game;
        if ((menu_visible || hud) && (last_mode == 0 || Clock::now() - last_pos_check >= 250ms)) {
            last_pos_check = Clock::now();
            game = find_game_window_rect(hwnd);
        }
        const int mode = menu_visible ? 2 : hud && (last_mode != 0 || game) ? 1 : 0;
        if (mode != last_mode) {
            last_mode = mode;
            if (mode == 0) {
                ShowWindow(hwnd, SW_HIDE);
            } else {
                if (!game) game = find_game_window_rect(hwnd);
                const bool m = mode == 2;
                const int x = game ? game->left + (m ? 24 : 16) : (m ? 32 : 24);
                const int y = game ? game->top + (m ? 44 : 42) : 48;
                SetLayeredWindowAttributes(hwnd, 0, m ? 234 : 214, LWA_ALPHA);
                SetWindowPos(hwnd, HWND_TOPMOST, x, y, m ? kMenuW : kHudW, m ? kMenuH : compact_h, SWP_NOACTIVATE);
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                dirty = true;
            }
        } else if (mode == 1 && compact_h != last_compact_h) {
            // Badge or debug panel toggled while the menu is closed: resize in place.
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, kHudW, compact_h, SWP_NOMOVE | SWP_NOACTIVATE);
            dirty = true;
        } else if (mode != 0 && game) {
            const bool m = mode == 2;
            SetWindowPos(hwnd, HWND_TOPMOST, game->left + (m ? 24 : 16), game->top + (m ? 44 : 42), 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE);
        }
        if (mode == 1) last_compact_h = compact_h;
        if (mode != 0) {
            const auto interval = mode == 2 ? 180ms : 350ms;
            if (dirty || Clock::now() - last_redraw >= interval) {
                last_redraw = Clock::now();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        std::this_thread::sleep_for(16ms);
    }
    DestroyWindow(hwnd);
}

bool write_bmp(const std::filesystem::path& path, int w, int h, const std::function<void(HDC)>& paint) {
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(dc, bmp);
    paint(dc);
    SelectObject(dc, old);
    BITMAPINFOHEADER hdr{sizeof hdr, w, h, 1, 32, BI_RGB};
    std::vector<uint8_t> px(size_t(w) * size_t(h) * 4);
    GetDIBits(dc, bmp, 0, UINT(h), px.data(), reinterpret_cast<BITMAPINFO*>(&hdr), DIB_RGB_COLORS);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    BITMAPFILEHEADER fh{0x4D42, DWORD(sizeof(BITMAPFILEHEADER) + sizeof hdr + px.size()), 0, 0,
                        DWORD(sizeof(BITMAPFILEHEADER) + sizeof hdr)};
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(&fh), sizeof fh);
    f.write(reinterpret_cast<const char*>(&hdr), sizeof hdr);
    f.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size()));
    return bool(f);
}

}  // namespace

void start_overlay() {
    {
        std::lock_guard lk(g_mu);
        if (g_state) return;
        g_state.emplace();
    }
    g_stop.store(false);
    g_thread = std::thread([] {
        try {
            overlay_loop();
        } catch (...) {
        }
    });
}

void stop_overlay() {
    g_stop.store(true);
    if (g_thread.joinable()) g_thread.join();
}

void update_snapshot(const std::function<void(MenuSnapshot&)>& f) {
    std::lock_guard lk(g_mu);
    if (g_state) f(g_state->snap);
}

void set_toast(std::string msg) {
    update_snapshot([&](MenuSnapshot& s) {
        s.toast = std::move(msg);
        s.toast_until = Clock::now() + 4s;
    });
}

void toggle_menu() {
    std::lock_guard lk(g_mu);
    if (g_state) g_state->visible = !g_state->visible;
}

void menu_key(char k) {
    std::lock_guard lk(g_mu);
    if (!g_state || !g_state->visible) return;
    switch (k) {
        case 'u': g_state->on_up(); break;
        case 'd': g_state->on_down(); break;
        case 'l': g_state->on_left_right(-1); break;
        case 'r': g_state->on_left_right(1); break;
        case 's': g_state->on_select(); break;
        case 'b': g_state->on_back(); break;
        default: break;
    }
}

std::vector<MenuCommand> drain_commands() {
    std::lock_guard lk(g_mu);
    if (!g_state) return {};
    return std::exchange(g_state->commands, {});
}

bool game_has_focus() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

bool render_preview(const std::filesystem::path& dir, const MenuState& state) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    bool ok = true;
    static const std::pair<const char*, Page> kPages[] = {
        {"main", Page::Main},        {"connection", Page::Connection},  {"character", Page::Character},
        {"wardrobe", Page::Wardrobe}, {"vehicle", Page::VehicleStorage}, {"money", Page::MoneySave},
        {"network", Page::Network}};
    for (auto [name, page] : kPages) {
        MenuState st = state;
        st.page = page;
        st.visible = true;
        st.clamp_cursor();
        ok &= write_bmp(dir / (std::string("menu-") + name + ".bmp"), kMenuW, kMenuH,
                        [&](HDC dc) { paint_menu(dc, st); });
    }
    ok &= write_bmp(dir / "hud-debug.bmp", kHudW, kHudH + kDebugH, [&](HDC dc) {
        paint_hud_badge(dc, 0, state.snap);
        paint_debug_panel(dc, kHudH, state.snap);
    });
    return ok;
}

}  // namespace coop::ui
