// The People panel's editors: what kinds of people there are (Looks), what they do through the day
// (Daily routines) and as things happen to them (Behaviours), and one person's own fields. All of it
// through the people commands (set_person_look, set_routine, set_behaviour, set_person, create_people and
// the remove_ ones).
//
// A control changes a copy; the copy is given to the command when the control is let go, so a drag is
// one undo step, and people's day is not begun anew every frame of it. The copy is made again whenever
// the scene's own changes (undone, or by Claude).
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

// "08:30" for 8.5 (taken round the day).
std::string clock_text(double hour);
// What is typed as an activity, a tag or a state's name: "Go to Work!" is "go_to_work" (at most
// k_max_tag_bytes of a-z, 0-9 and _; "": nothing left).
std::string word_of(std::string_view text);
// The first of "Day", "Day 2", "Day 3"... that `taken` does not have.
std::string free_name(std::string_view base, const std::function<bool(const std::string&)>& taken);
// Puts one more part in the middle of the day's longest, doing the same (its own to change): where it went,
// or none when the day is full or cut too fine.
std::optional<usize> add_routine_part(world::Routine& routine);

class PeopleEditors {
public:
    PeopleEditors(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    void draw_looks();
    void draw_routines();
    void draw_behaviours();
    // Groups (a gang, a guard): what its members are made of, how it feels about others, its spawn rules.
    void draw_groups();
    static constexpr usize k_kinds_counted = 4; // looks, routines, behaviours, groups
    // One person's name, look, home, routine, behaviour, group and start, and Remove.
    void draw_person(const world::Person& person);
    // The button that puts one more person in front of the camera: its id when it did.
    std::optional<world::PersonId> draw_add_person();
    // What was refused last ("": nothing).
    const std::string& problem() const { return m_error; }

private:
    enum class Kind : u8 { look, routine, behaviour, group };
    enum class Typed : u8 { no, word, any }; // what `choose` lets be typed that is not in its list
    using Source = std::function<void(std::string_view find, std::vector<std::string>& out)>;

    // One of a kind being edited: the scene's when the copy was made, and the copy.
    template <typename T>
    struct Draft {
        std::optional<T> from;
        T now;
        void follow(const T& scene) {
            if (!from || *from != scene) {
                from = scene;
                now = scene;
            }
        }
    };
    // Which is picked: by name, and by its place when the name is gone (renamed, undone).
    struct Pick {
        std::string name;
        usize at = 0;
    };

    // False when refused: why, shown at the top of the tab until the next that is not.
    bool run(const char* command, const ai::Json& args);
    void show_error();
    // How many people have each look, routine, behaviour and group: counted a share a frame.
    void count_people();
    usize people_with(Kind kind, const std::string& name) const;
    // The names, one to pick. Its place in the list, or none (there are none).
    template <typename T>
    std::optional<usize> pick_one(Kind kind, const std::vector<T>& list, Pick& pick);
    // Its name, and Copy and Remove. True: it is another now (or gone), so nothing more of it is drawn.
    template <typename T>
    bool draw_head(Kind kind, const std::vector<T>& list, usize at, Pick& pick);

    // A list to pick from with a search box in it. True when `value` was changed.
    bool choose(const char* label, std::string& value, const char* none, Typed typed, const Source& source);
    // A slider of the hour, five minutes a step, between two others. True when let go changed.
    bool hour(const char* label, float& value, float least, float most, const char* about);
    // What one does, where, and how fast it goes there.
    bool does(world::RoutineEntry& e);
    void draw_day(world::Routine& routine);
    bool draw_condition(world::BehaviourCondition& c);
    bool draw_transition(world::Behaviour& behaviour, usize state, usize which, bool& gone, bool& sooner);
    bool draw_activities(world::PersonLook& look);
    bool draw_matched(world::PersonLook& look);
    // A list of names with weights (a group's looks, routines or behaviours). True when changed.
    bool draw_shares(const char* label, std::vector<world::GroupShare>& shares, bool needs_one, const Source& source);
    Source clips_of(const std::string& mesh) const;
    Source activities() const;
    Source places() const;
    Source tags() const;
    std::string first_tag() const; // one a place has
    void drop_drafts();

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::string m_error, m_error_shown;
    u64 m_scene = 0; // whose picks and copies these are
    void begin_tab(int tab); // another scene, or another tab: what was said and half changed is let go
    int m_tab = -1;

    Pick m_look, m_routine, m_behaviour, m_group;
    Draft<world::PersonLook> m_look_draft;
    Draft<world::Routine> m_routine_draft;
    Draft<world::Behaviour> m_behaviour_draft;
    Draft<world::Group> m_group_draft;
    int m_quick_count = 20; // members Spawn here makes
    // A group asked to go with its members: its name and how many (asked first).
    std::optional<std::pair<std::string, usize>> m_remove_members;
    Draft<world::Person> m_person_draft;
    std::string m_new_look; // what the next person added looks like ("": the first)
    int m_open_part = -1;   // the day's part to open next

    // The open list's search.
    char m_find[65] = {};
    std::vector<std::string> m_found;

    std::unordered_map<std::string, usize> m_counts[k_kinds_counted], m_counting[k_kinds_counted];
    usize m_counted = 0; // people gone through this time
    int m_count_frame = -1000;
};

} // namespace giant::editor
