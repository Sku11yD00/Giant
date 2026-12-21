// The player's keys: moves and the world's binds rebound with swaps (no key
// does two things), what cannot take a key refused, cleaned from text, and a
// long run of random changes kept sound and cheap.
#include "../src/key_binds.h"
#include "../src/player_keys.h"
#include "../src/translations.h"

#include "giant_test.h"

#include <bitset>
#include <chrono>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using platform::Key;

namespace {

// No key does two things: each key on at most one move's slot or one bind (by the key it is pressed with now).
bool sound(const PlayerKeys& k, const std::vector<world::KeyBind>& binds) {
    std::bitset<static_cast<usize>(Key::count)> seen;
    for (const auto& slots : k.actions) {
        for (const Key key : slots) {
            if (key == Key::unknown) continue;
            if (key_kept_from_player(key) || seen.test(static_cast<usize>(key))) return false;
            seen.set(static_cast<usize>(key));
        }
    }
    // (Use's key is no other move's, but a bind may share it: it runs while no use point is shown.)
    for (const Key key : k.actions[static_cast<usize>(PlayerAction::use)]) {
        if (key != Key::unknown) seen.reset(static_cast<usize>(key));
    }
    for (const world::KeyBind& b : binds) {
        const Key key = k.bind_key(b.key);
        if (key == Key::unknown) continue;
        if (key_kept_from_moved_binds(key) || seen.test(static_cast<usize>(key))) return false;
        seen.set(static_cast<usize>(key));
    }
    return k.moved.size() <= PlayerKeys::k_most_moved && k.cleaned() == k;
}

} // namespace

GIANT_TEST("player keys: moves and binds swap keys, what cannot take a key is refused, cleaned from text") {
    PlayerKeys k = PlayerKeys::defaults();
    const std::vector<world::KeyBind> binds = {{"g", "grow", "{}", "she grows"}, {"h", "speak", "{}", "hello"}};
    GIANT_CHECK(k.action_of(Key::w) == PlayerAction::forward && k.action_of(Key::right_shift) == PlayerAction::run &&
                k.action_of(Key::pad_left_stick) == PlayerAction::run && k.action_of(Key::pad_a) == PlayerAction::jump);
    GIANT_CHECK(!k.action_of(Key::g) && k.bind_of(Key::g, binds) == &binds[0] && k.bind_of(Key::w, binds) == nullptr);
    // A move onto another move's key: they swap.
    GIANT_CHECK(k.set_action(PlayerAction::forward, 0, Key::s, binds).empty());
    GIANT_CHECK(k.actions[0][0] == Key::s && k.actions[1][0] == Key::w && sound(k, binds));
    // A second key for a move, a free one: just taken.
    GIANT_CHECK(k.set_action(PlayerAction::forward, 1, Key::up, binds).empty() && k.action_of(Key::up) == PlayerAction::forward);
    // A move onto a bind's key: the bind takes the move's old key (moved), and is pressed with it.
    GIANT_CHECK(k.set_action(PlayerAction::jump, 0, Key::g, binds).empty());
    GIANT_CHECK(k.action_of(Key::g) == PlayerAction::jump && k.bind_key("g") == Key::space && k.bind_of(Key::space, binds) == &binds[0]);
    GIANT_CHECK(k.moved.size() == 1 && sound(k, binds));
    // ...unless the old key is a modifier (no bind takes one): refused, nothing changed.
    const PlayerKeys before = k;
    KeyRefusal refusal;
    const std::string why = k.set_action(PlayerAction::run, 0, Key::h, binds, &refusal);
    GIANT_CHECK(!why.empty() && why.find("hello") != std::string::npos && k == before);
    GIANT_CHECK(refusal.code == KeyRefusalCode::bind_cannot_take && refusal.what.find("hello") != std::string::npos); // (the why, by its code too)
    // A bind onto a move's key: the move takes the bind's key.
    GIANT_CHECK(k.set_bind("h", Key::c, binds).empty() && k.bind_key("h") == Key::c && k.action_of(Key::h) == PlayerAction::down);
    // A bind onto another bind's key: they swap.
    GIANT_CHECK(k.set_bind("g", Key::c, binds).empty() && k.bind_key("g") == Key::c && k.bind_key("h") == Key::space && sound(k, binds));
    // Back where it was authored: nothing kept for it.
    GIANT_CHECK(k.set_bind("g", Key::g, binds).empty());
    GIANT_CHECK(k.bind_key("g") == Key::g && k.action_of(Key::c) == PlayerAction::jump && sound(k, binds));
    // Refused: Esc for anything; a modifier for a bind; a bind there is none of.
    GIANT_CHECK(!k.set_action(PlayerAction::back, 0, Key::escape, binds).empty());
    GIANT_CHECK(!k.set_bind("g", Key::left_ctrl, binds).empty() && !k.set_bind("q", Key::j, binds).empty());
    {
        // Each refusal carries its code and the key refused, for a menu to say it in the game's language...
        KeyRefusal said;
        GIANT_CHECK(!k.set_action(PlayerAction::back, 0, Key::escape, binds, &said).empty());
        GIANT_CHECK(said.code == KeyRefusalCode::not_for_move && said.key == Key::escape);
        said = {};
        GIANT_CHECK(!k.set_bind("g", Key::left_ctrl, binds, &said).empty());
        GIANT_CHECK(said.code == KeyRefusalCode::not_for_bind && said.key == Key::left_ctrl);
        said = {};
        GIANT_CHECK(!k.set_bind("q", Key::j, binds, &said).empty() && said.code == KeyRefusalCode::other);
        // ...and every code a menu says has its words in the engine's strings.
        const ui::Values::Strings& words = Translations::engine_strings();
        for (const char* key : {"controls.not_for_move", "controls.not_for_bind", "controls.bind_cannot_take", "controls.too_many",
                                "controls.not_set"})
            GIANT_CHECK(words.contains(key));
    }
    GIANT_CHECK(k.set_action(PlayerAction::run, 0, Key::left_alt, binds).empty()); // (a move may have a modifier)
    // None: a slot and a bind let go of their keys.
    GIANT_CHECK(k.set_action(PlayerAction::forward, 1, Key::unknown, binds).empty() && !k.action_of(Key::up));
    GIANT_CHECK(k.set_bind("g", Key::unknown, binds).empty() && k.bind_key("g") == Key::unknown && k.bind_of(Key::g, binds) == nullptr);
    GIANT_CHECK(sound(k, binds));
    // A bind the world added later on a key a move has: the move wins.
    const std::vector<world::KeyBind> later = {{"j", "speak", "{}", ""}};
    GIANT_CHECK(k.set_action(PlayerAction::left, 1, Key::j, {}).empty() && k.bind_of(Key::j, later) == nullptr);
    // Another world's moved bind on a key: let go when a bind here or a move takes that key (one setting for every world).
    PlayerKeys worlds = PlayerKeys::defaults();
    const std::vector<world::KeyBind> world_a = {{"g", "grow", "{}", ""}}, world_b = {{"k", "speak", "{}", ""}};
    GIANT_CHECK(worlds.set_bind("g", Key::h, world_a).empty());
    GIANT_CHECK(worlds.set_bind("k", Key::h, world_b).empty() && worlds.cleaned() == worlds && worlds.bind_key("k") == Key::h &&
                worlds.bind_key("g") == Key::g);
    GIANT_CHECK(worlds.set_action(PlayerAction::jump, 1, Key::h, world_a).empty() && worlds.cleaned() == worlds &&
                worlds.bind_key("k") == Key::k);
    // A bind onto a move's key: the move takes the bind's old key, and another world's bind moved there lets it go.
    PlayerKeys three = PlayerKeys::defaults();
    const std::vector<world::KeyBind> only_h = {{"h", "speak", "{}", ""}}, g_and_h = {{"g", "grow", "{}", ""}, {"h", "speak", "{}", ""}};
    GIANT_CHECK(three.set_bind("h", Key::g, only_h).empty() && three.set_bind("g", Key::w, g_and_h).empty());
    GIANT_CHECK(three.action_of(Key::g) == PlayerAction::forward && three.cleaned() == three);
    // A bind whose key a move took meanwhile (in another world) has none to give: the move keeps its own.
    PlayerKeys shadowed = PlayerKeys::defaults();
    GIANT_CHECK(shadowed.set_action(PlayerAction::jump, 0, Key::f, {}).empty());
    const std::vector<world::KeyBind> on_f = {{"f", "grow", "{}", ""}};
    GIANT_CHECK(shadowed.set_bind("f", Key::w, on_f).empty());
    GIANT_CHECK(shadowed.action_of(Key::f) == PlayerAction::jump && shadowed.actions[0][0] == Key::unknown &&
                shadowed.bind_key("f") == Key::w && shadowed.cleaned() == shadowed);
    // Cleaned: a key twice kept on its first, Esc and none let go, moved binds of no key or onto a taken key dropped.
    PlayerKeys bad = PlayerKeys::defaults();
    bad.actions[1][1] = Key::w; // (forward's)
    bad.actions[2][1] = Key::escape;
    bad.actions[3][1] = static_cast<Key>(500);
    bad.moved = {{"zz", Key::g}, {"g", Key::a}, {"h", Key::left_shift}, {"t", Key::y}, {"t", Key::u}, {"y", Key::y}};
    const PlayerKeys clean = bad.cleaned();
    GIANT_CHECK(clean.actions[1][1] == Key::unknown && clean.actions[2][1] == Key::unknown && clean.actions[3][1] == Key::unknown);
    GIANT_CHECK(clean.moved.size() == 1 && clean.moved[0].from == "t" && clean.moved[0].to == Key::y);
    GIANT_CHECK(player_action_from_name("jump") == PlayerAction::jump && !player_action_from_name("fly") &&
                player_action_name(PlayerAction::down) == "down");
}

GIANT_TEST("player keys: 64 binds and every move rebound at random, a key never doing two things, kept cheap") {
    std::vector<world::KeyBind> binds;
    const std::vector<std::string> names = {"b", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "t",
                                            "u", "v", "x", "y", "z", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
                                            "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12", "tab",
                                            "enter", "left", "right", "up", "down", "page_up", "page_down", "home", "end",
                                            "insert", "delete", "backspace", "comma", "period", "slash", "semicolon",
                                            "apostrophe", "minus", "equals", "grave", "backslash", "left_bracket", "right_bracket"};
    for (const std::string& n : names) {
        if (binds.size() == world::k_max_key_binds) break;
        if (key_from_name(n)) binds.push_back({n, "speak", "{}", "says " + n});
    }
    GIANT_CHECK(binds.size() == world::k_max_key_binds);
    PlayerKeys k = PlayerKeys::defaults();
    std::mt19937 rng(7);
    const int n = 200000;
    int done = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) {
        const Key key = static_cast<Key>(rng() % static_cast<u32>(Key::count)); // (unknown sometimes: none)
        std::string why;
        if (rng() % 2 == 0) {
            why = k.set_action(static_cast<PlayerAction>(rng() % k_player_actions), rng() % PlayerKeys::k_slots, key, binds);
        } else {
            why = k.set_bind(binds[rng() % binds.size()].key, key, binds);
        }
        if (why.empty()) ++done;
        if (i % 997 == 0 && !sound(k, binds)) {
            GIANT_CHECK(sound(k, binds));
            break;
        }
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / n;
    std::printf("    a key rebound in %.2f us (64 binds), %d of %d done, %zu binds moved\n", us, done, n, k.moved.size());
    GIANT_CHECK(sound(k, binds) && done > n / 2);
    // A press looked up as the binds are pressed: every key, many times.
    const auto look_start = std::chrono::steady_clock::now();
    usize found = 0;
    for (int r = 0; r < 2000; ++r)
        for (usize key = 1; key < static_cast<usize>(Key::count); ++key) found += k.bind_of(static_cast<Key>(key), binds) != nullptr;
    const double look_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - look_start).count() /
                           (2000.0 * static_cast<double>(static_cast<usize>(Key::count) - 1));
    std::printf("    a press looked up in %.3f us, %zu found\n", look_us, found);
    GIANT_CHECK(us < 200.0 && look_us < 20.0); // (debug and sanitizers)
}
