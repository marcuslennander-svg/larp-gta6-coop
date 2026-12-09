#include "proto/world_sync.h"

#include <algorithm>
#include <cmath>

namespace coop::world {
namespace {

float dist2(const Vec3f& a, const Vec3f& b) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

}  // namespace

std::vector<size_t> pick_nearest(const std::vector<Candidate>& cands, const std::vector<Vec3f>& players,
                                 float radius, size_t max_veh, size_t max_ped) {
    std::vector<size_t> out;
    if (players.empty()) return out;
    const float r2 = radius * radius;
    std::vector<bool> taken(cands.size(), false);
    for (uint8_t kind : {kWorldVehicle, kWorldPed}) {
        const size_t budget = kind == kWorldVehicle ? max_veh : max_ped;
        // One nearest-first list per player.
        std::vector<std::vector<std::pair<float, size_t>>> lists(players.size());
        for (size_t i = 0; i < cands.size(); ++i) {
            if (cands[i].kind != kind) continue;
            for (size_t p = 0; p < players.size(); ++p) {
                float d = dist2(cands[i].pos, players[p]);
                const float w = cands[i].weight;
                if (d <= r2) lists[p].push_back({d * w * w, i});
            }
        }
        for (auto& l : lists) std::sort(l.begin(), l.end());
        std::vector<size_t> at(players.size(), 0);
        size_t picked = 0;
        bool progress = true;
        while (picked < budget && progress) {
            progress = false;
            for (size_t p = 0; p < players.size() && picked < budget; ++p) {
                auto& l = lists[p];
                while (at[p] < l.size() && taken[l[at[p]].second]) ++at[p];
                if (at[p] < l.size()) {
                    size_t i = l[at[p]++].second;
                    taken[i] = true;
                    out.push_back(i);
                    ++picked;
                    progress = true;
                }
            }
        }
    }
    return out;
}

std::optional<uint16_t> IdMap::alloc(uint64_t now_ms) {
    // Ids released long enough ago become free again.
    std::erase_if(released_, [&](const auto& r) {
        if (now_ms - r.second < kIdReuseMs) return false;
        used_[r.first] = false;
        return true;
    });
    for (uint32_t n = 0; n < uint32_t(kLastHostId - kFirstHostId + 1); ++n) {
        uint16_t id = next_;
        next_ = next_ >= kLastHostId ? kFirstHostId : uint16_t(next_ + 1);
        if (!used_[id]) {
            used_[id] = true;
            return id;
        }
    }
    return std::nullopt;
}

std::optional<uint16_t> IdMap::id_for(uint64_t key, uint64_t model, uint64_t now_ms) {
    auto it = by_key_.find(key);
    if (it != by_key_.end()) {
        if (it->second.model == model) {
            it->second.seen_ms = now_ms;
            return it->second.id;
        }
        released_.push_back({it->second.id, now_ms});  // same address, another entity
        by_key_.erase(it);
    }
    auto id = alloc(now_ms);
    if (!id) return std::nullopt;
    by_key_[key] = Slot{*id, model, now_ms};
    return id;
}

std::vector<uint16_t> IdMap::forget_unseen(uint64_t now_ms, uint64_t forget_ms) {
    std::vector<uint16_t> gone;
    for (auto it = by_key_.begin(); it != by_key_.end();) {
        if (now_ms - it->second.seen_ms >= forget_ms) {
            gone.push_back(it->second.id);
            released_.push_back({it->second.id, now_ms});
            it = by_key_.erase(it);
        } else {
            ++it;
        }
    }
    return gone;
}

Vec3f VelocityTracker::update(uint64_t key, const Vec3f& pos, uint64_t now_ms) {
    auto it = prev_.find(key);
    if (it == prev_.end()) {
        prev_[key] = Prev{pos, {}, now_ms};
        return {};
    }
    Prev& p = it->second;
    const uint64_t dt_ms = now_ms - p.ms;
    if (dt_ms == 0) return p.vel;
    const float dt = float(dt_ms) / 1000.0f;
    Vec3f raw{(pos[0] - p.pos[0]) / dt, (pos[1] - p.pos[1]) / dt, (pos[2] - p.pos[2]) / dt};
    float speed2 = raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2];
    if (speed2 > 60.0f * 60.0f || dt_ms > 1500) {
        p.vel = {};
    } else {
        for (int i = 0; i < 3; ++i) p.vel[i] = p.vel[i] * 0.35f + raw[i] * 0.65f;
    }
    p.pos = pos;
    p.ms = now_ms;
    return p.vel;
}

void VelocityTracker::forget_older_than(uint64_t now_ms, uint64_t age_ms) {
    std::erase_if(prev_, [&](const auto& kv) { return now_ms - kv.second.ms > age_ms; });
}

std::vector<WorldEntities> split_scan(const std::vector<WorldEntity>& ents, uint32_t seq, uint32_t tick_ms) {
    std::vector<WorldEntities> out;
    const size_t parts = std::max<size_t>(1, (ents.size() + kMaxWorldEntities - 1) / kMaxWorldEntities);
    for (size_t p = 0; p < parts; ++p) {
        WorldEntities w;
        w.seq = seq;
        w.tick_ms = tick_ms;
        w.part = static_cast<uint8_t>(p);
        w.parts = static_cast<uint8_t>(parts);
        size_t from = p * kMaxWorldEntities, to = std::min(ents.size(), from + kMaxWorldEntities);
        w.entities.assign(ents.begin() + ptrdiff_t(from), ents.begin() + ptrdiff_t(to));
        out.push_back(std::move(w));
    }
    return out;
}

void TrackTable::apply(const WorldEntities& p, uint64_t now_ms) {
    ++packets_;
    for (const auto& e : p.entities) {
        if (e.id < kFirstHostId || e.id > kLastHostId) continue;
        auto it = tracks_.find(e.id);
        if (it != tracks_.end()) {
            // seq wraps after years at 5/s; a plain compare with a wrap window is enough.
            const uint32_t ahead = p.seq - it->second.seq;
            if (ahead == 0 || ahead > 0x80000000u) {
                if (ahead == 0) it->second.recv_ms = now_ms;
                continue;
            }
            it->second = Track{e, p.seq, now_ms};
        } else {
            tracks_.emplace(e.id, Track{e, p.seq, now_ms});
        }
    }
}

std::vector<uint16_t> TrackTable::expire(uint64_t now_ms, uint64_t after_ms) {
    std::vector<uint16_t> gone;
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        if (now_ms >= it->second.recv_ms && now_ms - it->second.recv_ms >= after_ms) {
            gone.push_back(it->first);
            it = tracks_.erase(it);
        } else {
            ++it;
        }
    }
    return gone;
}

Vec3f predict(const Track& t, uint64_t now_ms) {
    const auto& v = t.e.vel;
    float speed2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (speed2 < 0.05f * 0.05f || now_ms <= t.recv_ms) return t.e.pos;
    const float dt = float(std::min<uint64_t>(now_ms - t.recv_ms, kMaxExtrapolateMs)) / 1000.0f;
    return {t.e.pos[0] + v[0] * dt, t.e.pos[1] + v[1] * dt, t.e.pos[2] + v[2] * dt};
}

}  // namespace coop::world
