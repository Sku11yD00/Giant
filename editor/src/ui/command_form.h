// Controls for a command's arguments, made from its JSON schema: a switch for
// a boolean, a list for an enum, a number with its range, three numbers for a
// point, an entity to choose, a list of commands to run... So every command
// has a form in the Commands panel the moment it is registered, and a placed
// thing (placed_things.h) has its settings in Details, with nothing drawn by
// hand. A field's tip is what the command's description says of it (the text
// after `its_name`), or the schema's own "description".
//
// The first part is plain data, tested without ImGui; the second draws.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/ai/json.h"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::editor {

enum class FieldKind : u8 {
    check,    // boolean
    choice,   // one of an enum
    whole,    // integer
    number,
    text,
    triple,   // three numbers
    pair,     // two
    colour,   // three, 0 to 1 or more, named a colour
    words,    // strings, written with commas between
    entity,   // an entity's id
    person,   // a person's (the schema says so: "x-ref": "person")
    entities, // a list of them
    actions,  // a list of {command, args}: what a trigger runs
    group,    // an object with properties of its own
    list,     // a list of any of these: points of an outline, a river's path, keys
    json,     // anything else: written as JSON
};
FieldKind field_kind(std::string_view name, const ai::Json& schema);
// "on_enter" is "On enter".
std::string field_label(std::string_view name);
// The same in plain words where the name is not ("wet": "Echo amount"; "yaw": "Rotation"), unless another of
// `properties` (the schema's) is called that already.
std::string field_label(std::string_view name, const ai::Json& properties);
// What `description` says of `name`: from "`name`" to the end of its part of the sentence ("" when it does
// not name it).
std::string field_help(std::string_view description, std::string_view name);
// The value a required field starts from: its default, the least it may be from 0 up, its enum's first,
// the point given, the picked entity. Null: nobody but the user can say (which person).
ai::Json field_start(std::string_view name, const ai::Json& schema, const ai::Json& ahead, u64 picked);
// Its fields in the order to show them: the required ones, then those with a place in the usual order
// (position, rotation, size), then the rest as the schema lists them.
std::vector<std::string> field_order(const ai::Json& schema);
// Why a {command, args} of a trigger's or a use point's list would be refused ("" when it would not).
std::string action_problem(const ai::CommandRegistry& commands, const ai::Json& action);
// What one more of a list begins as, or the first few of one that needs some (an outline is 3 points or more):
// points stand round `ahead`, or 5 m past the last one while the camera has not moved on.
void grow_list(std::string_view name, const ai::Json& schema, ai::Json& list, const ai::Json& ahead, u64 picked);
// "0.35", "12", "a.glb": a value in a few letters, for a list.
std::string value_text(const ai::Json& value);

// --- Drawing (between ImGui's NewFrame and Render) ---

// What the controls need to know: the commands (an action's own form) and the scene (an entity's name).
class CommandForm {
public:
    CommandForm(const ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    // Whose fields come next (a command, a picked thing): what was half written for another is dropped.
    void of(std::string_view what);
    // One field's control with its label at the right. `now` null: not set (drawn dimmed). `about`: the
    // command's description, for its hover tip. What it was changed to this frame, if it was. `label`: in
    // place of field_label(name).
    std::optional<ai::Json> field(std::string_view name, const ai::Json& schema, const ai::Json& now, std::string_view about, std::string_view label = {});
    // Which control changed last (its ImGui id): what an undo step of a drag goes by.
    u32 changed() const { return m_changed; }
    // A whole form over `args`, each field optional ones may be left out of: true when one changed.
    // `skip`: names not shown.
    bool fields(const ai::Json& schema, std::string_view description, ai::Json& args, const std::vector<std::string>& skip = {});

private:
    struct OwnTips;
    std::optional<ai::Json> person_choice(const char* label, const ai::Json& now);
    std::optional<ai::Json> entity_choice(const char* label, const ai::Json& now, bool may_be_none);
    std::optional<ai::Json> actions_list(const char* label, const ai::Json& now, i64 most);
    std::optional<ai::Json> any_list(std::string_view name, const std::string& label, const ai::Json& schema, const ai::Json& now, std::string_view about);
    // `words`: a bare word is text (no quotes needed).
    std::optional<ai::Json> json_text(const char* label, const ai::Json& now, bool object, bool words);

    const ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::string m_of;
    // What is half written, by its control, and the value it was begun from: changed since (undone, or by Claude),
    // it is dropped.
    template <typename T>
    struct Draft {
        T written{};
        ai::Json from{};
    };
    std::unordered_map<u32, Draft<std::string>> m_drafts;     // JSON that does not read yet
    std::unordered_map<u32, Draft<ai::Json>> m_action_drafts; // lists of commands with one that still misses something
    u32 m_changed = 0;
    u32 m_drag_id = 0;         // the number dragged, and the speed it began with
    float m_drag_speed = 0.0f;
    bool m_drag_small = false;
    bool m_in_actions = false; // an entity may be "whoever set it off"
    // What the search of an entity finds.
    std::vector<u64> m_found;
    std::string m_found_for;
    u64 m_found_in = 0;
    char m_search[64] = {};
};

// The Commands panel: the history, and every command, found by a search and run from a form of its own.
class CommandsPanel {
public:
    CommandsPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state), m_form(commands, state) {}
    void draw();

private:
    void open(const std::string& name);
    void draw_history();
    void draw_list();
    void draw_one(const ai::CommandDesc& command);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    CommandForm m_form;
    std::string m_open;    // the command whose form shows ("": the list)
    ai::Json m_args = ai::Json::object();
    std::string m_result;  // what it said last
    bool m_ok = true;
    usize m_history_shown = ~usize{0}; // steps in the history last frame: a new one is scrolled to
    char m_filter[64] = {};
    std::string m_found_for;
    usize m_found_of = 0;
    std::vector<usize> m_found; // the commands the search finds
};

} // namespace giant::editor
