// coop2_overlay_preview OUT_DIR: draws every F5 menu page, the HUD badge and the network
// debug panel to BMP files with sample data, so the layout can be checked without the game.
#include <cstdio>

#include "proto/hash.h"
#include "ui/overlay.h"

int main(int argc, char** argv) {
    using namespace coop::ui;
    const char* dir = argc > 1 ? argv[1] : ".";
    MenuState st;
    auto& s = st.snap;
    s.engine_active = true;
    s.peer_connected = true;
    s.peer_name = "Showid";
    s.local_player_name = "Melleboi";
    s.role = coop::Role::Join;
    s.rtt_ms = 46.0f;
    s.show_debug_panel = true;
    s.p1_char_hash = coop::kCharJason;
    s.p1_wallet = 1200;
    s.p1_bank = 54000;
    s.p2_wallet = 300;
    s.p2_bank = 9000;
    s.toast_until = Clock::now();
    s.wardrobe_items = {{0x1A6C4856, 1, true}, {0x3FC7A60F, 2, false}};
    auto& n = s.net;
    n.jitter_ms = 4.2f;
    n.delay_ms = 52;
    n.peer_send_ms = 16.7f;
    n.ext_pct_recent = 1.3f;
    n.dropped_stale = 3;
    n.tx_packets = 18234;
    n.rx_packets = 18102;
    n.rx_per_sec = 62;
    n.ms_since_rx = 14;
    n.p2_distance_m = 12.4f;
    n.game_fps = 58;
    n.p2_moves_per_sec = 57;
    n.p2_rebuilds = 1;
    for (int i = 0; i < 60; ++i) n.ping_history.push_back(38.0f + float((i * 7) % 23) + (i == 41 ? 120.0f : 0.0f));
    st.cursor = 1;
    if (!render_preview(dir, st)) {
        std::puts("could not write the preview files");
        return 1;
    }
    std::printf("wrote preview BMPs to %s\n", dir);
    return 0;
}
