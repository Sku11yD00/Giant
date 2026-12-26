// The Leak finder panel (File > Snapshots; Debug > Leak finder): what the editor holds alive, taken
// now and again (take_snapshot), and what grew between the times (compare_snapshots), the likely
// leaks first. It does everything through those commands and keeps what they answered, so drawing it
// costs only the rows shown.
#pragma once

#include "giant/ai/commands.h"
#include "giant/ai/json.h"
#include "giant/core/types.h"

#include <array>
#include <string>
#include <vector>

namespace giant::editor {

class LeakPanel {
public:
    explicit LeakPanel(ai::CommandRegistry& commands) : m_commands(commands) {}
    static constexpr const char* k_name = "Leak finder";

    void draw();
    // The File menu's (and the panel's own buttons).
    void take();
    void compare();
    void clear();
    // Snapshots kept, as last asked (compare needs two).
    usize kept() const { return m_taken.size(); }
    void refresh();

    struct Taken {
        u32 id = 0;
        std::string label;
        double seconds = 0.0;
    };
    struct Change {
        std::string name; // "group: name"
        std::string size; // "+12.0 MB"
        std::string count;
        enum class Mark : u8 { none, likely, maybe, by_design, total } mark = Mark::none;
    };
    const std::vector<Change>& changes() const { return m_changes; }
    const std::string& message() const { return m_message; }

private:
    ai::CommandRegistry& m_commands;
    std::array<char, 65> m_label{};
    std::vector<Taken> m_taken;
    std::vector<Change> m_changes;
    std::string m_message;
    bool m_failed = false;
    double m_looked = -1.0; // when the list was last asked for (ImGui's clock)
};

} // namespace giant::editor
