#pragma once
// The game image larp maps into the process, and the checks that it is the build every
// native id and address in this mod was verified against.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rage {

// GTA VI Xbox Series v1.0.2.1 (larp image hash b99f876b74d4a77f).
constexpr const char* kExpectedHashPrefix = "b99f876b74d4a77f";
constexpr uint32_t kExpectedPeTimestamp = 0x6AF783D4;

struct Section {
    std::string name;
    uint32_t rva = 0;
    uint32_t size = 0;
    uint32_t characteristics = 0;
};

struct GameImage {
    std::string module_name;
    std::string full_path;
    std::string hash_prefix;
    uintptr_t base = 0;
    size_t size = 0;
    uint32_t pe_timestamp = 0;
    std::vector<Section> sections;

    bool matches_hash() const;
    bool matches_timestamp() const { return pe_timestamp == kExpectedPeTimestamp; }
    bool is_supported_build() const { return matches_hash() && matches_timestamp(); }
};

// Looks for the mapped larp image; nullopt until larp has loaded it.
std::optional<GameImage> detect_game_image();

}  // namespace rage
