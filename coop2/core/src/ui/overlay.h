#pragma once
// The F5 co-op menu, HUD badge and network debug panel: a layered, click-through, topmost
// window over the game drawn with GDI on its own thread (port of overlay.rs v4.1.4).
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "ui/menu.h"

namespace coop::ui {

// Starts the overlay thread. The window is only created once the engine runs (see
// MenuSnapshot::engine_active), because a window made earlier can be taken by the game as
// its swap-chain window.
void start_overlay();
void stop_overlay();

void update_snapshot(const std::function<void(MenuSnapshot&)>& f);
void set_toast(std::string msg);  // shown for 4 s
void toggle_menu();
// A menu key from the launcher's command file: u(p) d(own) l(eft) r(ight) s(elect) b(ack).
void menu_key(char k);
std::vector<MenuCommand> drain_commands();
// Keys only count while a window of this process is in front (not while typing elsewhere).
bool game_has_focus();

// Draws the menu / HUD badge / debug panel to BMP files, so the layout can be checked
// without the game. Returns false if a file could not be written.
bool render_preview(const std::filesystem::path& dir, const MenuState& state);

}  // namespace coop::ui
