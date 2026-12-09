#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace coop::win {

struct LoadedModule {
    std::string name;
    std::string full_path;
    uintptr_t base = 0;
    size_t size = 0;
};

// Environment variable as UTF-8; nullopt when unset or empty.
std::optional<std::string> env(const wchar_t* name);
std::optional<std::filesystem::path> module_path(void* hmodule);
// The game image larp maps into the process: cache\images\larp-image-<hash>.dll.
std::optional<LoadedModule> find_larp_image_module();

bool is_key_down(int vkey);
// True once per press (edge), tracking the previous state in `was_down`.
bool key_pressed_edge(int vkey, bool& was_down);

bool clipboard_set_text(const std::string& utf8);
std::optional<std::string> clipboard_get_text();

std::string to_utf8(const std::wstring& w);
std::wstring to_wide(const std::string& s);

}  // namespace coop::win
