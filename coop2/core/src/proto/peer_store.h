#pragma once
// Host-authoritative Player 2 save (data-<slot>\peers\<name>.ini). Same file format as the
// Rust mod's HostPeerStore (profile.rs), so saves made by v4.x keep loading.
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "proto/packet.h"

namespace coop {

std::string peer_save_to_ini(std::string_view peer_name, const PeerSaveRestore& d);
PeerSaveRestore peer_save_from_ini(std::string_view text);
// ASCII letters/digits kept, everything else '_' ; empty -> "Player2".
std::string peer_file_stem(std::string_view peer_name);

class PeerStore {
public:
    explicit PeerStore(std::filesystem::path dir) : dir_(std::move(dir)) {}
    std::filesystem::path file(std::string_view peer_name) const;
    std::optional<PeerSaveRestore> load(std::string_view peer_name) const;
    // Error text on failure.
    std::optional<std::string> save(std::string_view peer_name, const PeerSaveRestore& d) const;
    const std::filesystem::path& dir() const { return dir_; }

private:
    std::filesystem::path dir_;
};

}  // namespace coop
