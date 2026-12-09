#include "rage/image.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "rage/seh.h"
#include "util/win32.h"

namespace rage {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string hash_prefix_of(const std::string& module_name) {
    std::string l = lower(module_name);
    const std::string pre = "larp-image-", suf = ".dll";
    if (l.size() > pre.size() + suf.size() && l.starts_with(pre) && l.ends_with(suf))
        return l.substr(pre.size(), l.size() - pre.size() - suf.size());
    return "unknown";
}

void parse_pe(GameImage& img) {
    if (img.base == 0 || img.size < 0x1000) return;
    uint8_t hdr[0x1000];
    if (!seh_read(img.base, hdr, sizeof hdr)) return;
    if (hdr[0] != 'M' || hdr[1] != 'Z') return;
    uint32_t e_lfanew;
    std::memcpy(&e_lfanew, hdr + 0x3C, 4);
    if (e_lfanew < 0x40 || e_lfanew + 24 > sizeof hdr) return;
    if (std::memcmp(hdr + e_lfanew, "PE\0\0", 4) != 0) return;
    size_t fh = e_lfanew + 4;
    uint16_t nsec, opt_size;
    std::memcpy(&nsec, hdr + fh + 2, 2);
    std::memcpy(&img.pe_timestamp, hdr + fh + 4, 4);
    std::memcpy(&opt_size, hdr + fh + 16, 2);
    size_t table = fh + 20 + opt_size;
    for (size_t i = 0; i < std::min<size_t>(nsec, 32); ++i) {
        size_t off = table + i * 40;
        if (off + 40 > sizeof hdr) break;
        Section s;
        char name[9] = {};
        std::memcpy(name, hdr + off, 8);
        s.name = name;
        std::memcpy(&s.size, hdr + off + 8, 4);
        std::memcpy(&s.rva, hdr + off + 12, 4);
        std::memcpy(&s.characteristics, hdr + off + 36, 4);
        img.sections.push_back(std::move(s));
    }
}

}  // namespace

bool GameImage::matches_hash() const { return hash_prefix == kExpectedHashPrefix; }

std::optional<GameImage> detect_game_image() {
    auto m = coop::win::find_larp_image_module();
    if (!m) return std::nullopt;
    GameImage img;
    img.module_name = m->name;
    img.full_path = m->full_path;
    img.hash_prefix = hash_prefix_of(m->name);
    img.base = m->base;
    img.size = m->size;
    parse_pe(img);
    return img;
}

}  // namespace rage
