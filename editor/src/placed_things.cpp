#include "placed_things.h"

#include "editor_commands.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

ai::Json triple(const DVec3& p) { return ai::Json::array({p.x, p.y, p.z}); }

bool is_triple(const ai::Json& v) { return v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number(); }

// Where a shape's own point (metres from its middle, before its yaw) is in the world.
DVec3 turned(const PlacedShape& s, double x, double y, double z) {
    const double a = static_cast<double>(s.yaw_degrees) * 3.14159265358979323846 / 180.0;
    return {s.at.x + x * std::cos(a) + z * std::sin(a), s.at.y + y, s.at.z - x * std::sin(a) + z * std::cos(a)};
}

} // namespace

bool PlacedThings::add(PlacedKind kind) {
    if (kind.kind.empty() || kind.title.empty() || find(kind.kind) != nullptr) return false;
    if (!kind.count || !kind.row || !kind.fields || kind.set.empty() || kind.remove.empty()) return false;
    if (kind.icon == nullptr) kind.icon = "";
    if (kind.group.empty()) kind.group = "Other";
    const auto at = std::upper_bound(m_kinds.begin(), m_kinds.end(), kind.order, [](i32 order, const PlacedKind& k) { return order < k.order; });
    m_kinds.insert(at, std::move(kind));
    return true;
}

bool PlacedThings::remove(std::string_view kind) {
    return std::erase_if(m_kinds, [&](const PlacedKind& k) { return k.kind == kind; }) != 0;
}

bool PlacedThings::add_card(std::string_view kind, PlacedCard card) {
    if (kind.empty() || card.title.empty() || !card.draw) return false;
    if (std::any_of(m_cards.begin(), m_cards.end(), [&](const Card& c) { return c.kind == kind && c.card.title == card.title; })) return false;
    if (card.icon == nullptr) card.icon = "";
    const auto at = std::upper_bound(m_cards.begin(), m_cards.end(), card.order, [](i32 order, const Card& c) { return order < c.card.order; });
    m_cards.insert(at, Card{std::string(kind), std::move(card)});
    return true;
}

const PlacedKind* PlacedThings::find(std::string_view kind) const {
    for (const PlacedKind& k : m_kinds) {
        if (k.kind == kind) return &k;
    }
    return nullptr;
}

std::vector<const PlacedCard*> PlacedThings::cards(std::string_view kind) const {
    std::vector<const PlacedCard*> out;
    for (const Card& c : m_cards) {
        if (c.kind == kind) out.push_back(&c.card);
    }
    return out;
}

std::vector<std::string> PlacedThings::groups() const {
    std::vector<std::string> out;
    for (const PlacedKind& k : m_kinds) {
        if (!k.listed) continue;
        if (std::find(out.begin(), out.end(), k.group) == out.end()) out.push_back(k.group);
    }
    return out;
}

usize PlacedThings::total() const {
    usize n = 0;
    for (const PlacedKind& k : m_kinds) n += k.listed ? k.count() : 0;
    return n;
}

std::optional<usize> PlacedThings::index_of(const PlacedKind& kind, std::string_view name) {
    const usize n = kind.count();
    if (kind.index_by_name) {
        const std::optional<usize> i = kind.index_by_name(name);
        return i && *i < n ? i : std::nullopt;
    }
    for (usize i = 0; i < n; ++i) {
        if (kind.row(i).name == name) return i;
    }
    return std::nullopt;
}

std::string PlacedThings::new_name(const PlacedKind& kind, std::string_view title, usize first) {
    // (One of the first count + 1 numbers is free: found in one pass over the names.)
    const usize n = kind.count();
    std::vector<bool> taken(n + first + 1, false);
    const std::string start = std::string(title.empty() ? std::string_view(kind.title) : title) + " ";
    for (usize i = 0; i < n; ++i) {
        const std::string_view name = kind.row(i).name;
        if (!name.starts_with(start)) continue;
        usize number = 0;
        const std::string_view digits = name.substr(start.size());
        if (digits.empty() || digits.size() > 9 || digits[0] == '0') continue;
        bool all = true;
        for (const char c : digits) {
            if (c < '0' || c > '9') {
                all = false;
                break;
            }
            number = number * 10 + static_cast<usize>(c - '0');
        }
        if (all && number < taken.size()) taken[number] = true;
    }
    usize free = first;
    while ((free < taken.size() && taken[free]) || (kind.name_taken && kind.name_taken(start + std::to_string(free)))) ++free;
    return start + std::to_string(free);
}

std::string PlacedThings::copy_name(const PlacedKind& kind, std::string_view name) {
    std::string_view base = name;
    while (!base.empty() && base.back() >= '0' && base.back() <= '9') base.remove_suffix(1);
    // (Only a number of its own is one: "Gate 7", not "Gate7".)
    if (base.empty() || base.size() == name.size() || base.back() != ' ') base = name;
    while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
    constexpr usize k_longest = 48; // (a longer one has no room for a number in every kind's names)
    if (base.empty() || base.size() > k_longest) return new_name(kind);
    return new_name(kind, base, 2);
}

std::optional<PlacedCommand> PlacedThings::make_new(const PlacedKind& kind, const DVec3& at, const PlacedKind::Ready* ready) {
    const auto& fresh = ready != nullptr ? ready->fresh : kind.fresh;
    if (!fresh) return std::nullopt;
    PlacedCommand c{kind.create.empty() ? kind.set : kind.create, fresh(at)};
    c.args[kind.name_field] = new_name(kind, ready != nullptr ? std::string_view(ready->title) : std::string_view());
    return c;
}

std::optional<PlacedCommand> PlacedThings::copy_of(const PlacedKind& kind, usize index, const DVec3& by) {
    if (index >= kind.count()) return std::nullopt;
    if (kind.copy) {
        std::optional<PlacedCommand> made = kind.copy(index, by);
        if (made) made->args[kind.name_field] = copy_name(kind, kind.row(index).name);
        return made;
    }
    if (!kind.fresh) return std::nullopt;
    PlacedCommand c{kind.create.empty() ? kind.set : kind.create, kind.fields(index)};
    const auto moved = [&](ai::Json& p) {
        if (is_triple(p)) p = triple({p[0].get<double>() + by.x, p[1].get<double>() + by.y, p[2].get<double>() + by.z});
    };
    for (const char* field : {"position", "from", "to"}) {
        if (c.args.contains(field)) moved(c.args[field]);
    }
    if (c.args.contains("points") && c.args["points"].is_array()) {
        for (ai::Json& p : c.args["points"]) moved(p);
    }
    c.args[kind.name_field] = copy_name(kind, kind.row(index).name);
    return c;
}

PlacedCommand PlacedThings::change(const PlacedKind& kind, std::string_view name, std::string_view field, ai::Json value) {
    PlacedCommand c{kind.set, ai::Json::object()};
    c.args[kind.name_field] = std::string(name);
    c.args[std::string(field)] = std::move(value);
    return c;
}

PlacedCommand PlacedThings::take_away(const PlacedKind& kind, std::string_view name) {
    PlacedCommand c{kind.remove, ai::Json::object()};
    c.args[kind.name_field] = std::string(name);
    return c;
}

std::optional<PlacedFound> picked_placed(const EditorState& state) {
    if (!state.placed_pick || state.selected != 0) return std::nullopt;
    const PlacedKind* kind = state.placed.find(state.placed_pick->kind);
    if (kind == nullptr) return std::nullopt;
    const usize last = state.placed_pick->index;
    if (last < kind->count() && kind->row(last).name == state.placed_pick->name) return PlacedFound{kind, last};
    const std::optional<usize> index = PlacedThings::index_of(*kind, state.placed_pick->name);
    if (!index) return std::nullopt;
    state.placed_pick->index = *index;
    return PlacedFound{kind, *index};
}

std::optional<PlacedClick> hit_placed(const PlacedThings& placed, const Ray& ray, double max_distance) {
    std::optional<PlacedClick> nearest;
    for (const PlacedKind& k : placed.kinds()) {
        if (!k.hit) continue;
        const std::optional<PlacedHit> hit = k.hit(ray, nearest ? nearest->distance : max_distance);
        if (!hit || hit->index >= k.count() || !(hit->distance >= 0.0) || hit->distance > (nearest ? nearest->distance : max_distance)) continue;
        nearest = PlacedClick{{k.kind, std::string(k.row(hit->index).name), hit->part, hit->index}, hit->distance};
    }
    return nearest;
}

std::optional<PlacedReach> placed_reach(const PlacedKind& kind, usize index) {
    if (kind.shape) {
        const PlacedShape s = kind.shape(index);
        if (s.form == PlacedShape::Form::line && !s.points.empty()) {
            DVec3 lo = s.points[0], hi = s.points[0];
            for (const DVec3& p : s.points) {
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            const DVec3 d = hi - lo;
            return PlacedReach{lo + d * 0.5, std::max(1.0, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) * 0.5)};
        }
        const double x = static_cast<double>(s.size.x), y = static_cast<double>(s.size.y), z = static_cast<double>(s.size.z);
        if (s.form == PlacedShape::Form::box) return PlacedReach{s.at, std::max(1.0, std::sqrt(x * x + y * y + z * z) * 0.5)};
        if (s.form == PlacedShape::Form::ball || s.form == PlacedShape::Form::ring) return PlacedReach{s.at, std::max(1.0, x * 0.5)};
    }
    if (const PlacedRow row = kind.row(index); row.at) return PlacedReach{*row.at, 1.0};
    return std::nullopt;
}

std::vector<std::pair<DVec3, DVec3>> outline_of(const PlacedShape& s) {
    std::vector<std::pair<DVec3, DVec3>> lines;
    using Form = PlacedShape::Form;
    const double x = static_cast<double>(s.size.x) * 0.5, y = static_cast<double>(s.size.y) * 0.5, z = static_cast<double>(s.size.z) * 0.5;
    if (s.form == Form::box) {
        DVec3 c[8];
        for (int i = 0; i < 8; ++i) c[i] = turned(s, (i & 1) ? x : -x, (i & 2) ? y : -y, (i & 4) ? z : -z);
        for (int i = 0; i < 8; ++i) {
            for (const int bit : {1, 2, 4}) {
                if ((i & bit) == 0) lines.emplace_back(c[i], c[i | bit]);
            }
        }
    } else if (s.form == Form::ball || s.form == Form::ring) {
        constexpr int k_steps = 48;
        for (int ring = 0; ring < (s.form == Form::ball ? 3 : 1); ++ring) {
            const auto at = [&](int i) {
                const double a = 6.283185307179586 * i / k_steps;
                const double u = x * std::cos(a), v = x * std::sin(a);
                return ring == 0 ? DVec3{s.at.x + u, s.at.y, s.at.z + v} : ring == 1 ? DVec3{s.at.x + u, s.at.y + v, s.at.z} : DVec3{s.at.x, s.at.y + u, s.at.z + v};
            };
            for (int i = 0; i < k_steps; ++i) lines.emplace_back(at(i), at(i + 1));
        }
    } else if (s.form == Form::line) {
        // (A long one drawn by at most 512 of its points: it is a guide, not the thing itself.)
        const usize step = std::max<usize>(1, s.points.size() / 512);
        for (usize i = 0; i + 1 < s.points.size(); i += step) lines.emplace_back(s.points[i], s.points[std::min(i + step, s.points.size() - 1)]);
    }
    if (s.faces) {
        // An arrow from its middle the way it looks (yaw 0 looks down -Z, as the camera does).
        const double length = std::max(1.0, x);
        const double yaw = static_cast<double>(s.yaw_degrees) * 3.14159265358979323846 / 180.0;
        const double pitch = static_cast<double>(s.pitch_degrees) * 3.14159265358979323846 / 180.0;
        const DVec3 ahead{-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        const DVec3 side{std::cos(yaw), 0.0, -std::sin(yaw)};
        const DVec3 tip = s.at + ahead * length;
        lines.emplace_back(s.at, tip);
        lines.emplace_back(tip, tip - ahead * (length * 0.25) + side * (length * 0.15));
        lines.emplace_back(tip, tip - ahead * (length * 0.25) - side * (length * 0.15));
    }
    return lines;
}

Vec3 sized_alike(const Vec3& from, const Vec3& to) {
    const float now[3] = {to.x, to.y, to.z}, was[3] = {from.x, from.y, from.z};
    float most = 0.0f, width = from.x;
    for (int k = 0; k < 3; ++k) {
        const float change = std::abs(now[k] / std::max(was[k], 1e-6f) - 1.0f);
        if (change <= most) continue;
        most = change;
        width = now[k];
    }
    return {width, width, width};
}

} // namespace giant::editor
