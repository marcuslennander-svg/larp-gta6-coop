// Same cases as the Rust coop-proto config tests.
#include "proto/config.h"
#include "test.h"

using namespace coop;

TEST(parses_friend_kit_ini) {
    const char* sample =
        "\n[coop]\nrole = join\nhost = 203.0.113.42:27960\nlisten_port = 27961\n"
        "token = secret-99\nupnp = off\nauto_connect = off\nplayer_name = Buddy\nlog_level = debug\n";
    auto cfg = CoopConfig::parse(sample);
    CHECK(cfg.role == Role::Join);
    CHECK_EQ(cfg.host, "203.0.113.42:27960");
    CHECK_EQ(cfg.listen_port, 27961);
    CHECK_EQ(cfg.token, "secret-99");
    CHECK(!cfg.upnp);
    CHECK(!cfg.auto_connect);
    CHECK_EQ(cfg.player_name, "Buddy");
    CHECK(cfg.show_hud_badge);
    CHECK(cfg.log_level == LogLevel::Debug);
}

TEST(sanitizes_player_names_and_parses_hud_badge) {
    CHECK_EQ(sanitize_player_name("  Vice  City;Boss=1  "), "Vice CityBoss1");
    CHECK_EQ(sanitize_player_name(";;;"), "Player");
    auto cfg = CoopConfig::parse("player_name = Alex\nshow_hud_badge = off\n");
    CHECK_EQ(cfg.player_name, "Alex");
    CHECK(!cfg.show_hud_badge);
}

TEST(debug_and_host_save_keys_survive_a_rewrite) {
    auto def = CoopConfig::parse("");
    CHECK(!def.debug_overlay);
    CHECK(def.sync_host_save);
    auto cfg = CoopConfig::parse("debug_overlay = on\nsync_host_save = off\n");
    CHECK(cfg.debug_overlay);
    CHECK(!cfg.sync_host_save);
    auto again = CoopConfig::parse(cfg.to_ini_string());
    CHECK(again == cfg);
}

TEST(crlf_ini_and_comments) {
    auto cfg = CoopConfig::parse("[coop]\r\nrole = join ; joiner\r\nlisten_port = 0\r\n# x\r\n");
    CHECK(cfg.role == Role::Join);
    CHECK_EQ(cfg.listen_port, kDefaultPort);
}

TEST(name_is_capped_at_24_chars_and_keeps_utf8) {
    CHECK_EQ(sanitize_player_name("abcdefghijklmnopqrstuvwxyz"), "abcdefghijklmnopqrstuvwx");
    CHECK_EQ(sanitize_player_name("Åsa Öberg"), "Åsa Öberg");
}
