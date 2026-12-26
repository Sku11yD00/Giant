#include "giant/world/road_props.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <unordered_map>

namespace giant::world {

const char* to_string(RoadPropPlacing placing) {
    switch (placing) {
    case RoadPropPlacing::spaced: return "spaced";
    case RoadPropPlacing::bends: return "bends";
    case RoadPropPlacing::drops: return "drops";
    case RoadPropPlacing::guards: return "guards";
    }
    return "spaced";
}

const char* to_string(RoadPropSide side) {
    switch (side) {
    case RoadPropSide::left: return "left";
    case RoadPropSide::right: return "right";
    case RoadPropSide::both: return "both";
    case RoadPropSide::alternate: return "alternate";
    case RoadPropSide::outside: return "outside";
    }
    return "right";
}

std::optional<RoadPropPlacing> road_prop_placing_from_string(std::string_view name) {
    for (const RoadPropPlacing p : {RoadPropPlacing::spaced, RoadPropPlacing::bends, RoadPropPlacing::drops, RoadPropPlacing::guards}) {
        if (name == to_string(p)) return p;
    }
    return std::nullopt;
}

std::optional<RoadPropSide> road_prop_side_from_string(std::string_view name) {
    for (const RoadPropSide s : {RoadPropSide::left, RoadPropSide::right, RoadPropSide::both, RoadPropSide::alternate,
                                 RoadPropSide::outside}) {
        if (name == to_string(s)) return s;
    }
    return std::nullopt;
}

std::string road_prop_rule_problem(const RoadPropRule& r) {
    if (r.kit.empty()) return "a road prop rule needs a kit";
    if (!(r.spacing >= 0.5f && r.spacing <= 1000.0f)) return "a road prop rule's spacing must be 0.5 to 1000 metres";
    if (!(r.offset >= -32.0f && r.offset <= 64.0f)) return "a road prop rule's offset must be -32 to 64 metres";
    if (!std::isfinite(r.turn) || std::abs(r.turn) > 7.0f) return "a road prop rule's turn must be within a full turn (radians)";
    if (!(r.start >= 0.0f && r.start <= 1000.0f)) return "a road prop rule's start must be 0 to 1000 metres";
    if (!(r.jitter >= 0.0f && r.jitter <= 0.45f)) return "a road prop rule's jitter must be 0 to 0.45";
    if (!(r.speed >= 10.0f && r.speed <= 300.0f)) return "a road prop rule's speed must be 10 to 300 km/h";
    if (!(r.lead >= 0.0f && r.lead <= 100.0f)) return "a road prop rule's lead must be 0 to 100 metres";
    if (!(r.drop >= 0.25f && r.drop <= 100.0f)) return "a road prop rule's drop must be 0.25 to 100 metres";
    if (!(r.drop_reach >= 1.0f && r.drop_reach <= 32.0f)) return "a road prop rule's drop_reach must be 1 to 32 metres";
    if (!(r.wire_height >= 0.5f && r.wire_height <= 60.0f)) return "a road prop rule's wire_height must be 0.5 to 60 metres";
    if (!(r.wire_sag >= 0.0f && r.wire_sag <= 0.2f)) return "a road prop rule's wire_sag must be 0 to 0.2";
    if (r.wire_count < 1 || r.wire_count > 6) return "a road prop rule's wire_count must be 1 to 6";
    if (!(r.wire_spread >= 0.0f && r.wire_spread <= 10.0f)) return "a road prop rule's wire_spread must be 0 to 10 metres";
    return {};
}

std::string road_props_problem(const std::vector<RoadPropRule>& rules, const std::vector<RoadPropChange>& changes) {
    if (rules.size() > k_max_road_prop_rules) {
        return "a path takes at most " + std::to_string(k_max_road_prop_rules) + " road prop rules";
    }
    if (changes.size() > k_max_road_prop_changes) {
        return "a path takes at most " + std::to_string(k_max_road_prop_changes) + " changed road props";
    }
    for (const RoadPropRule& r : rules) {
        if (std::string problem = road_prop_rule_problem(r); !problem.empty()) return problem;
        if (r.kit.size() > 128) return "a road prop rule's kit name is too long";
    }
    std::vector<u64> named;
    named.reserve(changes.size());
    for (const RoadPropChange& c : changes) {
        if (c.rule >= rules.size()) return "a changed road prop names a rule the path does not have";
        if (!(std::abs(c.dx) <= 64.0f && std::abs(c.dz) <= 64.0f)) return "a changed road prop moves at most 64 metres";
        if (!std::isfinite(c.turn) || std::abs(c.turn) > 7.0f) return "a changed road prop's turn must be within a full turn (radians)";
        if (c.kit.size() > 128) return "a changed road prop's kit name is too long";
        named.push_back((u64{c.rule} << 32) | c.slot);
    }
    std::sort(named.begin(), named.end());
    if (std::adjacent_find(named.begin(), named.end()) != named.end()) return "a road prop is changed twice";
    return {};
}

namespace {

u64 mix(u64 h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

// A unit number from a seed and a count.
float unit(u32 seed, u64 k) { return static_cast<float>(mix((u64{seed} << 32) ^ k ^ 0x9e3779b97f4a7c15ull) >> 40) * (1.0f / 16777216.0f); }

struct At {
    double x = 0.0, z = 0.0;
    double tx = 1.0, tz = 0.0; // the way it runs there
    double half = 0.0;         // half its width
};

// The line at metre `along` (held to its ends).
At at(std::span<const RecipePathSample> line, double along) {
    const auto next = std::upper_bound(line.begin(), line.end(), along,
                                       [](double a, const RecipePathSample& s) { return a < s.along; });
    usize b = static_cast<usize>(next - line.begin());
    b = std::clamp<usize>(b, 1, line.size() - 1);
    const RecipePathSample &p = line[b - 1], &q = line[b];
    const double span = q.along - p.along;
    const double t = span > 0.0 ? std::clamp((along - p.along) / span, 0.0, 1.0) : 0.0;
    At out;
    out.x = p.x + (q.x - p.x) * t;
    out.z = p.z + (q.z - p.z) * t;
    out.half = 0.5 * (static_cast<double>(p.width) + static_cast<double>(q.width - p.width) * t);
    const double dx = q.x - p.x, dz = q.z - p.z;
    const double len = std::sqrt(dx * dx + dz * dz);
    if (len > 0.0) {
        out.tx = dx / len;
        out.tz = dz / len;
    }
    return out;
}

constexpr double k_straight = 1.0e9;
constexpr usize k_most_places = 1u << 18; // (a 65 km path at half a metre is 131,072 a side)

u64 slot_key(u32 rule, u32 slot) { return (u64{rule} << 32) | slot; }

} // namespace

double road_line_radius(std::span<const RecipePathSample> line, double along, bool& left) {
    left = false;
    if (line.size() < 3) return k_straight;
    const double total = line.back().along;
    const double reach = std::min(10.0, 0.5 * total);
    const double mid = std::clamp(along, reach, std::max(reach, total - reach));
    const At a = at(line, mid - reach), b = at(line, mid), c = at(line, mid + reach);
    const double ux = b.x - a.x, uz = b.z - a.z, vx = c.x - b.x, vz = c.z - b.z;
    const double ul = std::sqrt(ux * ux + uz * uz), vl = std::sqrt(vx * vx + vz * vz);
    if (!(ul > 1e-6 && vl > 1e-6)) return k_straight;
    const double cross = ux * vz - uz * vx; // (over 0: it turns right, toward (-tz, tx))
    const double angle = std::atan2(std::abs(cross), ux * vx + uz * vz);
    if (!(angle > 1e-9)) return k_straight;
    left = cross < 0.0;
    return 0.5 * (ul + vl) / angle;
}

namespace {
constexpr double k_square = 32.0;
CellCoord square_of(double x, double z) {
    return {static_cast<i32>(std::floor(x / k_square)), static_cast<i32>(std::floor(z / k_square))};
}
} // namespace

namespace {

// Calls `each(square, a, b)` for each piece of a path's line and every square within its reach and a margin of up to 2 m.
template <typename Each> void each_piece_square(const SurfacedPath& path, const Each& each) {
    for (usize k = 0; k + 1 < path.line.size(); ++k) {
        const RecipePathSample &a = path.line[k], &b = path.line[k + 1];
        const double half = 0.5 * static_cast<double>(std::max(a.width, b.width));
        const CellCoord lo = square_of(std::min(a.x, b.x) - half - 2.0, std::min(a.z, b.z) - half - 2.0);
        const CellCoord hi = square_of(std::max(a.x, b.x) + half + 2.0, std::max(a.z, b.z) + half + 2.0);
        for (i32 z = lo.z; z <= hi.z; ++z) {
            for (i32 x = lo.x; x <= hi.x; ++x) each(CellCoord{x, z}, a, b);
        }
    }
}

} // namespace

RoadPropRoads::RoadPropRoads(std::span<const SurfacedPath> paths) : m_paths(paths) {
    for (u32 p = 0; p < paths.size(); ++p) add(p);
}

void RoadPropRoads::add(u32 path) {
    each_piece_square(m_paths[path], [&](CellCoord c, const RecipePathSample& a, const RecipePathSample& b) {
        const double half = 0.5 * static_cast<double>(std::max(a.width, b.width));
        m_squares[c].push_back({a.x, a.z, b.x, b.z, half, 0.5 * (a.along + b.along), path});
    });
}

void RoadPropRoads::follow(std::span<const SurfacedPath> paths, const PathsChange& change) {
    m_paths = paths;
    if (change.renumbered) {
        m_squares.clear();
        for (u32 p = 0; p < paths.size(); ++p) add(p);
        return;
    }
    for (usize i = 0; i < change.changed.size(); ++i) {
        const u32 k = change.changed[i];
        each_piece_square(change.was[i], [&](CellCoord c, const RecipePathSample&, const RecipePathSample&) {
            const auto square = m_squares.find(c);
            if (square == m_squares.end()) return;
            std::erase_if(square->second, [k](const Piece& p) { return p.path == k; });
            if (square->second.empty()) m_squares.erase(square);
        });
        add(k);
    }
}

bool RoadPropRoads::taken(const std::vector<RecipePathPoint>& own, double x, double z, double along, double margin) const {
    const auto square = m_squares.find(square_of(x, z));
    if (square == m_squares.end()) return false;
    u32 asked = ~0u;
    bool is_own = false;
    for (const Piece& p : square->second) {
        const double dx = p.bx - p.ax, dz = p.bz - p.az;
        const double len2 = dx * dx + dz * dz;
        const double t = len2 > 0.0 ? std::clamp(((x - p.ax) * dx + (z - p.az) * dz) / len2, 0.0, 1.0) : 0.0;
        const double ox = x - (p.ax + dx * t), oz = z - (p.az + dz * t), reach = p.half + std::min(margin, 2.0);
        if (ox * ox + oz * oz >= reach * reach) continue;
        if (p.path != asked) {
            asked = p.path;
            is_own = m_paths[p.path].points == own;
        }
        // (The road right beside it is its own; where that comes back past the place, on the
        // surface itself, it is as another.)
        if (is_own && (std::abs(p.along - along) < p.half + 8.0 || ox * ox + oz * oz >= p.half * p.half)) continue;
        return true;
    }
    return false;
}

std::vector<RoadPropPlace> road_prop_places(std::span<const RecipePathSample> line, std::span<const RoadPropRule> rules,
                                            std::span<const RoadPropChange> changes, const RoadPropGround& ground,
                                            const RoadPropTaken& taken, const RoadPropSpan& span) {
    std::vector<RoadPropPlace> out;
    if (line.size() < 2 || !(line.back().along > 0.0)) return out;
    const double total = line.back().along;
    std::unordered_map<u64, const RoadPropChange*> changed;
    changed.reserve(changes.size());
    for (const RoadPropChange& c : changes) changed[slot_key(c.rule, c.slot)] = &c;
    std::vector<u8> marks; // per grid place: bit 0 the left side wanted, bit 1 the right
    for (u32 r = 0; r < rules.size(); ++r) {
        const RoadPropRule& rule = rules[r];
        if (rule.kit.empty() || !(rule.spacing >= 0.5f)) continue;
        if (span.only_rule != ~0u && span.only_rule != r) continue;
        const double spacing = static_cast<double>(rule.spacing), start = static_cast<double>(rule.start);
        if (start > total) continue;
        const usize count = std::min<usize>(static_cast<usize>((total - start) / spacing) + 1, k_most_places);
        // The places asked for: [first, last) of the grid.
        const auto grid = [&](double along) {
            const double k = std::ceil((along - start) / spacing - 1e-9);
            return k <= 0.0 ? usize{0} : k >= static_cast<double>(count) ? count : static_cast<usize>(k);
        };
        const usize first = grid(span.from), last = std::max(first, grid(span.to));
        if (first == last) continue;
        const auto place = [&](usize k, bool left, double along) {
            if (out.size() >= k_most_places) return;
            const u32 slot = static_cast<u32>(k * 2 + (left ? 1 : 0));
            const RoadPropChange* change = nullptr;
            if (const auto c = changed.find(slot_key(r, slot)); c != changed.end()) change = c->second;
            if (change != nullptr && change->removed) return;
            At p = at(line, along);
            const double side = left ? -1.0 : 1.0; // (right of the way it runs: (-tz, tx))
            double reach = p.half + static_cast<double>(rule.offset);
            const auto on_road = [&](const At& s, double r_, double m) { return taken(s.x - s.tz * side * r_, s.z + s.tx * side * r_, m); };
            if (taken && on_road(p, reach, along)) {
                // (One changed by hand is never left out: its change says where from there.)
                if (rule.placing != RoadPropPlacing::spaced && change == nullptr) return;
                bool free = false;
                const double most = rule.placing == RoadPropPlacing::spaced ? std::min(0.45 * spacing, 30.0) : 0.0;
                for (double d = 1.0; d <= most && !free; d += 1.0) {
                    for (const double to : {along + d, along - d}) {
                        if (free || to < 0.0 || to > total) continue;
                        const At moved = at(line, to);
                        const double r_ = moved.half + static_cast<double>(rule.offset);
                        if (on_road(moved, r_, to)) continue;
                        p = moved;
                        reach = r_;
                        along = to;
                        free = true;
                    }
                }
                if (!free && change == nullptr) return;
            }
            RoadPropPlace made;
            made.rule = r;
            made.slot = slot;
            made.x = p.x - p.tz * side * reach;
            made.z = p.z + p.tx * side * reach;
            double yaw = std::atan2(p.tz, p.tx) + (left ? std::numbers::pi : 0.0) + static_cast<double>(rule.turn);
            made.kit = rule.kit;
            if (change != nullptr) {
                made.x += static_cast<double>(change->dx);
                made.z += static_cast<double>(change->dz);
                yaw += static_cast<double>(change->turn);
                if (!change->kit.empty()) made.kit = change->kit;
                made.changed = true;
            }
            made.yaw = static_cast<float>(std::remainder(yaw, 2.0 * std::numbers::pi));
            made.along = static_cast<float>(along);
            made.aside = static_cast<float>(reach);
            made.left = left;
            out.push_back(made);
        };
        if (rule.placing == RoadPropPlacing::spaced) {
            for (usize k = first; k < last; ++k) {
                double along = start + static_cast<double>(k) * spacing;
                if (rule.jitter > 0.0f) {
                    along += (static_cast<double>(unit(rule.seed, k)) * 2.0 - 1.0) * static_cast<double>(rule.jitter) * spacing;
                    along = std::clamp(along, 0.0, total);
                }
                switch (rule.side) {
                case RoadPropSide::left: place(k, true, along); break;
                case RoadPropSide::right: place(k, false, along); break;
                case RoadPropSide::both:
                    place(k, true, along);
                    place(k, false, along);
                    break;
                case RoadPropSide::alternate: place(k, k % 2 == 0, along); break;
                case RoadPropSide::outside: {
                    bool turns_left = false;
                    const double radius = road_line_radius(line, along, turns_left);
                    place(k, radius < 2000.0 && !turns_left, along); // (a right turn's outside is the left)
                    break;
                }
                }
            }
            continue;
        }
        // Guards: the grid places wanted (a tight bend's outside, a side with a drop), then
        // those within the lead of one.
        // (Looked for as far past the places asked for as the lead reaches; marks[i] is place m0 + i.)
        const usize lead = static_cast<usize>(std::ceil(static_cast<double>(rule.lead) / spacing));
        const usize m0 = first > lead ? first - lead : 0, m1 = std::min(count, last + lead);
        marks.assign(m1 - m0, 0);
        if (rule.placing != RoadPropPlacing::drops) {
            const double tight = static_cast<double>(road_bend_radius(rule.speed));
            for (usize k = m0; k < m1; ++k) {
                bool turns_left = false;
                const double along = start + static_cast<double>(k) * spacing;
                if (road_line_radius(line, along, turns_left) < tight) marks[k - m0] = turns_left ? 2 : 1;
            }
        }
        if (rule.placing != RoadPropPlacing::bends && ground) {
            const bool lefts = rule.side != RoadPropSide::right, rights = rule.side != RoadPropSide::left;
            for (usize k = m0; k < m1; ++k) {
                const At p = at(line, start + static_cast<double>(k) * spacing);
                for (const bool left : {true, false}) {
                    if (left ? !lefts : !rights) continue;
                    const double side = left ? -1.0 : 1.0;
                    const auto height = [&](double reach) { return ground(p.x - p.tz * side * reach, p.z + p.tx * side * reach); };
                    const std::optional<double> edge = height(p.half);
                    if (!edge) continue;
                    double lowest = *edge;
                    for (const double part : {0.5, 1.0}) {
                        if (const auto h = height(p.half + part * static_cast<double>(rule.drop_reach))) lowest = std::min(lowest, *h);
                    }
                    if (*edge - lowest >= static_cast<double>(rule.drop)) marks[k - m0] |= left ? 1 : 2;
                }
            }
        }
        if (lead > 0) {
            // (Each side's distance to its nearest wanted place, there and back.)
            for (const u8 bit : {u8{1}, u8{2}}) {
                usize since = lead + 1;
                std::vector<u8> led(marks.size(), 0);
                for (usize k = 0; k < marks.size(); ++k) {
                    since = (marks[k] & bit) != 0 ? 0 : since + 1;
                    if (since <= lead) led[k] = 1;
                }
                since = lead + 1;
                for (usize k = marks.size(); k-- > 0;) {
                    since = (marks[k] & bit) != 0 ? 0 : since + 1;
                    if (since <= lead) led[k] = 1;
                }
                for (usize k = 0; k < marks.size(); ++k) {
                    if (led[k] != 0) marks[k] |= bit;
                }
            }
        }
        for (usize k = first; k < last; ++k) {
            const double along = start + static_cast<double>(k) * spacing;
            if ((marks[k - m0] & 1) != 0) place(k, true, along);
            if ((marks[k - m0] & 2) != 0) place(k, false, along);
        }
    }
    return out;
}

std::vector<RoadPropWire> road_prop_wires(std::span<const RoadPropPlace> places, std::span<const RoadPropRule> rules) {
    std::vector<RoadPropWire> out;
    // (A rule's places come together, along the path: the last one on each side is the one before.)
    u32 rule = ~0u;
    i64 last[2] = {-1, -1};
    for (u32 i = 0; i < places.size(); ++i) {
        const RoadPropPlace& p = places[i];
        if (p.rule != rule) {
            rule = p.rule;
            last[0] = last[1] = -1;
        }
        if (p.rule >= rules.size()) continue;
        const RoadPropRule& r = rules[p.rule];
        if (!r.wires || r.placing != RoadPropPlacing::spaced) continue;
        // (Alternating sides, the wire crosses the road from each to the next: one run.)
        const usize side = r.side == RoadPropSide::alternate || r.side == RoadPropSide::outside ? 0 : (p.left ? 1 : 0);
        if (last[side] >= 0) {
            const RoadPropPlace& before = places[static_cast<usize>(last[side])];
            // (Past a crossing each end may have moved nearly half a spacing.)
            const float most = r.spacing * (1.95f + 2.0f * r.jitter);
            if (p.along - before.along <= most) out.push_back({p.rule, static_cast<u32>(last[side]), i});
        }
        last[side] = i;
    }
    return out;
}

std::vector<DVec3> road_prop_wire_line(const DVec3& a, const DVec3& b, float sag, u32 points) {
    points = std::max<u32>(points, 2);
    std::vector<DVec3> out(points);
    const double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const double span = std::sqrt(dx * dx + dz * dz);
    for (u32 i = 0; i < points; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(points - 1);
        out[i] = {a.x + dx * t, a.y + dy * t - 4.0 * static_cast<double>(sag) * span * t * (1.0 - t), a.z + dz * t};
    }
    return out;
}

} // namespace giant::world
