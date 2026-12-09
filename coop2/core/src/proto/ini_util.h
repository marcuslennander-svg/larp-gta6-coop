#pragma once
// The small INI helpers the save files share (Rust str::parse semantics: the whole value
// must parse).
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace coop::ini {

std::string trim(std::string_view s);
std::string lower(std::string s);
std::optional<uint64_t> parse_u64(const std::string& v);  // decimal or 0x-hex
std::optional<int64_t> parse_i64(const std::string& v);
std::optional<float> parse_f32(const std::string& v);
std::vector<std::string> split_commas(const std::string& v);
std::string fmt(const char* f, ...);
// Writes a temp file and renames it over `path`, so a crash never leaves half a file.
bool write_atomic(const std::filesystem::path& path, std::string_view body, std::string* error);
std::optional<std::string> read_text(const std::filesystem::path& path);

}  // namespace coop::ini
