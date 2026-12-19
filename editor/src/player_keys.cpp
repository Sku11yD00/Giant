#include "player_keys.h"

#include "key_binds.h"

#include <algorithm>
#include <bitset>

namespace giant::editor {

using platform::Key;

namespace {

constexpr std::array<std::string_view, k_player_actions> k_action_names = {"forward", "back", "left", "right", "run", "jump", "down"};
constexpr std::array<std::string_view, k_player_actions> k_action_shown = {
    "walk forward (held into what can be climbed: climb)", "walk back", "step left", "step right", "run",
    "jump (held in water: swim up)", "held in water: swim down"};

bool real(Key key) { return key != Key::unknown && static_cast<usize>(key) < static_cast<usize>(Key::count); }

std::string shown(Key key) {
    const std::string_view n = key_name(key);
    return n.empty() ? std::string("none") : std::string(n);
}

} // namespace

std::string_view player_action_name(PlayerAction action) {
    const usize i = static_cast<usize>(action);
    return i < k_player_actions ? k_action_names[i] : std::string_view{};
}

std::optional<PlayerAction> player_action_from_name(std::string_view name) {
    for (usize i = 0; i < k_player_actions; ++i)
        if (k_action_names[i] == name) return static_cast<PlayerAction>(i);
    return std::nullopt;
}

std::string_view player_action_shown(PlayerAction action) {
    const usize i = static_cast<usize>(action);
    return i < k_player_actions ? k_action_shown[i] : std::string_view{};
}

bool key_kept_from_player(Key key) { return !real(key) || key == Key::escape; }

bool key_kept_from_moved_binds(Key key) {
    if (key_kept_from_player(key)) return true;
    switch (key) {
    case Key::left_ctrl:
    case Key::left_shift:
    case Key::left_alt:
    case Key::left_super:
    case Key::right_ctrl:
    case Key::right_shift:
    case Key::right_alt:
    case Key::right_super: return true;
    default: return false;
    }
}

PlayerKeys PlayerKeys::defaults() {
    PlayerKeys k;
    const auto set = [&](PlayerAction a, Key first, Key second = Key::unknown) { k.actions[static_cast<usize>(a)] = {first, second}; };
    set(PlayerAction::forward, Key::w);
    set(PlayerAction::back, Key::s);
    set(PlayerAction::left, Key::a);
    set(PlayerAction::right, Key::d);
    set(PlayerAction::run, Key::left_shift, Key::right_shift);
    set(PlayerAction::jump, Key::space);
    set(PlayerAction::down, Key::c);
    return k;
}

std::optional<PlayerAction> PlayerKeys::action_of(Key key) const {
    if (!real(key)) return std::nullopt;
    for (usize a = 0; a < k_player_actions; ++a)
        for (const Key k : actions[a])
            if (k == key) return static_cast<PlayerAction>(a);
    return std::nullopt;
}

bool PlayerKeys::held(PlayerAction action, Key key) const {
    const usize a = static_cast<usize>(action);
    return a < k_player_actions && real(key) && std::find(actions[a].begin(), actions[a].end(), key) != actions[a].end();
}

Key PlayerKeys::bind_key(std::string_view authored) const {
    for (const Moved& m : moved)
        if (m.from == authored) return m.to;
    return key_from_name(authored).value_or(Key::unknown);
}

const world::KeyBind* PlayerKeys::bind_of(Key key, std::span<const world::KeyBind> binds) const {
    if (!real(key) || action_of(key)) return nullptr; // (a move's key: the move wins)
    // A bind the player moved onto it, else one authored on it that was not moved away. (No
    // key_from_name per bind: a press is a few dozen comparisons.)
    for (const Moved& m : moved) {
        if (m.to != key) continue;
        for (const world::KeyBind& b : binds)
            if (b.key == m.from) return &b;
    }
    const std::string_view name = key_name(key);
    for (const world::KeyBind& b : binds) {
        if (b.key != name) continue;
        const bool away = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == b.key; });
        return away ? nullptr : &b;
    }
    return nullptr;
}

void PlayerKeys::move_bind(std::string_view authored, Key to) {
    // (A bind of another world moved onto the same key lets it go: the keys are one setting for every world.)
    if (to != Key::unknown)
        std::erase_if(moved, [&](const Moved& m) { return m.to == to && m.from != authored; });
    const auto it = std::find_if(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == authored; });
    if (key_from_name(authored) == to) { // (back where it was authored: nothing to keep)
        if (it != moved.end()) moved.erase(it);
        return;
    }
    if (it != moved.end()) it->to = to;
    else moved.push_back({std::string(authored), to});
}

std::string PlayerKeys::set_action(PlayerAction action, usize slot, Key key, std::span<const world::KeyBind> binds, KeyRefusal* refusal) {
    const auto refuse = [&](std::string_view code, Key other, std::string what, std::string text) {
        if (refusal != nullptr) *refusal = {std::string(code), key, other, std::move(what)};
        return text;
    };
    const usize a = static_cast<usize>(action);
    if (a >= k_player_actions || slot >= k_slots) return refuse("other", Key::unknown, {}, "no such move or slot");
    if (key != Key::unknown && key_kept_from_player(key))
        return refuse("not_for_move", Key::unknown, {}, "'" + shown(key) + "' is not for a move (Esc is the menus')");
    const Key old = actions[a][slot];
    if (key == old) return {};
    if (key != Key::unknown) {
        // Another move's: that one takes this slot's key.
        for (usize a2 = 0; a2 < k_player_actions; ++a2) {
            for (usize s2 = 0; s2 < k_slots; ++s2) {
                if (actions[a2][s2] != key) continue;
                actions[a2][s2] = old;
                actions[a][slot] = key;
                return {};
            }
        }
        // A bind's: it takes this slot's key (if a bind can be pressed with it).
        if (const world::KeyBind* b = bind_of(key, binds)) {
            if (old != Key::unknown && key_kept_from_moved_binds(old)) {
                const std::string& what = b->label.empty() ? b->command : b->label;
                return refuse("bind_cannot_take", old, what,
                              "'" + shown(key) + "' is the key of '" + what + "', which cannot take '" + shown(old) +
                                  "' in its place (a bind takes no modifier): give that one another key first");
            }
            const auto it = std::find_if(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == b->key; });
            if (it == moved.end() && moved.size() >= k_most_moved && key_from_name(b->key) != old)
                return refuse("too_many", Key::unknown, {}, "too many binds moved");
            move_bind(b->key, old);
        }
    }
    // (A bind of another world moved onto it lets it go.)
    if (key != Key::unknown) std::erase_if(moved, [&](const Moved& m) { return m.to == key; });
    actions[a][slot] = key;
    return {};
}

std::string PlayerKeys::set_bind(std::string_view authored, Key key, std::span<const world::KeyBind> binds, KeyRefusal* refusal) {
    const auto refuse = [&](std::string_view code, std::string text) {
        if (refusal != nullptr) *refusal = {std::string(code), key, Key::unknown, {}};
        return text;
    };
    const auto bind = std::find_if(binds.begin(), binds.end(), [&](const world::KeyBind& b) { return b.key == authored; });
    if (bind == binds.end()) return refuse("other", "no key is bound as '" + std::string(authored) + "' (get_key_binds lists them)");
    if (key != Key::unknown && key_kept_from_moved_binds(key)) {
        return refuse("not_for_bind", "'" + shown(key) + "' is not for a bind (Esc is the menus'; binds do not run with a modifier held)");
    }
    Key old = bind_key(authored);
    if (key == old) return {};
    if (action_of(old)) old = Key::unknown; // (a move took it since, in another world: the bind had none to give)
    const bool kept = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == authored; });
    if (!kept && moved.size() >= k_most_moved && key_from_name(authored) != key) return refuse("too_many", "too many binds moved");
    if (key != Key::unknown) {
        if (action_of(key)) {
            // A move's: it takes the key the bind had (and a bind of another world moved there lets it go).
            if (old != Key::unknown) std::erase_if(moved, [&](const Moved& m) { return m.to == old && m.from != authored; });
            for (auto& slots : actions)
                for (Key& k : slots)
                    if (k == key) k = old;
        } else {
            for (const world::KeyBind& o : binds) {
                if (o.key == authored || bind_key(o.key) != key) continue;
                const bool o_kept = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == o.key; });
                const usize adds = (!o_kept && key_from_name(o.key) != old ? 1u : 0u) + (!kept && key_from_name(authored) != key ? 1u : 0u);
                if (moved.size() + adds > k_most_moved) return refuse("too_many", "too many binds moved");
                move_bind(o.key, old);
                break;
            }
        }
    }
    move_bind(authored, key);
    return {};
}

PlayerKeys PlayerKeys::cleaned() const {
    PlayerKeys out;
    std::bitset<static_cast<usize>(Key::count)> taken;
    for (usize a = 0; a < k_player_actions; ++a) {
        for (usize s = 0; s < k_slots; ++s) {
            const Key k = actions[a][s];
            if (key_kept_from_player(k) || taken.test(static_cast<usize>(k))) continue;
            taken.set(static_cast<usize>(k));
            out.actions[a][s] = k;
        }
    }
    for (const Moved& m : moved) {
        if (out.moved.size() >= k_most_moved) break;
        const std::optional<Key> from = key_from_name(m.from);
        if (!from || m.to == *from) continue;
        if (std::any_of(out.moved.begin(), out.moved.end(), [&](const Moved& o) { return o.from == m.from; })) continue;
        if (m.to != Key::unknown) {
            if (key_kept_from_moved_binds(m.to) || taken.test(static_cast<usize>(m.to))) continue;
            taken.set(static_cast<usize>(m.to));
        }
        out.moved.push_back(m);
    }
    return out;
}

} // namespace giant::editor
