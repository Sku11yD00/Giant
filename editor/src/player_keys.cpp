#include "player_keys.h"

#include "key_binds.h"

#include <algorithm>
#include <bitset>

namespace giant::editor {

using platform::Key;

namespace {

constexpr std::array<std::string_view, k_player_actions> k_action_names = {"forward", "back", "left", "right", "run", "jump", "down", "use"};
bool real(Key key) { return key != Key::unknown && static_cast<usize>(key) < static_cast<usize>(Key::count); }

// The move that keeps `key` from the binds: any but use (its key runs a bind while no use point is shown).
std::optional<PlayerAction> keeping_move(const PlayerKeys& keys, Key key) {
    const std::optional<PlayerAction> move = keys.action_of(key);
    return move && *move != PlayerAction::use ? move : std::nullopt;
}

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
    const auto set = [&](PlayerAction a, Key first, Key second = Key::unknown, Key pad = Key::unknown) {
        k.actions[static_cast<usize>(a)] = {first, second, pad};
    };
    set(PlayerAction::forward, Key::w);
    set(PlayerAction::back, Key::s);
    set(PlayerAction::left, Key::a);
    set(PlayerAction::right, Key::d);
    // (A gamepad walks and looks with its sticks; its buttons are each move's third key.)
    set(PlayerAction::run, Key::left_shift, Key::right_shift, Key::pad_left_stick);
    set(PlayerAction::jump, Key::space, Key::unknown, Key::pad_a);
    set(PlayerAction::down, Key::c, Key::unknown, Key::pad_b);
    set(PlayerAction::use, Key::e, Key::unknown, Key::pad_x);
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

bool PlayerKeys::moves(Key key) const {
    return real(key) && std::any_of(actions.begin(), actions.end(), [key](const auto& keys) { return std::find(keys.begin(), keys.end(), key) != keys.end(); });
}

Key PlayerKeys::bind_key(std::string_view authored) const {
    for (const Moved& m : moved)
        if (m.from == authored) return m.to;
    return key_from_name(authored).value_or(Key::unknown);
}

const world::KeyBind* PlayerKeys::bind_of(Key key, std::span<const world::KeyBind> binds) const {
    // (A move's key: the move wins. But use's: it takes its key only while a use point is shown, KeyBinds::use_shown.)
    if (!real(key) || keeping_move(*this, key)) return nullptr;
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
    const auto refuse = [&](KeyRefusalCode code, Key other, std::string what, std::string text) {
        if (refusal != nullptr) *refusal = {code, key, other, std::move(what)};
        return text;
    };
    const usize a = static_cast<usize>(action);
    if (a >= k_player_actions || slot >= k_slots) return refuse(KeyRefusalCode::other, Key::unknown, {}, "no such move or slot");
    if (key != Key::unknown && key_kept_from_player(key))
        return refuse(KeyRefusalCode::not_for_move, Key::unknown, {}, "'" + shown(key) + "' is not for a move (Esc is the menus')");
    const Key old = actions[a][slot];
    if (key == old) return {};
    // (Use shares its key with a bind: putting use on a bind's key moves no bind, and a move that takes
    // use's key gives its old one to use and to a bind that was on it alike.)
    const bool is_use = action == PlayerAction::use;
    Key* from_use = nullptr;
    if (key != Key::unknown) {
        // Another move's: that one takes this slot's key.
        for (usize a2 = 0; a2 < k_player_actions && from_use == nullptr; ++a2) {
            for (usize s2 = 0; s2 < k_slots; ++s2) {
                if (actions[a2][s2] != key) continue;
                if (static_cast<PlayerAction>(a2) == PlayerAction::use && !is_use) {
                    from_use = &actions[a2][s2];
                    break;
                }
                // (Use taking a move's key: a bind that shared use's old key goes with use, not with the move.)
                if (const world::KeyBind* shared = is_use && a2 != a && old != Key::unknown ? bind_of(old, binds) : nullptr) {
                    const bool kept = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == shared->key; });
                    if (!kept && moved.size() >= k_most_moved && key_from_name(shared->key) != key)
                        return refuse(KeyRefusalCode::too_many, Key::unknown, {}, "too many binds moved");
                    if (key_kept_from_moved_binds(key)) {
                        const std::string& what = shared->label.empty() ? shared->command : shared->label;
                        return refuse(KeyRefusalCode::bind_cannot_take, key, what,
                                      "'" + shown(old) + "' is also the key of '" + what + "', which cannot take '" + shown(key) +
                                          "' (a bind takes no modifier): give that one another key first");
                    }
                    const std::string authored = shared->key;
                    actions[a2][s2] = Key::unknown; // (so the bind's move sees K free of a keeping move)
                    move_bind(authored, key);
                }
                // (A bind of another world moved onto the key the move now has lets it go.)
                if (is_use && a2 != a && old != Key::unknown) std::erase_if(moved, [&](const Moved& m) { return m.to == old; });
                actions[a2][s2] = old;
                actions[a][slot] = key;
                return {};
            }
        }
        // A bind's: it takes this slot's key (if a bind can be pressed with it).
        if (const world::KeyBind* b = is_use ? nullptr : bind_of(key, binds)) {
            if (old != Key::unknown && key_kept_from_moved_binds(old)) {
                const std::string& what = b->label.empty() ? b->command : b->label;
                return refuse(KeyRefusalCode::bind_cannot_take, old, what,
                              "'" + shown(key) + "' is the key of '" + what + "', which cannot take '" + shown(old) +
                                  "' in its place (a bind takes no modifier): give that one another key first");
            }
            const auto it = std::find_if(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == b->key; });
            if (it == moved.end() && moved.size() >= k_most_moved && key_from_name(b->key) != old)
                return refuse(KeyRefusalCode::too_many, Key::unknown, {}, "too many binds moved");
            move_bind(b->key, old);
        }
    }
    // (A bind of another world moved onto it lets it go.)
    if (key != Key::unknown && !is_use) std::erase_if(moved, [&](const Moved& m) { return m.to == key; });
    if (from_use != nullptr) *from_use = old;
    actions[a][slot] = key;
    return {};
}

std::string PlayerKeys::set_bind(std::string_view authored, Key key, std::span<const world::KeyBind> binds, KeyRefusal* refusal) {
    const auto refuse = [&](KeyRefusalCode code, std::string text) {
        if (refusal != nullptr) *refusal = {code, key, Key::unknown, {}};
        return text;
    };
    const auto bind = std::find_if(binds.begin(), binds.end(), [&](const world::KeyBind& b) { return b.key == authored; });
    if (bind == binds.end()) return refuse(KeyRefusalCode::other, "no key is bound as '" + std::string(authored) + "' (get_key_binds lists them)");
    if (key != Key::unknown && key_kept_from_moved_binds(key)) {
        return refuse(KeyRefusalCode::not_for_bind, "'" + shown(key) + "' is not for a bind (Esc is the menus'; binds do not run with a modifier held)");
    }
    Key old = bind_key(authored);
    if (key == old) return {};
    if (keeping_move(*this, old)) old = Key::unknown; // (a move took it since, in another world: the bind had none to give)
    const bool kept = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == authored; });
    if (!kept && moved.size() >= k_most_moved && key_from_name(authored) != key) return refuse(KeyRefusalCode::too_many, "too many binds moved");
    if (key != Key::unknown) {
        if (keeping_move(*this, key)) {
            // A move's: it takes the key the bind had (and a bind of another world moved there lets it go).
            if (old != Key::unknown) std::erase_if(moved, [&](const Moved& m) { return m.to == old && m.from != authored; });
            // (Use, if it shared the bind's old key, shares its new one: the move has the old one alone.)
            for (usize a = 0; a < k_player_actions; ++a) {
                const bool is_use = static_cast<PlayerAction>(a) == PlayerAction::use;
                for (Key& k : actions[a]) {
                    if (k == key && !is_use) k = old;
                    else if (is_use && old != Key::unknown && k == old) k = key;
                }
            }
        } else {
            for (const world::KeyBind& o : binds) {
                if (o.key == authored || bind_key(o.key) != key) continue;
                const bool o_kept = std::any_of(moved.begin(), moved.end(), [&](const Moved& m) { return m.from == o.key; });
                const usize adds = (!o_kept && key_from_name(o.key) != old ? 1u : 0u) + (!kept && key_from_name(authored) != key ? 1u : 0u);
                if (moved.size() + adds > k_most_moved) return refuse(KeyRefusalCode::too_many, "too many binds moved");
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
    std::bitset<static_cast<usize>(Key::count)> taken, by_use;
    for (usize a = 0; a < k_player_actions; ++a) {
        const bool is_use = static_cast<PlayerAction>(a) == PlayerAction::use; // (the last move: its keys keep none from the binds)
        for (usize s = 0; s < k_slots; ++s) {
            const Key k = actions[a][s];
            if (key_kept_from_player(k) || taken.test(static_cast<usize>(k)) || by_use.test(static_cast<usize>(k))) continue;
            (is_use ? by_use : taken).set(static_cast<usize>(k));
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
