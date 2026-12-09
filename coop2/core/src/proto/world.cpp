#include "proto/world.h"

#include <cctype>
#include <cstdio>

#include "proto/hash.h"

namespace coop {

const char* season_name(uint32_t hash) {
    for (const char* n : {"winter", "spring", "summer", "autumn"})
        if (joaat(n) == hash) return n;
    return nullptr;
}

std::string weather_name(uint32_t hash) {
    for (const char* n : {"highpressure", "sunny", "clear", "misty", "fog", "clouds", "overcast", "overcastdark",
                          "drizzle", "rain", "thunder", "thunderstorm", "hurricane", "shower", "hail", "sandstorm"}) {
        if (joaat(n) == hash) {
            std::string s(n);
            for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return s;
        }
    }
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", hash);
    return b;
}

}  // namespace coop
