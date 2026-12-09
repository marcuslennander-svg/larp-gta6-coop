// The F5 menu model: navigation, the commands each row sends, and value colouring.
#include "proto/hash.h"
#include "test.h"
#include "ui/menu.h"

using namespace coop;
using namespace coop::ui;

TEST(menu_main_rows_and_wrap) {
    MenuState m;
    m.snap.peer_connected = true;
    m.snap.peer_name = "Showid";
    auto [title, rows] = m.rows();
    CHECK_EQ(std::string(title), std::string("MAIN MENU"));
    CHECK_EQ(rows.size(), size_t(7));
    CHECK_EQ(rows[0].value, std::string("LIVE (Showid) >"));
    CHECK_EQ(rows[5].label, std::string("Teleport to Showid"));
    m.on_up();  // wraps to the last row
    CHECK_EQ(m.cursor, size_t(6));
    m.on_down();
    CHECK_EQ(m.cursor, size_t(0));
}

TEST(menu_open_page_and_back) {
    MenuState m;
    m.visible = true;
    m.cursor = 3;
    m.on_select();
    CHECK(m.page == Page::MoneySave);
    CHECK_EQ(m.cursor, size_t(0));
    CHECK(m.commands.empty());
    m.on_back();
    CHECK(m.page == Page::Main);
    CHECK_EQ(m.cursor, size_t(3));  // back on the row that opened it
    m.on_back();
    CHECK(!m.visible);
}

TEST(menu_send_cash_amount_cycles) {
    MenuState m;
    m.snap.role = Role::Join;
    m.page = Page::MoneySave;
    m.on_select();
    CHECK_EQ(m.commands.size(), size_t(1));
    CHECK((m.commands[0] == MenuCommand{Cmd::SendCash, 1000, Role::Join}));
    m.on_left_right(1);
    m.on_left_right(1);
    m.on_left_right(1);  // 1000 -> 5000 -> 10000 -> 500
    m.on_select();
    CHECK_EQ(m.commands.back().arg, int64_t(500));
    m.on_left_right(-1);
    CHECK_EQ(m.cash_idx, size_t(3));
    // A joiner sees "HOST ONLY"; the worker answers the command with a toast (as in Rust).
    m.cursor = 4;
    m.on_select();
    CHECK(m.commands.back().cmd == Cmd::SavePeerNow);
    CHECK(value_tone(m.rows().second[4].value) == Tone::Dim);
}

TEST(menu_role_toggle_carries_new_role) {
    MenuState m;
    m.page = Page::Connection;
    m.cursor = 2;
    m.on_left_right(1);
    CHECK_EQ(m.commands.size(), size_t(1));
    CHECK(m.commands[0].cmd == Cmd::SetRole);
    CHECK(m.commands[0].role == Role::Join);
}

TEST(menu_network_scrolls_and_fail_safes) {
    MenuState m;
    m.page = Page::Network;
    for (int i = 0; i < 11; ++i) m.on_down();
    CHECK_EQ(m.cursor, size_t(11));
    CHECK_EQ(m.scroll, size_t(2));  // 12 rows, 10 visible
    m.on_select();
    CHECK(m.commands.back().cmd == Cmd::LogStatus);
    m.on_down();  // wraps to the top and scrolls back
    CHECK_EQ(m.cursor, size_t(0));
    CHECK_EQ(m.scroll, size_t(0));
}

TEST(menu_wardrobe_item_index) {
    MenuState m;
    m.snap.wardrobe_items = {{1, 0, false}, {2, 0, true}};
    m.page = Page::Character;
    m.cursor = 4;
    m.on_select();
    CHECK(m.page == Page::Wardrobe);
    CHECK(m.commands.back().cmd == Cmd::RefreshWardrobe);
    m.on_down();
    m.on_down();
    m.on_select();
    CHECK((m.commands.back() == MenuCommand{Cmd::ToggleWardrobeItem, 1, Role::Host}));
    CHECK_EQ(m.rows().second[2].value, std::string("[WORN]"));
}

TEST(menu_engine_vs_worker_commands) {
    CHECK(!is_engine_command(Cmd::SetNetActive));
    CHECK(!is_engine_command(Cmd::LogStatus));
    CHECK(is_engine_command(Cmd::SwitchToJason));
    CHECK(is_engine_command(Cmd::SendCash));
    CHECK(is_engine_command(Cmd::TeleportToPeer));
}

TEST(menu_signal_and_tones) {
    CHECK_EQ(signal_bars(std::nullopt, 0, true), 0);
    CHECK_EQ(signal_bars(40.0f, 2.0f, false), 0);
    CHECK_EQ(signal_bars(40.0f, 2.0f, true), 4);
    CHECK_EQ(signal_bars(100.0f, 2.0f, true), 3);
    CHECK_EQ(signal_bars(150.0f, 10.0f, true), 2);
    CHECK_EQ(signal_bars(400.0f, 0.0f, true), 1);
    CHECK(value_tone("STOP") == Tone::Red);
    CHECK(value_tone("< On >") == Tone::Green);
    CHECK(value_tone("LIVE (Showid) >") == Tone::Green);
    CHECK(value_tone("[ACTIVE]") == Tone::Green);
    CHECK(value_tone("< Off >") == Tone::Dim);
    CHECK(value_tone("---") == Tone::Dim);
    CHECK(value_tone("$1,000 >") == Tone::Cyan);
    CHECK_EQ(fmt_opt_ms(std::nullopt), std::string("---"));
    CHECK_EQ(fmt_opt_ms(46.4f), std::string("46 ms"));
}
