// Sections other parts of the editor add to a panel (the Game panel's, the
// Picture panel's), and things to try while playing (the toolbar's Test menu),
// each added once where its system registers its commands, with no change to
// the panels themselves:
//
//   state.sections.add("Game", {.title = "Controls", .icon = icons::keyboard, .about = "What each key does in play.",
//                               .settings = {"Keys"}, .order = 100, .draw = [&state](DetailsEdit& edit) { ... }});
//   state.tests.add({.name = "Grow", .group = "Giantess", .icon = icons::zap, .about = "Makes the picked one twice as big.",
//                    .command = "grow", .args = {{"id", "{picked}"}, {"by", 2.0}}, .needs_run = true, .needs_pick = true});
//
// A section is drawn as a card (ui/cards.h) under the panel's own content, and
// found by the panel's Find a setting box. It changes things only through
// commands: DetailsEdit::run (a control dragged is one undo step). Any panel
// takes sections, by its name; the Game panel is made of nothing else.
// A test is one command: it is in the Test menu and in Find anything.
#pragma once

#include "details_cards.h"

#include "giant/ai/json.h"
#include "giant/core/types.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

struct PanelSection {
    std::string title{}; // unique in its panel
    const char* icon = "";
    std::string about{};
    std::vector<std::string> settings{}; // its settings' names, for Find a setting
    i32 order = 1000;
    std::function<bool()> shows{}; // none: always
    std::function<void(DetailsEdit&)> draw{}; // (DetailsEdit::set does nothing here: run names the command)
};

class PanelSections {
public:
    // False (nothing added) for an empty title, one taken in the panel, or no draw. The panel need not be there yet.
    bool add(std::string_view panel, PanelSection section);
    bool remove(std::string_view panel, std::string_view title);
    std::vector<const PanelSection*> of(std::string_view panel) const; // by order, then as added

private:
    struct Entry {
        std::string panel;
        PanelSection section;
    };
    std::vector<Entry> m_sections;
};

struct TestAction {
    std::string name{};  // unique
    std::string group{}; // its heading in the menu
    const char* icon = "";
    std::string about{};
    std::string command{};
    // Filled in as it runs: "{picked}" as a value is the picked entity's id, "{camera}" where the view is,
    // "{ahead}" the way it looks.
    ai::Json args = ai::Json::object();
    bool needs_play = false; // greyed (its card says so) unless the world is played
    bool needs_run = false;  // or played or simulated
    bool needs_pick = false; // or an entity is picked
};

class TestActions {
public:
    bool add(TestAction action); // false for an empty or taken name, or no command
    bool remove(std::string_view name);
    const std::vector<TestAction>& actions() const { return m_actions; }
    std::vector<std::string> groups() const; // in the order first added
    // Why it cannot run now ("" when it can).
    static std::string refusal(const TestAction& action, const EditorState& state);
    // Its arguments, filled in.
    static ai::Json args_for(const TestAction& action, const EditorState& state);

private:
    std::vector<TestAction> m_actions;
};

} // namespace giant::editor
