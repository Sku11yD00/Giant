// What a game's logic keeps and hears, whoever does it (scripts, keys, trigger zones, use points, MCP):
//
// - its values (set_game_values): names with a number, a text or a yes or no each, kept in game saves and put
//   back by a load; a new game begins with none.
// - what happened (GameEvent): told to C# scripts as Script.OnEvent before their next update. The engine's own
//   begin with "game.", "zone.", "use." and "ui."; a game's (emit_event) have any other name.
#pragma once

#include "giant/ai/json.h"
#include "giant/core/types.h"

#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct GameLogic {
    struct Event {
        std::string name, value;
        u64 number = 0; // counts up
    };
    static constexpr usize k_most_waiting = 1024, k_kept = 64;
    static constexpr usize k_most_values = 4096, k_most_value_bytes = 65536, k_most_name_bytes = 128,
                           k_long_value_bytes = 4096,
                           k_most_bytes = 16u * 1024 * 1024; // names and texts together (a save's section holds more)

    ai::Json values = ai::Json::object();
    std::vector<Event> waiting; // not told to the scripts yet (ScriptRunner takes them)
    std::deque<Event> recent;   // the last k_kept, oldest first (get_game_events)
    u64 events = 0;             // since the program began
    u64 dropped = 0;            // not told: too many in a frame
    std::string from_save;      // the slot the game being played was loaded from (empty: it began as a new one)
    bool loading = false;       // the play now beginning is a saved game's (GameSaves)

    void happened(std::string_view name, std::string_view value = {}) {
        Event e{std::string(name), std::string(value), ++events};
        recent.push_back(e);
        if (recent.size() > k_kept) recent.pop_front();
        if (waiting.size() < k_most_waiting) waiting.push_back(std::move(e));
        else ++dropped;
    }
};

// What is wrong with values kept in a file, or nothing.
std::string game_values_problem(const ai::Json& values);

} // namespace giant::editor
