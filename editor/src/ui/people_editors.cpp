#include "people_editors.h"

#include "icons.h"
#include "look.h"
#include "setting_tips.h" // (its Checkbox: a box with a border, seen when off)

#include "../clock_state.h"
#include "../mesh_library.h"
#include "../viewport_pick.h"

#include "giant/core/log.h"
#include "giant/world/people.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <set>
#include <utility>

namespace giant::editor {

using ai::Json;
using world::Behaviour;
using world::Group;
using world::GroupShare;
using world::GroupSpawn;
using world::BehaviourCondition;
using world::BehaviourState;
using world::BehaviourTransition;
using world::BehaviourWhen;
using world::Person;
using world::PersonLook;
using world::Routine;
using world::RoutineAt;
using world::RoutineEntry;

namespace {

constexpr usize k_found_most = 60;   // names a list shows; the rest are typed for
constexpr float k_step = 1.0f / 12.0f; // five minutes, in hours
constexpr usize k_counted_a_frame = 4096;

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
bool holds(std::string_view text, std::string_view find) {
    return std::search(text.begin(), text.end(), find.begin(), find.end(), [](char a, char b) { return lower(a) == lower(b); }) != text.end();
}

// "go_to_work" as it is read.
std::string plain(std::string_view word) {
    std::string s(word);
    std::replace(s.begin(), s.end(), '_', ' ');
    return s;
}

std::string where_text(const RoutineEntry& e) {
    switch (e.at) {
    case RoutineAt::stay: return "where it is";
    case RoutineAt::home: return "at home";
    case RoutineAt::place: return "at " + e.name;
    case RoutineAt::tag: return "at the nearest " + plain(e.name);
    }
    return {};
}

void warn(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(k_warn));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// A text box that says what was typed once it is let go changed.
std::optional<std::string> text_box(const char* label, const std::string& now, usize most, const char* empty = "") {
    std::array<char, 512> text{};
    const usize n = std::min({now.size(), most, text.size() - 1});
    std::copy_n(now.begin(), n, text.begin());
    ImGui::InputTextWithHint(label, empty, text.data(), std::min(most + 1, text.size()));
    if (!ImGui::IsItemDeactivatedAfterEdit() || now == text.data()) return std::nullopt;
    return std::string(text.data());
}

// A row of a list; its name drawn apart, since "##" in one would cut a label short.
bool row(const std::string& name, bool picked, const std::string& right = {}) {
    const bool clicked = ImGui::Selectable("##row", picked, ImGuiSelectableFlags_AllowOverlap);
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::TextUnformatted(name.c_str());
    if (!right.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", right.c_str());
    }
    return clicked;
}

Json does_json(const RoutineEntry& e, const char* name) {
    Json j{{"activity", e.activity}, {"at", world::routine_at_name(e.at)}, {"speed", e.speed}};
    if (e.at == RoutineAt::place || e.at == RoutineAt::tag) j[name] = e.name;
    return j;
}

Json routine_args(const Routine& r) {
    Json entries = Json::array(), alarmed = Json::array();
    for (const RoutineEntry& e : r.entries) {
        entries.push_back(does_json(e, "name"));
        entries.back()["from"] = e.from;
    }
    for (const world::RoutineAlarm& a : r.alarmed) {
        alarmed.push_back(does_json(a.does, "name"));
        alarmed.back()["over"] = a.over;
    }
    return {{"name", r.name}, {"entries", std::move(entries)}, {"alarmed", std::move(alarmed)}};
}

Json shares_args(const std::vector<GroupShare>& shares) {
    Json out = Json::array();
    for (const GroupShare& s : shares) out.push_back({{"name", s.name}, {"weight", s.weight}});
    return out;
}

// Every field of a group, as set_group takes it.
Json group_args(const Group& g) {
    Json relations = Json::array();
    for (const world::GroupRelation& r : g.relations) relations.push_back({{"group", r.group}, {"value", r.value}});
    Json spawns = Json::array();
    for (const GroupSpawn& sp : g.spawns) {
        Json spawn{{"name", sp.name}, {"count", sp.count}, {"centre", Json::array({sp.centre.x, sp.centre.y, sp.centre.z})},
                   {"radius", sp.radius}, {"routines", shares_args(sp.routines)}, {"behaviours", shares_args(sp.behaviours)}};
        if (!sp.tag.empty()) spawn["tag"] = sp.tag;
        spawns.push_back(std::move(spawn));
    }
    return {{"name", g.name}, {"color", Json::array({g.color.x, g.color.y, g.color.z})}, {"player", g.player},
            {"relations", std::move(relations)}, {"looks", shares_args(g.looks)}, {"routines", shares_args(g.routines)},
            {"behaviours", shares_args(g.behaviours)}, {"spawns", std::move(spawns)}};
}

bool takes_value(BehaviourWhen w) {
    return w == BehaviourWhen::alarm_over || w == BehaviourWhen::alarm_under || w == BehaviourWhen::after || w == BehaviourWhen::hour;
}

Json behaviour_args(const Behaviour& b) {
    Json states = Json::array();
    for (const BehaviourState& s : b.states) {
        Json state = s.own ? does_json(s.does, "place") : Json::object();
        state["name"] = s.name;
        Json transitions = Json::array();
        for (const BehaviourTransition& t : s.transitions) {
            Json when = Json::array();
            for (const BehaviourCondition& c : t.conditions) {
                Json one{{"is", world::behaviour_when_name(c.when)}};
                if (takes_value(c.when)) one["value"] = c.value;
                if (c.when == BehaviourWhen::hour) one["until"] = c.until;
                if (c.when == BehaviourWhen::sensed) one["kind"] = c.kind;
                when.push_back(std::move(one));
            }
            transitions.push_back({{"to", t.to}, {"when", std::move(when)}});
        }
        state["transitions"] = std::move(transitions);
        states.push_back(std::move(state));
    }
    return {{"name", b.name}, {"states", std::move(states)}};
}

Json look_args(const PersonLook& l) {
    Json activities = Json::array(), tints = Json::array();
    for (const world::LookActivity& a : l.activities) {
        activities.push_back({{"activity", a.activity}, {"clip", a.clip}, {"speed", std::max(static_cast<double>(a.speed), 0.01)}, {"loop", a.loop}});
    }
    for (const Vec3& t : l.tints) tints.push_back(Json::array({t.x, t.y, t.z}));
    return {{"name", l.name}, {"height", l.height}, {"matched", l.matched}, {"activities", std::move(activities)}, {"tints", std::move(tints)}};
}

struct Condition {
    BehaviourWhen when;
    const char* text;
};
constexpr std::array<Condition, 7> k_conditions{{
    {BehaviourWhen::sensed, "It notices"},
    {BehaviourWhen::alarm_over, "Alarm at least"},
    {BehaviourWhen::alarm_under, "Alarm under"},
    {BehaviourWhen::arrived, "It got there"},
    {BehaviourWhen::failed, "It cannot get there"},
    {BehaviourWhen::after, "After a while"},
    {BehaviourWhen::hour, "The time is"},
}};
constexpr std::array<std::pair<const char*, const char*>, 7> k_noticed{{
    {"shot", "a shot"},
    {"impact", "something hit"},
    {"blast", "an explosion"},
    {"splash", "a splash"},
    {"voice", "a voice"},
    {"other", "another noise"},
    {"sight", "something it sees"},
}};

std::string condition_text(const BehaviourCondition& c) {
    char text[96];
    switch (c.when) {
    case BehaviourWhen::sensed:
        for (const auto& n : k_noticed) {
            if (c.kind == n.first) return std::string("it notices ") + n.second;
        }
        return "it notices " + c.kind;
    case BehaviourWhen::alarm_over: std::snprintf(text, sizeof text, "its alarm is %.2f or more", static_cast<double>(c.value)); return text;
    case BehaviourWhen::alarm_under: std::snprintf(text, sizeof text, "its alarm is under %.2f", static_cast<double>(c.value)); return text;
    case BehaviourWhen::arrived: return "it got there";
    case BehaviourWhen::failed: return "it cannot get there";
    case BehaviourWhen::after: std::snprintf(text, sizeof text, "%.0f s have gone by", static_cast<double>(c.value)); return text;
    case BehaviourWhen::hour: return "it is " + clock_text(static_cast<double>(c.value)) + " to " + clock_text(static_cast<double>(c.until));
    }
    return {};
}

BehaviourCondition fresh_condition(BehaviourWhen when) {
    BehaviourCondition c;
    c.when = when;
    switch (when) {
    case BehaviourWhen::sensed: c.kind = "shot"; break;
    case BehaviourWhen::alarm_over: c.value = 0.5f; break;
    case BehaviourWhen::alarm_under: c.value = 0.1f; break;
    case BehaviourWhen::after: c.value = 60.0f; break;
    case BehaviourWhen::hour:
        c.value = 22.0f;
        c.until = 6.0f;
        break;
    case BehaviourWhen::arrived:
    case BehaviourWhen::failed: break;
    }
    return c;
}

// A part of the day's colour: its activity's own, the same in every routine.
ImU32 activity_colour(const std::string& activity) {
    u32 h = 2166136261u;
    for (const char c : activity) h = (h ^ static_cast<u8>(c)) * 16777619u;
    return ImColor::HSV(static_cast<float>(h % 360u) / 360.0f, 0.42f, 0.82f);
}

// Which of a row of tree nodes (numbered from 0, each called `node`) are open, changed as the row itself
// was: a part put in, taken out or moved leaves the others as they were. Called where they are drawn.
template <typename F>
void keep_open(const char* node, usize count, const F& change) {
    ImGuiStorage& storage = *ImGui::GetStateStorage();
    const auto id = [node](usize i) {
        ImGui::PushID(static_cast<int>(i));
        const ImGuiID it = ImGui::GetID(node);
        ImGui::PopID();
        return it;
    };
    std::vector<int> open(count);
    for (usize i = 0; i < count; ++i) open[i] = storage.GetInt(id(i), 0);
    change(open);
    for (usize i = 0; i < std::max(count, open.size()); ++i) storage.SetInt(id(i), i < open.size() ? open[i] : 0);
}
void close_one(const char* node, usize count, usize at) {
    keep_open(node, count, [at](std::vector<int>& open) { open.erase(open.begin() + static_cast<std::ptrdiff_t>(at)); });
}

// The same for a behaviour's states, each with the changes shown inside it.
template <typename F>
void keep_states_open(usize count, const F& change) {
    using Rows = std::array<int, 1 + world::k_max_behaviour_transitions>; // the state's own, then its changes'
    ImGuiStorage& storage = *ImGui::GetStateStorage();
    const auto each = [&storage](usize state, const auto& row) {
        ImGui::PushID(static_cast<int>(state));
        row(usize{0}, storage.GetIntRef(ImGui::GetID("##state"), 0));
        ImGui::PushID("##state");
        for (usize t = 0; t < world::k_max_behaviour_transitions; ++t) {
            ImGui::PushID(static_cast<int>(t));
            row(t + 1, storage.GetIntRef(ImGui::GetID("##change"), 0));
            ImGui::PopID();
        }
        ImGui::PopID();
        ImGui::PopID();
    };
    std::vector<Rows> open(count);
    for (usize i = 0; i < count; ++i) each(i, [&](usize n, const int* is) { open[i][n] = *is; });
    change(open);
    open.resize(count, Rows{});
    for (usize i = 0; i < count; ++i) each(i, [&](usize n, int* is) { *is = open[i][n]; });
}

// How the parts of a kind's commands are called.
struct KindWords {
    const char* set;
    const char* remove;
    const char* have; // "3 people have this ..."
    std::string Person::*field;
};
constexpr KindWords k_kinds[PeopleEditors::k_kinds_counted] = {
    {"set_person_look", "remove_person_look", "look", &Person::look},
    {"set_routine", "remove_routine", "routine", &Person::routine},
    {"set_behaviour", "remove_behaviour", "behaviour", &Person::behaviour},
    {"set_group", "remove_group", "group", &Person::group},
};

} // namespace

std::string clock_text(double hour) {
    const i64 day = 24 * 60;
    const i64 minutes = ((std::llround(hour * 60.0) % day) + day) % day;
    char text[16];
    std::snprintf(text, sizeof text, "%02d:%02d", static_cast<int>(minutes / 60), static_cast<int>(minutes % 60));
    return text;
}

std::string word_of(std::string_view text) {
    std::string word;
    for (const char c : text) {
        if (word.size() >= world::k_max_tag_bytes) break;
        const char l = lower(c);
        if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) word += l;
        else if ((c == ' ' || c == '_' || c == '-') && !word.empty() && word.back() != '_') word += '_';
    }
    while (!word.empty() && word.back() == '_') word.pop_back();
    return word;
}

std::string free_name(std::string_view base, const std::function<bool(const std::string&)>& taken) {
    std::string name(base.substr(0, world::k_max_name_bytes));
    for (u32 n = 2; taken(name); ++n) {
        const std::string number = " " + std::to_string(n);
        usize keep = std::min(base.size(), world::k_max_name_bytes - number.size());
        while (keep > 0 && keep < base.size() && (static_cast<u8>(base[keep]) & 0xc0u) == 0x80u) --keep; // (never half a letter)
        name = std::string(base.substr(0, keep)) + number;
    }
    return name;
}

std::optional<usize> add_routine_part(Routine& routine) {
    std::vector<RoutineEntry>& parts = routine.entries;
    if (parts.empty() || parts.size() >= world::k_max_routine_entries) return std::nullopt;
    usize longest = 0;
    float span = 0.0f;
    for (usize i = 0; i < parts.size(); ++i) {
        const float ends = i + 1 < parts.size() ? parts[i + 1].from : parts.front().from + 24.0f;
        if (ends - parts[i].from > span) {
            span = ends - parts[i].from;
            longest = i;
        }
    }
    if (span < 3.0f * k_step) return std::nullopt;
    RoutineEntry part = parts[longest];
    part.from = std::round((part.from + span * 0.5f) / k_step) * k_step;
    usize at = longest + 1;
    if (part.from >= 24.0f - k_step * 0.5f) { // (over midnight: it is the day's first)
        part.from = std::max(part.from - 24.0f, 0.0f);
        at = 0;
        if (part.from >= parts.front().from) return std::nullopt;
    }
    parts.insert(parts.begin() + static_cast<std::ptrdiff_t>(at), part);
    return at;
}

// --- Shared parts ---

bool PeopleEditors::run(const char* command, const Json& args) {
    const ai::CommandResult r = m_commands.execute(command, args, {0, true});
    m_error = r.ok ? std::string() : r.error;
    if (!r.ok) {
        log_warning("editor", std::string(command) + ": " + r.error);
        // What was asked is let go: the controls show what is.
        drop_drafts();
    }
    return r.ok;
}

void PeopleEditors::drop_drafts() {
    m_look_draft.from.reset();
    m_routine_draft.from.reset();
    m_behaviour_draft.from.reset();
    m_group_draft.from.reset();
    m_person_draft.from.reset();
}

void PeopleEditors::show_error() {
    if (m_error != m_error_shown) {
        m_error_shown = m_error;
        if (!m_error.empty()) ImGui::SetScrollHereY(0.0f); // (asked for further down, maybe: it is seen)
    }
    if (!m_error.empty()) warn(m_error);
}

void PeopleEditors::begin_tab(int tab) {
    if (m_tab != tab) {
        m_error.clear();
        drop_drafts();
    }
    m_tab = tab;
    if (m_scene == m_state.scene.identity()) return;
    m_scene = m_state.scene.identity();
    m_look = m_routine = m_behaviour = m_group = {};
    drop_drafts();
    m_new_look.clear();
    m_error.clear();
    m_open_part = -1;
    m_counted = 0;
    m_count_frame = -1000;
    for (usize k = 0; k < k_kinds_counted; ++k) {
        m_counts[k].clear();
        m_counting[k].clear();
    }
}

void PeopleEditors::count_people() {
    const int frame = ImGui::GetFrameCount();
    if (m_counted == 0 && frame - m_count_frame < 20) return; // (a third of a second between two countings)
    const std::vector<Person>& people = m_state.scene.people;
    const usize end = std::min(people.size(), m_counted + k_counted_a_frame);
    for (; m_counted < end; ++m_counted) {
        for (usize k = 0; k < k_kinds_counted; ++k) {
            if (const std::string& name = people[m_counted].*k_kinds[k].field; !name.empty()) ++m_counting[k][name];
        }
    }
    if (m_counted < people.size()) return;
    for (usize k = 0; k < k_kinds_counted; ++k) {
        m_counts[k].swap(m_counting[k]);
        m_counting[k].clear();
    }
    m_counted = 0;
    m_count_frame = frame;
}

usize PeopleEditors::people_with(Kind kind, const std::string& name) const {
    const auto& counts = m_counts[static_cast<usize>(kind)];
    const auto it = counts.find(name);
    return it == counts.end() ? 0 : it->second;
}

template <typename T>
std::optional<usize> PeopleEditors::pick_one(Kind kind, const std::vector<T>& list, Pick& pick) {
    count_people();
    if (list.empty()) {
        pick = {};
        return std::nullopt;
    }
    if (pick.at >= list.size() || list[pick.at].name != pick.name) {
        const auto it = std::find_if(list.begin(), list.end(), [&](const T& t) { return t.name == pick.name; });
        pick.at = it != list.end() ? static_cast<usize>(it - list.begin()) : std::min(pick.at, list.size() - 1);
        pick.name = list[pick.at].name;
    }
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float height = line * static_cast<float>(std::clamp<usize>(list.size(), 2, 7)) + ImGui::GetStyle().FramePadding.y * 2.0f;
    if (ImGui::BeginListBox("##list", ImVec2(-1.0f, height))) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(list.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const usize n = static_cast<usize>(i);
                ImGui::PushID(i);
                const usize people = people_with(kind, list[n].name);
                if (row(list[n].name, n == pick.at, people == 0 ? std::string("nobody") : people == 1 ? std::string("1 person") : std::to_string(people) + " people")) {
                    pick = {list[n].name, n};
                    m_error.clear();
                }
                ImGui::PopID();
            }
        }
        ImGui::EndListBox();
    }
    return pick.at;
}

template <typename T>
bool PeopleEditors::draw_head(Kind kind, const std::vector<T>& list, usize at, Pick& pick) {
    const KindWords& words = k_kinds[static_cast<usize>(kind)];
    const T& one = list[at];
    const auto taken = [&list](const std::string& name) {
        return std::any_of(list.begin(), list.end(), [&name](const T& t) { return t.name == name; });
    };
    // As the command takes it back: every field of a routine or a behaviour, a look's name alone.
    const auto args_of = [](const T& t) -> Json {
        if constexpr (std::is_same_v<T, Routine>) return routine_args(t);
        else if constexpr (std::is_same_v<T, Behaviour>) return behaviour_args(t);
        else if constexpr (std::is_same_v<T, Group>) return group_args(t);
        else return Json{{"name", t.name}};
    };
    // (Its own ids: a name being typed is never put on the one picked in its place.)
    const struct OwnIds {
        explicit OwnIds(const char* of) { ImGui::PushID(of); }
        ~OwnIds() { ImGui::PopID(); }
        OwnIds(const OwnIds&) = delete;
        OwnIds& operator=(const OwnIds&) = delete;
    } own_ids(one.name.c_str());
    ImGui::Separator();
    if (const std::optional<std::string> to = text_box("Name", one.name, world::k_max_name_bytes)) {
        Json args = args_of(one);
        args["new_name"] = *to;
        if (to->empty()) m_error = "It needs a name.";
        else if (taken(*to)) m_error = "There is one named \"" + *to + "\" already.";
        else if (run(words.set, args)) pick.name = *to;
        return true;
    }
    item_help("Name", "What it is called. Everyone who has it keeps it (while the world runs, they begin it again).");
    if (ImGui::SmallButton("Copy")) {
        Json args = args_of(one);
        args["name"] = free_name(one.name, taken);
        if constexpr (std::is_same_v<T, PersonLook>) args["like"] = one.name;
        const std::string name = args["name"].get<std::string>();
        if (run(words.set, args)) pick = {name, list.size() - 1};
        return true;
    }
    item_help("Copy", "Makes another just like it, to change.");
    beside(button_width("Remove"));
    if (ImGui::SmallButton("Remove")) {
        const std::vector<Person>& people = m_state.scene.people;
        const auto have = std::count_if(people.begin(), people.end(), [&](const Person& p) { return p.*words.field == one.name; });
        if constexpr (std::is_same_v<T, Group>) {
            // A group goes with its members, in one undo step (up to what one step takes).
            if (have != 0 && have <= static_cast<std::ptrdiff_t>(world::k_max_spawned)) {
                m_remove_members = {one.name, static_cast<usize>(have)};
                return true;
            }
        }
        if (have != 0) {
            m_error = std::to_string(have) + (have == 1 ? " person has this " : " people have this ") + words.have + ". Give them another first.";
        } else {
            run(words.remove, {{"name", one.name}});
        }
        return true;
    }
    item_help("Remove", std::is_same_v<T, Group> ? "Takes it away, with its members when it has any (asked first). Undo brings it back."
                                                  : "Takes it away, once nobody has it. Undo brings it back.");
    if constexpr (std::is_same_v<T, Group>) {
        if (m_remove_members && m_remove_members->first == one.name) {
            ImGui::TextWrapped("Remove \"%s\" and its %zu people?", plain(one.name).c_str(), m_remove_members->second);
            if (ImGui::SmallButton("Remove them all")) {
                run("remove_group", {{"name", one.name}, {"with_people", true}});
                m_remove_members.reset();
                return true;
            }
            beside(button_width("Keep them"));
            if (ImGui::SmallButton("Keep them")) m_remove_members.reset();
        }
    }
    return false;
}

bool PeopleEditors::choose(const char* label, std::string& value, const char* none, Typed typed, const Source& source) {
    if (!ImGui::BeginCombo(label, value.empty() ? (none != nullptr ? none : "Pick one") : value.c_str(), ImGuiComboFlags_HeightLarge)) return false;
    bool changed = false;
    const auto take = [&](std::string to) {
        changed = to != value;
        value = std::move(to);
        ImGui::CloseCurrentPopup();
    };
    bool look_again = false;
    if (ImGui::IsWindowAppearing()) {
        m_find[0] = '\0';
        look_again = true;
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1.0f);
    const bool entered = ImGui::InputTextWithHint("##find", typed == Typed::no ? "Find" : "Find, or type a new one", m_find, sizeof m_find, ImGuiInputTextFlags_EnterReturnsTrue);
    look_again |= ImGui::IsItemEdited();
    if (look_again) {
        m_found.clear();
        source(m_find, m_found);
    }
    const std::string written = typed == Typed::word ? word_of(m_find) : std::string(m_find);
    const bool new_one = typed != Typed::no && !written.empty() && std::find(m_found.begin(), m_found.end(), written) == m_found.end();
    if (entered && (new_one || m_found.size() == 1 || (typed != Typed::no && !written.empty()))) take(typed != Typed::no && !written.empty() ? written : m_found.front());
    if (new_one && ImGui::Selectable(("Use \"" + written + "\"###use").c_str())) take(written);
    if (none != nullptr && ImGui::Selectable(none, value.empty())) take({});
    for (usize i = 0; i < m_found.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (row(m_found[i], m_found[i] == value)) take(m_found[i]);
        ImGui::PopID();
    }
    if (m_found.size() >= k_found_most) ImGui::TextDisabled("Type to find the rest.");
    ImGui::EndCombo();
    return changed;
}

bool PeopleEditors::hour(const char* label, float& value, float least, float most, const char* about) {
    ImGui::BeginDisabled(least > most);
    float h = value;
    // (The clock is what the slider shows: a format with no number in it.)
    if (ImGui::SliderFloat(label, &h, std::min(least, most), std::max(least, most), clock_text(static_cast<double>(value)).c_str(),
                           ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat)) {
        value = std::clamp(std::round(h / k_step) * k_step, std::min(least, most), std::max(least, most));
    }
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::EndDisabled();
    item_help(label, about);
    return done;
}

PeopleEditors::Source PeopleEditors::activities() const {
    return [this](std::string_view find, std::vector<std::string>& out) {
        std::set<std::string> words{"eat", "flee", "hide", "rest", "sleep", "talk", "walk", "watch", "work"};
        for (const Routine& r : m_state.scene.routines) {
            for (const RoutineEntry& e : r.entries) words.insert(e.activity);
            for (const world::RoutineAlarm& a : r.alarmed) words.insert(a.does.activity);
        }
        for (const Behaviour& b : m_state.scene.behaviours) {
            for (const BehaviourState& s : b.states) {
                if (s.own) words.insert(s.does.activity);
            }
        }
        for (const PersonLook& l : m_state.scene.person_looks) {
            for (const world::LookActivity& a : l.activities) words.insert(a.activity);
        }
        for (const std::string& w : words) {
            if (out.size() < k_found_most && holds(plain(w), plain(find))) out.push_back(w);
        }
    };
}

PeopleEditors::Source PeopleEditors::places() const {
    return [this](std::string_view find, std::vector<std::string>& out) {
        for (const world::Place& p : m_state.scene.places) {
            if (out.size() >= k_found_most) break;
            if (holds(p.name, find)) out.push_back(p.name);
        }
    };
}

PeopleEditors::Source PeopleEditors::tags() const {
    return [this](std::string_view find, std::vector<std::string>& out) {
        std::set<std::string> words;
        for (const world::Place& p : m_state.scene.places) words.insert(p.tags.begin(), p.tags.end());
        for (const std::string& w : words) {
            if (out.size() < k_found_most && holds(plain(w), plain(find))) out.push_back(w);
        }
    };
}

std::string PeopleEditors::first_tag() const {
    for (const world::Place& p : m_state.scene.places) {
        if (!p.tags.empty()) return p.tags.front();
    }
    return "work";
}

bool PeopleEditors::does(RoutineEntry& e) {
    bool done = choose("Does", e.activity, nullptr, Typed::word, activities());
    item_help("Does", "A word for what it does: sleep, work, eat, or any word of your own. A look says which animation shows it (Looks, Animations by activity).");
    constexpr std::array<const char*, 4> k_where{"Stays where it is", "Goes home", "Goes to a place", "Goes to the nearest"};
    const std::vector<world::Place>& places_now = m_state.scene.places;
    if (ImGui::BeginCombo("Where", k_where[static_cast<usize>(e.at)])) {
        for (usize i = 0; i < k_where.size(); ++i) {
            const RoutineAt at = static_cast<RoutineAt>(i);
            ImGui::BeginDisabled(at == RoutineAt::place && places_now.empty());
            if (ImGui::Selectable(k_where[i], at == e.at) && at != e.at) {
                e.at = at;
                e.name = at == RoutineAt::place ? places_now.front().name : at == RoutineAt::tag ? first_tag() : std::string();
                done = true;
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    item_help("Where", "Where it does it. Home is the person's own (with none it stays where it is). Nearest: the place of that kind closest to its home. Places are made with Add, Place.");
    if (e.at == RoutineAt::place) {
        done |= choose("Place", e.name, nullptr, Typed::no, places());
        item_help("Place", "The one place everyone with this goes to.");
        if (world::find_place(places_now, e.name) == nullptr) warn("There is no place named \"" + e.name + "\" now: pick another.");
    } else if (e.at == RoutineAt::tag) {
        done |= choose("Kind of place", e.name, nullptr, Typed::word, tags());
        item_help("Kind of place", "One of the tags places have: rest, work, market. Each person goes to the one nearest its home.");
        if (std::none_of(places_now.begin(), places_now.end(), [&e](const world::Place& p) { return std::find(p.tags.begin(), p.tags.end(), e.name) != p.tags.end(); })) {
            warn("No place has the tag \"" + e.name + "\" yet, so it stays where it is. Make one with Add, Place, and give it that tag.");
        }
    }
    if (e.at != RoutineAt::stay) {
        ImGui::SliderFloat("Going there", &e.speed, 0.1f, 20.0f, "%.1f m/s", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        done |= ImGui::IsItemDeactivatedAfterEdit();
        item_help("Going there", "How fast it goes: 1.4 is a walk, 3 a jog, 5 a run.");
    }
    return done;
}

// --- Looks ---

PeopleEditors::Source PeopleEditors::clips_of(const std::string& mesh) const {
    return [this, mesh](std::string_view find, std::vector<std::string>& out) {
        const MeshLibrary::Mesh* m = m_state.meshes != nullptr ? m_state.meshes->find_normalized(mesh) : nullptr;
        if (m == nullptr || m->skinned == nullptr) return;
        for (const anim::Clip& c : m->skinned->clips) {
            if (out.size() >= k_found_most) break;
            if (holds(c.name, find)) out.push_back(c.name);
        }
    };
}

bool PeopleEditors::draw_matched(PersonLook& look) {
    const bool all = look.matched.empty() || (look.matched.size() == 1 && look.matched.front() == "*");
    bool every = all;
    bool done = false;
    const MeshLibrary::Mesh* mesh = m_state.meshes != nullptr ? m_state.meshes->find_normalized(look.mesh) : nullptr;
    const bool known = mesh != nullptr && mesh->skinned != nullptr && !mesh->skinned->clips.empty();
    ImGui::BeginDisabled(all && !known);
    if (ImGui::Checkbox("Walks with any animation", &every)) {
        look.matched.clear();
        if (every) {
            look.matched.push_back("*");
        } else {
            for (const anim::Clip& c : mesh->skinned->clips) {
                if (look.matched.size() < world::k_max_matched_clips) look.matched.push_back(c.name);
            }
        }
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Walks with any animation", all && mesh == nullptr ? "Its model is not loaded: put someone of this look in view to choose among its animations." : all && !known ? "Its model has no animations: whatever it does, it stands." : "On: standing, walking, running and turning pick among every animation of the model. Off: only those listed, "
                                          "to leave out a dance or a wave.");
    if (all) return done;
    ImGui::Indent();
    for (usize i = 0; i < look.matched.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(look.matched.size() == 1);
        const bool out = ImGui::SmallButton(icons::x);
        ImGui::EndDisabled();
        item_help("Leave out", "It walks without this animation. The last one stays: tick the box above for all of them.");
        ImGui::SameLine();
        ImGui::TextUnformatted(look.matched[i].c_str());
        ImGui::PopID();
        if (out) {
            look.matched.erase(look.matched.begin() + static_cast<std::ptrdiff_t>(i));
            done = true;
            break;
        }
    }
    std::string more;
    ImGui::BeginDisabled(look.matched.size() >= world::k_max_matched_clips);
    if (choose("##more", more, "Add an animation", Typed::any, clips_of(look.mesh)) && !more.empty() &&
        std::find(look.matched.begin(), look.matched.end(), more) == look.matched.end()) {
        if (more == "*") look.matched.clear(); // (all of them)
        look.matched.push_back(more);
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Add an animation", "One more it may walk, run, turn or stand with.");
    ImGui::Unindent();
    return done;
}

bool PeopleEditors::draw_activities(PersonLook& look) {
    bool done = false;
    ImGui::SeparatorText("Animations by activity");
    if (look.activities.empty()) hint("None: whatever it does, it stands. Add one to show it sleeping, sitting or working.");
    for (usize i = 0; i < look.activities.size(); ++i) {
        world::LookActivity& a = look.activities[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string text = plain(a.activity) + ": " + a.clip;
        if (ImGui::TreeNodeEx("##activity", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", text.c_str())) {
            std::string activity = a.activity;
            if (choose("While it does", activity, nullptr, Typed::word, activities())) {
                if (std::any_of(look.activities.begin(), look.activities.end(), [&](const world::LookActivity& o) { return o.activity == activity; })) {
                    m_error = "\"" + activity + "\" has its animation already.";
                } else {
                    a.activity = activity;
                    done = true;
                }
            }
            item_help("While it does", "The activity of a routine or a behaviour this animation shows.");
            done |= choose("Plays", a.clip, nullptr, Typed::any, clips_of(look.mesh));
            item_help("Plays", "The model's animation. They are listed once the model is loaded: until then, type its name.");
            ImGui::SliderFloat("Speed", &a.speed, 0.01f, 100.0f, "x%.2f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
            done |= ImGui::IsItemDeactivatedAfterEdit();
            item_help("Speed", "How fast it plays: 1 is as made.");
            done |= ImGui::Checkbox("Repeats", &a.loop);
            item_help("Repeats", "Over and over. Off: once, then it holds the end.");
            const bool out = ImGui::SmallButton("Take it out");
            item_help("Take it out", "Doing this, it just stands.");
            ImGui::TreePop();
            if (out) {
                ImGui::PopID();
                close_one("##activity", look.activities.size(), i);
                look.activities.erase(look.activities.begin() + static_cast<std::ptrdiff_t>(i));
                return true;
            }
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(look.activities.size() >= world::k_max_look_activities);
    std::string more;
    if (choose("##new activity", more, "Add an activity", Typed::word, activities()) && !more.empty()) {
        if (std::any_of(look.activities.begin(), look.activities.end(), [&](const world::LookActivity& o) { return o.activity == more; })) {
            m_error = "\"" + more + "\" has its animation already.";
        } else {
            // An animation named as the activity is, else the first.
            std::vector<std::string> clips;
            clips_of(look.mesh)(plain(more), clips);
            if (clips.empty()) clips_of(look.mesh)({}, clips);
            world::LookActivity a;
            a.activity = more;
            a.clip = clips.empty() ? more : clips.front();
            look.activities.push_back(std::move(a));
            done = true;
        }
    }
    ImGui::EndDisabled();
    item_help("Add an activity", "Picks the animation shown while people of this look do something.");
    return done;
}

void PeopleEditors::draw_looks() {
    begin_tab(1);
    const std::vector<PersonLook>& looks = m_state.scene.person_looks;
    hint("How a kind of person looks. Many people share one.");
    // The picked thing, when it can be a look.
    const world::Entity* picked = m_state.scene.find(m_state.selected);
    if (picked != nullptr && (picked->shape != world::Shape::mesh || picked->mesh.empty())) picked = nullptr;
    const char* why = "Pick a character in the view or the Outliner first, dressed as you want it.";
    const auto taken = [&looks](const std::string& name) { return world::find_person_look(looks, name) != nullptr; };
    ImGui::BeginDisabled(picked == nullptr);
    if (ImGui::Button("New look from the picked model")) {
        const std::string name = free_name(picked->name.empty() ? std::string("Look") : picked->name, taken);
        if (run("set_person_look", {{"name", name}, {"entity", picked->id}})) m_look = {name, looks.size() - 1};
    }
    ImGui::EndDisabled();
    item_help("New look from the picked model", picked != nullptr ? "Keeps how the picked model is dressed: its file, colours, parts, hair and size. The model itself is not needed after." : why);
    show_error();
    ImGui::PushID("looks");
    const std::optional<usize> at = pick_one(Kind::look, looks, m_look);
    if (!at) {
        hint("There are none yet.");
        ImGui::PopID();
        return;
    }
    if (draw_head(Kind::look, looks, *at, m_look)) {
        ImGui::PopID();
        return;
    }
    m_look_draft.follow(looks[*at]);
    PersonLook& look = m_look_draft.now;
    ImGui::PushID(look.name.c_str());
    const usize slash = look.mesh.find_last_of('/');
    ImGui::TextDisabled("%s", look.mesh.c_str() + (slash == std::string::npos ? 0 : slash + 1));
    item_note(look.mesh);
    ImGui::BeginDisabled(picked == nullptr);
    const bool dress = ImGui::SmallButton("Dress it as the picked model");
    ImGui::EndDisabled();
    item_help("Dress it as the picked model", picked != nullptr ? "Everyone of this look changes to the picked model's file, colours, parts, hair and size." : why);
    bool done = false;
    // (The slider goes as far as people do; a giant's size is typed.)
    if (ImGui::SliderFloat("Size", &look.height, 0.5f, 2.0f, "%.2f x", ImGuiSliderFlags_Logarithmic)) look.height = std::clamp(look.height, 0.1f, 10.0f);
    done |= ImGui::IsItemDeactivatedAfterEdit();
    item_help("Size", "Times the size the model was made. For a dwarf or a giant hold Ctrl, click and type: 0.1 to 10.");
    done |= draw_matched(look);
    done |= draw_activities(look);
    ImGui::SeparatorText("Colours they come in");
    if (look.tints.empty()) hint("None: all in the model's own colour. Add a few and each person gets one of them.");
    for (usize i = 0; i < look.tints.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const bool out = ImGui::SmallButton(icons::x);
        item_help("Take it out", "Nobody comes in this colour.");
        ImGui::SameLine();
        ImGui::ColorEdit3("Colour", &look.tints[i].x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoDragDrop);
        done |= ImGui::IsItemDeactivatedAfterEdit();
        item_help("Colour", "In place of the model's base colour (a model in parts: its first part's).");
        ImGui::PopID();
        if (out) {
            look.tints.erase(look.tints.begin() + static_cast<std::ptrdiff_t>(i));
            done = true;
            break;
        }
    }
    ImGui::BeginDisabled(look.tints.size() >= world::k_max_look_tints);
    if (ImGui::SmallButton("Add a colour")) {
        look.tints.push_back(look.tints.empty() ? look.material.base_color : look.tints.back());
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Add a colour", "Another colour for people of this look.");
    if (dress) run("set_person_look", {{"name", look.name}, {"entity", picked->id}});
    else if (done && look != looks[*at]) run("set_person_look", look_args(look));
    ImGui::PopID();
    ImGui::PopID();
}

// --- Daily routines ---

// The day as a bar, midnight to midnight: what is done when, the time now, and a part opened by a click.
void PeopleEditors::draw_day(Routine& routine) {
    const std::vector<RoutineEntry>& parts = routine.entries;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = std::max(ImGui::GetContentRegionAvail().x, 24.0f), height = ImGui::GetFrameHeight();
    const bool clicked = ImGui::InvisibleButton("##day", ImVec2(width, height));
    ImDrawList& list = *ImGui::GetWindowDrawList();
    const auto x_of = [&](float h) { return at.x + width * h / 24.0f; };
    const auto bar = [&](usize i, float from, float to) {
        if (to <= from) return;
        const ImVec2 a(x_of(from), at.y), b(x_of(to), at.y + height);
        list.AddRectFilled(a, ImVec2(std::max(b.x - 1.0f, a.x + 1.0f), b.y), activity_colour(parts[i].activity), 3.0f);
        const std::string text = plain(parts[i].activity);
        if (const ImVec2 size = ImGui::CalcTextSize(text.c_str()); size.x + 6.0f < b.x - a.x) {
            list.AddText(ImVec2((a.x + b.x - size.x) * 0.5f, (a.y + b.y - size.y) * 0.5f), IM_COL32(20, 22, 26, 255), text.c_str());
        }
    };
    for (usize i = 0; i < parts.size(); ++i) bar(i, parts[i].from, i + 1 < parts.size() ? parts[i + 1].from : 24.0f);
    if (!parts.empty()) bar(parts.size() - 1, 0.0f, parts.front().from); // (the last holds over midnight)
    const world::Clock& clock = m_state.scene.clock;
    if (clock.on) {
        const world::Clock& shown = m_state.clock != nullptr && m_state.clock->follows(clock) ? m_state.clock->shown() : clock;
        const float x = x_of(static_cast<float>(shown.hours));
        list.AddRectFilled(ImVec2(x - 1.0f, at.y - 2.0f), ImVec2(x + 1.0f, at.y + height + 2.0f), ImGui::GetColorU32(look().text));
    }
    // The hours under it, as many as fit.
    const float two = ImGui::CalcTextSize("00").x, line = ImGui::GetTextLineHeight();
    const int every = width > two * 12.0f ? 3 : 6;
    for (int h = 0; h <= 24; h += every) {
        const float x = x_of(static_cast<float>(h));
        list.AddLine(ImVec2(x, at.y + height), ImVec2(x, at.y + height + 3.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled));
        char text[16];
        std::snprintf(text, sizeof text, "%02d", h);
        list.AddText(ImVec2(std::clamp(x - two * 0.5f, at.x, at.x + width - two), at.y + height + 3.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
    }
    const struct Room { // (left for them last: the tip is the bar's)
        ImVec2 size;
        ~Room() { ImGui::Dummy(size); }
    } room{{width, line}};
    if (parts.empty()) return;
    const float over = std::clamp((ImGui::GetIO().MousePos.x - at.x) / width, 0.0f, 0.9999f) * 24.0f;
    const usize under = world::routine_entry_at(routine, static_cast<double>(over));
    if (clicked) m_open_part = static_cast<int>(under);
    if (ImGui::IsItemHovered()) {
        const RoutineEntry& e = parts[under];
        item_help(clock_text(static_cast<double>(e.from)) + " to " + clock_text(static_cast<double>(world::routine_entry_ends(routine, under))),
                  plain(e.activity) + ", " + where_text(e) + ". Click to change it. The line is the time now, when the clock runs.");
    }
}

void PeopleEditors::draw_routines() {
    begin_tab(2);
    const std::vector<Routine>& routines = m_state.scene.routines;
    hint("What people do through the day, hour by hour, while the world runs. Give one to a person under Everyone.");
    const auto taken = [&routines](const std::string& name) { return world::find_routine(routines, name) != nullptr; };
    if (ImGui::Button("New routine")) {
        Routine r;
        r.name = free_name("Day", taken);
        const auto part = [&r](float from, const char* activity, RoutineAt where, std::string name = {}) {
            r.entries.push_back({from, activity, where, std::move(name), 1.4f});
        };
        part(7.0f, "eat", RoutineAt::home);
        part(8.0f, "work", RoutineAt::tag, "work");
        part(18.0f, "rest", RoutineAt::tag, "rest");
        part(22.0f, "sleep", RoutineAt::home);
        if (run("set_routine", routine_args(r))) m_routine = {r.name, routines.size() - 1};
    }
    item_help("New routine", "Begins as an ordinary day: up at 7, work at 8, rest at 18, bed at 22. Change any of it.");
    show_error();
    ImGui::PushID("routines");
    const std::optional<usize> at = pick_one(Kind::routine, routines, m_routine);
    if (!at) hint("There are none yet.");
    if (!at || draw_head(Kind::routine, routines, *at, m_routine)) {
        ImGui::PopID();
        return;
    }
    m_routine_draft.follow(routines[*at]);
    Routine& r = m_routine_draft.now;
    ImGui::PushID(r.name.c_str());
    ImGui::SeparatorText("The day");
    draw_day(r);
    bool done = false;
    std::optional<usize> gone;
    for (usize i = 0; i < r.entries.size(); ++i) {
        RoutineEntry& e = r.entries[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string text = clock_text(static_cast<double>(e.from)) + "  " + plain(e.activity) + ", " + where_text(e);
        if (m_open_part == static_cast<int>(i)) {
            ImGui::SetNextItemOpen(true);
            m_open_part = -1;
        }
        if (ImGui::TreeNodeEx("##part", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", text.c_str())) {
            const float least = i > 0 ? r.entries[i - 1].from + k_step : 0.0f;
            const float most = i + 1 < r.entries.size() ? r.entries[i + 1].from - k_step : 24.0f - k_step;
            done |= hour("Begins", e.from, least, most, "When it begins, between the parts before and after it. It lasts until the next one begins; the day's last, until the first.");
            done |= does(e);
            ImGui::BeginDisabled(r.entries.size() == 1);
            if (ImGui::SmallButton("Take it out")) gone = i;
            ImGui::EndDisabled();
            item_help("Take it out", "What came before it lasts until the next. The last one left stays.");
            ImGui::TreePop();
        } else {
            item_help(text, "Click to change when it begins, what is done and where.");
        }
        ImGui::PopID();
    }
    if (gone) {
        close_one("##part", r.entries.size(), *gone);
        r.entries.erase(r.entries.begin() + static_cast<std::ptrdiff_t>(*gone));
        done = true;
    }
    ImGui::BeginDisabled(r.entries.size() >= world::k_max_routine_entries);
    if (ImGui::SmallButton("Add a part of the day")) {
        if (const std::optional<usize> to = add_routine_part(r)) {
            keep_open("##part", r.entries.size() - 1, [&to](std::vector<int>& open) { open.insert(open.begin() + static_cast<std::ptrdiff_t>(*to), 1); });
            done = true;
        }
    }
    ImGui::EndDisabled();
    item_help("Add a part of the day", "Splits the longest part in two: change what is done in the second. At most 24.");

    ImGui::SeparatorText("When alarmed");
    if (r.alarmed.empty()) hint("Nothing: noise and fright do not stop its day.");
    gone.reset();
    ImGui::PushID("alarmed");
    for (usize i = 0; i < r.alarmed.size(); ++i) {
        world::RoutineAlarm& a = r.alarmed[i];
        ImGui::PushID(static_cast<int>(i));
        char from[32];
        std::snprintf(from, sizeof from, "%.2f", static_cast<double>(a.over));
        const std::string text = "Alarm " + std::string(from) + " or more: " + plain(a.does.activity) + ", " + where_text(a.does);
        if (ImGui::TreeNodeEx("##alarm", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", text.c_str())) {
            const float least = i > 0 ? r.alarmed[i - 1].over + 0.01f : 0.01f;
            const float most = i + 1 < r.alarmed.size() ? r.alarmed[i + 1].over - 0.01f : 1.0f;
            ImGui::BeginDisabled(least > most);
            ImGui::SliderFloat("From alarm", &a.over, std::min(least, most), std::max(least, most), "%.2f", ImGuiSliderFlags_AlwaysClamp);
            done |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            item_help("From alarm", "How frightened it must be: 0.2 is a rifle shot about 250 m off, 1 one within 50 m (the Game panel says how keen their ears are). Calm again, it goes back to its day.");
            done |= does(a.does);
            if (ImGui::SmallButton("Take it out")) gone = i;
            item_help("Take it out", "This much alarm no longer changes what it does.");
            ImGui::TreePop();
        } else {
            item_help(text, "What it does instead once this alarmed. Click to change it.");
        }
        ImGui::PopID();
    }
    if (gone) close_one("##alarm", r.alarmed.size(), *gone);
    ImGui::PopID();
    if (gone) {
        r.alarmed.erase(r.alarmed.begin() + static_cast<std::ptrdiff_t>(*gone));
        done = true;
    }
    const float last = r.alarmed.empty() ? 0.0f : r.alarmed.back().over;
    ImGui::BeginDisabled(r.alarmed.size() >= world::k_max_routine_alarms || last > 0.98f);
    if (ImGui::SmallButton("Add what it does when alarmed")) {
        world::RoutineAlarm a;
        a.over = r.alarmed.empty() ? 0.2f : std::min(std::round((last + 1.0f) * 50.0f) / 100.0f, 1.0f);
        a.does = r.alarmed.empty() ? RoutineEntry{0.0f, "watch", RoutineAt::stay, {}, 1.4f} : RoutineEntry{0.0f, "flee", RoutineAt::home, {}, 5.0f};
        r.alarmed.push_back(std::move(a));
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Add what it does when alarmed", "First it stops and watches; add another and it runs home when more frightened.");
    if (done && r != routines[*at]) run("set_routine", routine_args(r));
    ImGui::PopID();
    ImGui::PopID();
}

// --- Behaviours ---

bool PeopleEditors::draw_condition(BehaviourCondition& c) {
    bool done = false;
    const auto now = std::find_if(k_conditions.begin(), k_conditions.end(), [&c](const Condition& k) { return k.when == c.when; });
    if (ImGui::BeginCombo("When", now != k_conditions.end() ? now->text : "")) {
        for (const Condition& k : k_conditions) {
            if (ImGui::Selectable(k.text, k.when == c.when) && k.when != c.when) {
                c = fresh_condition(k.when);
                done = true;
            }
        }
        ImGui::EndCombo();
    }
    item_help("When", "What must be so for it to change. With more than one, all of them at once.");
    const auto slider = [&](const char* label, float least, float most, const char* format, ImGuiSliderFlags flags, const char* about) {
        ImGui::SliderFloat(label, &c.value, least, most, format, flags | ImGuiSliderFlags_AlwaysClamp);
        done |= ImGui::IsItemDeactivatedAfterEdit();
        item_help(label, about);
    };
    switch (c.when) {
    case BehaviourWhen::sensed: {
        const auto kind = std::find_if(k_noticed.begin(), k_noticed.end(), [&c](const auto& n) { return c.kind == n.first; });
        if (ImGui::BeginCombo("Notices", kind != k_noticed.end() ? kind->second : c.kind.c_str())) {
            for (const auto& n : k_noticed) {
                if (ImGui::Selectable(n.second, c.kind == n.first) && c.kind != n.first) {
                    c.kind = n.first;
                    done = true;
                }
            }
            ImGui::EndCombo();
        }
        item_help("Notices", "What alarmed it most of late.");
        break;
    }
    case BehaviourWhen::alarm_over:
    case BehaviourWhen::alarm_under:
        slider("Alarm", 0.01f, 1.0f, "%.2f", ImGuiSliderFlags_None, "How frightened it is: 0.2 is a rifle shot about 250 m off, 1 one within 50 m (the Game panel says how keen their ears are).");
        break;
    case BehaviourWhen::after:
        slider("Seconds", 1.0f, 86400.0f, "%.0f s", ImGuiSliderFlags_Logarithmic, "How long it has been doing this.");
        break;
    case BehaviourWhen::hour:
        // (Never the same: one on the other is a step short of it.)
        if (hour("From", c.value, 0.0f, 24.0f - k_step, "When the time begins.")) {
            if (std::fabs(c.value - c.until) < k_step * 0.5f) c.value += c.value > 12.0f ? -k_step : k_step;
            done = true;
        }
        if (hour("Until", c.until, 0.0f, 24.0f - k_step, "When it ends. Earlier than From: over midnight.")) {
            if (std::fabs(c.value - c.until) < k_step * 0.5f) c.until += c.until > 12.0f ? -k_step : k_step;
            done = true;
        }
        break;
    case BehaviourWhen::arrived:
    case BehaviourWhen::failed: break;
    }
    return done;
}

bool PeopleEditors::draw_transition(Behaviour& b, usize state, usize which, bool& gone, bool& sooner) {
    BehaviourState& s = b.states[state];
    BehaviourTransition& t = s.transitions[which];
    std::string text = "To " + plain(t.to) + " when ";
    for (usize i = 0; i < t.conditions.size(); ++i) text += (i > 0 ? " and " : "") + condition_text(t.conditions[i]);
    if (!ImGui::TreeNodeEx("##change", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", text.c_str())) {
        item_help("Then", text + ". Click to change it.");
        return false;
    }
    bool done = false;
    if (ImGui::BeginCombo("Goes to", plain(t.to).c_str())) {
        for (const BehaviourState& o : b.states) {
            if (o.name == s.name) continue;
            if (ImGui::Selectable(plain(o.name).c_str(), o.name == t.to) && o.name != t.to) {
                t.to = o.name;
                done = true;
            }
        }
        ImGui::EndCombo();
    }
    item_help("Goes to", "Which of this behaviour's states it changes to.");
    std::optional<usize> out;
    for (usize i = 0; i < t.conditions.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (i > 0) ImGui::TextDisabled("and");
        done |= draw_condition(t.conditions[i]);
        if (t.conditions.size() > 1) {
            if (ImGui::SmallButton("Take this out")) out = i;
            item_help("Take this out", "It no longer needs to be so.");
        }
        ImGui::PopID();
    }
    if (out) {
        t.conditions.erase(t.conditions.begin() + static_cast<std::ptrdiff_t>(*out));
        done = true;
    }
    ImGui::BeginDisabled(t.conditions.size() >= world::k_max_behaviour_conditions);
    if (ImGui::SmallButton("And when...")) {
        t.conditions.push_back(fresh_condition(BehaviourWhen::after));
        done = true;
    }
    ImGui::EndDisabled();
    item_help("And when...", "One more thing that must be so at the same time. At most 4.");
    if (which > 0) {
        beside(button_width("Try it sooner"));
        if (ImGui::SmallButton("Try it sooner")) {
            sooner = true;
            done = true;
        }
        item_help("Try it sooner", "They are tried from the top: the first that fits is taken. Moves this one up.");
    }
    beside(button_width("Remove"));
    if (ImGui::SmallButton("Remove")) gone = true;
    item_help("Remove", "It no longer changes this way.");
    ImGui::TreePop();
    return done;
}

void PeopleEditors::draw_behaviours() {
    begin_tab(3);
    const std::vector<Behaviour>& behaviours = m_state.scene.behaviours;
    hint("What people do as things happen to them: states, and what makes them change from one to another. Give one to a person under Everyone.");
    const auto taken = [&behaviours](const std::string& name) { return world::find_behaviour(behaviours, name) != nullptr; };
    if (ImGui::Button("New behaviour")) {
        Behaviour b;
        b.name = free_name("Runs from shots", taken);
        BehaviourState day, flee, hide;
        day.name = "day";
        day.transitions.push_back({"flee", {fresh_condition(BehaviourWhen::sensed)}});
        flee.name = "flee";
        flee.own = true;
        flee.does = {0.0f, "flee", RoutineAt::home, {}, 5.0f};
        flee.transitions.push_back({"hide", {fresh_condition(BehaviourWhen::arrived)}});
        flee.transitions.push_back({"hide", {fresh_condition(BehaviourWhen::failed)}});
        hide.name = "hide";
        hide.own = true;
        hide.does.activity = "hide";
        hide.transitions.push_back({"day", {fresh_condition(BehaviourWhen::after), fresh_condition(BehaviourWhen::alarm_under)}});
        b.states = {day, flee, hide};
        if (run("set_behaviour", behaviour_args(b))) m_behaviour = {b.name, behaviours.size() - 1};
    }
    item_help("New behaviour", "Begins as one who runs home from a shot, hides there a minute, and goes back to its day once calm. Change any of it.");
    show_error();
    ImGui::PushID("behaviours");
    const std::optional<usize> at = pick_one(Kind::behaviour, behaviours, m_behaviour);
    if (!at) hint("There are none yet.");
    if (!at || draw_head(Kind::behaviour, behaviours, *at, m_behaviour)) {
        ImGui::PopID();
        return;
    }
    m_behaviour_draft.follow(behaviours[*at]);
    Behaviour& b = m_behaviour_draft.now;
    ImGui::PushID(b.name.c_str());
    ImGui::SeparatorText("States");
    bool done = false;
    std::optional<usize> gone, first;
    const auto has_state = [&b](const std::string& name) { return world::behaviour_state_named(b, name).has_value(); };
    for (usize i = 0; i < b.states.size(); ++i) {
        BehaviourState& s = b.states[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string text = plain(s.name) + (s.own ? ": " + (s.does.activity == s.name ? std::string() : plain(s.does.activity) + ", ") + where_text(s.does) : std::string(": as its routine says")) + (i == 0 ? "  (begins here)" : "");
        if (!ImGui::TreeNodeEx("##state", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", text.c_str())) {
            item_help(text, "Click to change what it does then, and what makes it change to another.");
            ImGui::PopID();
            continue;
        }
        if (const std::optional<std::string> typed = text_box("State", s.name, world::k_max_tag_bytes)) {
            const std::string to = word_of(*typed);
            if (to.empty()) {
                m_error = "A state's name needs a letter or a number.";
            } else if (to != s.name && has_state(to)) {
                m_error = "There is a state named \"" + to + "\" already.";
            } else if (to != s.name) {
                for (BehaviourState& o : b.states) {
                    for (BehaviourTransition& t : o.transitions) {
                        if (t.to == s.name) t.to = to;
                    }
                }
                s.name = to;
                done = true;
            }
        }
        item_help("State", "What this state is called, in small letters.");
        bool routine = !s.own;
        if (ImGui::Checkbox("As its routine says", &routine)) {
            s.own = !routine;
            s.does = {};
            if (s.own) s.does.activity = "watch";
            done = true;
        }
        item_help("As its routine says", "On: it does what its daily routine says. Off: something of its own, below.");
        if (s.own) done |= does(s.does);
        std::optional<usize> out, sooner;
        for (usize t = 0; t < s.transitions.size(); ++t) {
            ImGui::PushID(static_cast<int>(t));
            bool remove = false, up = false;
            done |= draw_transition(b, i, t, remove, up);
            if (remove) out = t;
            if (up) sooner = t;
            ImGui::PopID();
        }
        if (sooner) {
            std::swap(s.transitions[*sooner - 1], s.transitions[*sooner]);
            keep_open("##change", s.transitions.size(), [&sooner](std::vector<int>& open) { std::swap(open[*sooner - 1], open[*sooner]); });
        }
        if (out) {
            close_one("##change", s.transitions.size(), *out);
            s.transitions.erase(s.transitions.begin() + static_cast<std::ptrdiff_t>(*out));
            done = true;
        }
        ImGui::BeginDisabled(b.states.size() < 2 || s.transitions.size() >= world::k_max_behaviour_transitions);
        if (ImGui::SmallButton("Add a change")) {
            s.transitions.push_back({b.states[i == 0 ? 1 : 0].name, {fresh_condition(BehaviourWhen::after)}});
            done = true;
        }
        ImGui::EndDisabled();
        item_help("Add a change", b.states.size() < 2 ? "Add another state first: there is nothing to change to." : "Another way out of this state, and when it is taken. At most 8.");
        if (i > 0) {
            beside(button_width("Begin here"));
            if (ImGui::SmallButton("Begin here")) first = i;
            item_help("Begin here", "People with this behaviour start in this state.");
        }
        beside(button_width("Remove state"));
        ImGui::BeginDisabled(b.states.size() == 1);
        if (ImGui::SmallButton("Remove state")) gone = i;
        ImGui::EndDisabled();
        item_help("Remove state", "Takes it out, with the changes that lead to it. The last one stays.");
        ImGui::TreePop();
        ImGui::PopID();
    }
    if (first) {
        keep_states_open(b.states.size(), [&first](auto& open) {
            std::rotate(open.begin(), open.begin() + static_cast<std::ptrdiff_t>(*first), open.begin() + static_cast<std::ptrdiff_t>(*first) + 1);
        });
        std::rotate(b.states.begin(), b.states.begin() + static_cast<std::ptrdiff_t>(*first), b.states.begin() + static_cast<std::ptrdiff_t>(*first) + 1);
        done = true;
    } else if (gone) {
        const std::string name = b.states[*gone].name;
        keep_states_open(b.states.size(), [&gone](auto& open) { open.erase(open.begin() + static_cast<std::ptrdiff_t>(*gone)); });
        b.states.erase(b.states.begin() + static_cast<std::ptrdiff_t>(*gone));
        for (BehaviourState& s : b.states) std::erase_if(s.transitions, [&name](const BehaviourTransition& t) { return t.to == name; });
        done = true;
    }
    ImGui::BeginDisabled(b.states.size() >= world::k_max_behaviour_states);
    if (ImGui::SmallButton("Add a state")) {
        BehaviourState s;
        s.name = word_of(free_name("state", [&](const std::string& n) { return has_state(word_of(n)); }));
        s.own = true;
        s.does.activity = "watch";
        b.states.push_back(std::move(s));
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Add a state", "Another thing it can be doing. Nothing leads to it until you add a change to it in another state. At most 16.");
    if (done && b != behaviours[*at]) run("set_behaviour", behaviour_args(b));
    ImGui::PopID();
    ImGui::PopID();
}

// --- Groups ---

namespace {

template <typename T>
void find_names(const std::vector<T>& list, std::string_view find, std::vector<std::string>& out) {
    for (const T& t : list) {
        if (out.size() >= k_found_most) break;
        if (holds(t.name, find)) out.push_back(t.name);
    }
}

} // namespace

bool PeopleEditors::draw_shares(const char* label, std::vector<GroupShare>& shares, bool needs_one, const Source& source) {
    bool done = false;
    ImGui::PushID(label);
    double total = 0.0;
    for (const GroupShare& s : shares) total += s.weight;
    std::optional<usize> gone;
    for (usize i = 0; i < shares.size(); ++i) {
        GroupShare& share = shares[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
        if (choose("##name", share.name, nullptr, Typed::no, source)) done = true;
        beside(ImGui::GetFontSize() * 8.0f);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
        ImGui::SliderFloat("##weight", &share.weight, 0.1f, 100.0f, "weight %.1f", ImGuiSliderFlags_Logarithmic);
        done |= ImGui::IsItemDeactivatedAfterEdit();
        item_help("Weight", "How likely, against the others here: 2 is twice as likely as 1.");
        ImGui::SameLine();
        hint("%.0f%%", total > 0.0 ? share.weight / total * 100.0 : 0.0);
        ImGui::SameLine();
        ImGui::BeginDisabled(needs_one && shares.size() == 1);
        if (ImGui::SmallButton("Remove")) gone = i;
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (gone) {
        shares.erase(shares.begin() + static_cast<std::ptrdiff_t>(*gone));
        done = true;
    }
    ImGui::BeginDisabled(shares.size() >= world::k_max_group_shares);
    std::string added;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    if (choose("Add##share", added, nullptr, Typed::no, source) && !added.empty() &&
        std::none_of(shares.begin(), shares.end(), [&](const GroupShare& s) { return s.name == added; })) {
        shares.push_back({added, 1.0f});
        done = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return done;
}

void PeopleEditors::draw_groups() {
    begin_tab(4);
    const world::Scene& scene = m_state.scene;
    const std::vector<Group>& groups = scene.groups;
    hint("Groups of people who belong together: a gang, a town's guard, a wolf pack. What its members look like, do "
         "and how it feels about others; its spawn rules make many members at once.");
    const auto taken = [&groups](const std::string& name) { return world::find_group(groups, name) != nullptr; };
    ImGui::BeginDisabled(scene.person_looks.empty());
    if (ImGui::Button("New group")) {
        Group g;
        g.name = free_name("Gang", taken);
        g.looks = {{scene.person_looks.front().name, 1.0f}};
        if (run("set_group", group_args(g))) m_group = {g.name, groups.size() - 1};
    }
    ImGui::EndDisabled();
    item_help("New group", scene.person_looks.empty() ? "Make a look first, on the Looks tab: a member needs one." : "A new group whose members have the first look. Change any of it.");
    show_error();
    ImGui::PushID("groups");
    const std::optional<usize> at = pick_one(Kind::group, groups, m_group);
    if (!at) hint("There are none yet.");
    if (!at || draw_head(Kind::group, groups, *at, m_group)) {
        ImGui::PopID();
        return;
    }
    m_group_draft.follow(groups[*at]);
    Group& g = m_group_draft.now;
    ImGui::PushID(g.name.c_str());
    bool done = false;
    float color[3] = {g.color.x, g.color.y, g.color.z};
    if (ImGui::ColorEdit3("Colour", color)) g.color = {color[0], color[1], color[2]};
    done |= ImGui::IsItemDeactivatedAfterEdit();
    item_help("Colour", "What marks the group in the editor.");
    ImGui::SliderFloat("Feels about the player", &g.player, -100.0f, 100.0f, "%.0f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    item_help("Feels about the player", "-100: kill on sight. 0: doesn't care. 100: as one of its own.");

    ImGui::SeparatorText("Members look like");
    done |= draw_shares("looks", g.looks, true, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.person_looks, find, out); });
    ImGui::SeparatorText("Their day");
    if (g.routines.empty()) hint("None: members stay where they are made.");
    done |= draw_shares("routines", g.routines, false, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.routines, find, out); });
    ImGui::SeparatorText("How they act");
    if (g.behaviours.empty()) hint("None: their routine alone.");
    done |= draw_shares("behaviours", g.behaviours, false, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.behaviours, find, out); });

    ImGui::SeparatorText("Feelings about other groups");
    if (groups.size() < 2) hint("Make another group to set how this one feels about it.");
    // Only the rows in view are drawn (a scene may have 256 groups).
    const float row = ImGui::GetFrameHeightWithSpacing();
    const int others = static_cast<int>(groups.size()) - 1;
    if (others > 0) ImGui::BeginChild("feelings", ImVec2(0.0f, row * static_cast<float>(std::min(others, 10)) + 4.0f), ImGuiChildFlags_None);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(groups.size()), row);
    while (clipper.Step())
    for (int gi = clipper.DisplayStart; gi < clipper.DisplayEnd; ++gi) {
        const Group& other = groups[static_cast<usize>(gi)];
        if (other.name == g.name) continue;
        auto it = std::find_if(g.relations.begin(), g.relations.end(), [&](const world::GroupRelation& r) { return r.group == other.name; });
        float value = it == g.relations.end() ? 0.0f : it->value;
        ImGui::PushID(other.name.c_str());
        ImGui::SliderFloat(other.name.c_str(), &value, -100.0f, 100.0f, "%.0f");
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            if (it == g.relations.end()) g.relations.push_back({other.name, value});
            else it->value = value;
            std::erase_if(g.relations, [](const world::GroupRelation& r) { return r.value == 0.0f; });
            done = true;
        }
        item_help(other.name, "How this group feels about that one: -100 kill on sight, 0 doesn't care, 100 as its own. "
                              "The other's feeling back is set on its own page.");
        ImGui::PopID();
    }
    if (others > 0) ImGui::EndChild();

    ImGui::SeparatorText("Spawn rules");
    std::optional<usize> gone_rule;
    std::optional<std::string> spawn_now;
    for (usize i = 0; i < g.spawns.size(); ++i) {
        GroupSpawn& sp = g.spawns[i];
        ImGui::PushID(static_cast<int>(i));
        // (Formatted in place: no strings made a frame for each rule.)
        const bool open = sp.tag.empty()
                              ? ImGui::TreeNodeEx("##spawn", ImGuiTreeNodeFlags_SpanAvailWidth, "%s: %u within %d m", sp.name.c_str(), sp.count, static_cast<int>(sp.radius))
                              : ImGui::TreeNodeEx("##spawn", ImGuiTreeNodeFlags_SpanAvailWidth, "%s: %u at places tagged %s", sp.name.c_str(), sp.count, sp.tag.c_str());
        if (open) {
            if (const std::optional<std::string> typed = text_box("Rule", sp.name, world::k_max_tag_bytes)) {
                const std::string to = word_of(*typed);
                if (to.empty() || std::any_of(g.spawns.begin(), g.spawns.end(), [&](const GroupSpawn& o) { return &o != &sp && o.name == to; })) {
                    m_error = "A rule needs a name of its own, of letters and numbers.";
                } else if (to != sp.name) {
                    sp.name = to;
                    done = true;
                }
            }
            int count = static_cast<int>(sp.count);
            ImGui::DragInt("How many", &count, 1.0f, 1, static_cast<int>(world::k_max_spawned));
            sp.count = static_cast<u32>(std::clamp(count, 1, static_cast<int>(world::k_max_spawned)));
            done |= ImGui::IsItemDeactivatedAfterEdit();
            item_help("How many", "Members it makes each time (at most 4096).");
            if (choose("At places tagged", sp.tag, "Anywhere in the disc", Typed::no, tags())) done = true;
            item_help("At places tagged", "Members are made at these places in turn (a base's beds, a camp's posts), each living there. None: anywhere within the radius.");
            double centre[3] = {sp.centre.x, sp.centre.y, sp.centre.z};
            room_for_numbers("Middle");
            if (ImGui::DragScalarN("Middle", ImGuiDataType_Double, centre, 3, 0.1f, nullptr, nullptr, "%.1f")) sp.centre = {centre[0], centre[1], centre[2]};
            done |= ImGui::IsItemDeactivatedAfterEdit();
            item_help("Middle", "The middle of where they are made, metres.");
            if (ImGui::SmallButton("Here")) {
                sp.centre = ahead_of_camera(m_state.camera, 10.0);
                done = true;
            }
            item_help("Here", "The middle goes 10 m in front of the camera.");
            ImGui::SliderFloat("Radius", &sp.radius, 0.0f, 1000.0f, "%.0f m", ImGuiSliderFlags_Logarithmic);
            done |= ImGui::IsItemDeactivatedAfterEdit();
            item_help("Radius", sp.tag.empty() ? "How far from the middle they may be made." : "Only places this near the middle (0: any).");
            ImGui::TextUnformatted("Their day (none: the group's)");
            done |= draw_shares("spawn routines", sp.routines, false, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.routines, find, out); });
            ImGui::TextUnformatted("How they act (none: the group's)");
            done |= draw_shares("spawn behaviours", sp.behaviours, false, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.behaviours, find, out); });
            if (ImGui::Button("Spawn now")) spawn_now = sp.name;
            item_help("Spawn now", "Makes the members now, as this rule says. One undo takes them all away again.");
            beside(button_width("Remove rule"));
            if (ImGui::SmallButton("Remove rule")) gone_rule = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (gone_rule) {
        g.spawns.erase(g.spawns.begin() + static_cast<std::ptrdiff_t>(*gone_rule));
        done = true;
    }
    ImGui::BeginDisabled(g.spawns.size() >= world::k_max_group_spawns);
    if (ImGui::SmallButton("Add a spawn rule")) {
        GroupSpawn sp;
        sp.name = word_of(free_name("rule", [&](const std::string& n) {
            return std::any_of(g.spawns.begin(), g.spawns.end(), [&](const GroupSpawn& o) { return o.name == word_of(n); });
        }));
        sp.centre = ahead_of_camera(m_state.camera, 10.0);
        g.spawns.push_back(std::move(sp));
        done = true;
    }
    ImGui::EndDisabled();
    item_help("Add a spawn rule", "A rule that makes many members at once: so many in a ring, or at the places with a tag.");

    ImGui::SeparatorText("Quick spawn");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
    ImGui::DragInt("##quick count", &m_quick_count, 1.0f, 1, static_cast<int>(world::k_max_spawned));
    m_quick_count = std::clamp(m_quick_count, 1, static_cast<int>(world::k_max_spawned));
    ImGui::SameLine();
    const bool quick = ImGui::Button("Spawn here");
    item_help("Spawn here", "Makes this many members in a 10 m ring in front of the camera. One undo takes them away.");

    if (done && g != groups[*at]) run("set_group", group_args(g));
    const std::string name = g.name;
    ImGui::PopID();
    ImGui::PopID();
    // (Last: the group's copy may be made again after either.)
    if (spawn_now) {
        run("spawn_group", {{"group", name}, {"spawn", *spawn_now}});
    } else if (quick) {
        const DVec3 c = ahead_of_camera(m_state.camera, 15.0);
        run("spawn_group", {{"group", name}, {"count", m_quick_count}, {"centre", Json::array({c.x, c.y, c.z})}, {"radius", 10.0}});
    }
}

// --- People ---

std::optional<world::PersonId> PeopleEditors::draw_add_person() {
    begin_tab(0);
    show_error();
    const world::Scene& scene = m_state.scene;
    if (world::find_person_look(scene.person_looks, m_new_look) == nullptr) m_new_look = scene.person_looks.empty() ? std::string() : scene.person_looks.front().name;
    std::optional<world::PersonId> made;
    ImGui::BeginDisabled(scene.person_looks.empty());
    if (ImGui::Button("Add a person")) {
        DVec3 at = ahead_of_camera(m_state.camera, 5.0);
        // On the ground there; without a landscape, a grown person's eyes below the camera's.
        const std::optional<double> ground = scene.terrain.height_at(at.x, at.z);
        at.y = ground ? *ground : m_state.camera.position.y - 1.7;
        const ai::CommandResult r = m_commands.execute("create_people", {{"people", Json::array({Json{{"look", m_new_look}, {"position", Json::array({at.x, at.y, at.z})}}})}}, {0, true});
        m_error = r.ok ? std::string() : r.error;
        if (r.ok) made = r.value["ids"][0].get<world::PersonId>();
    }
    ImGui::EndDisabled();
    item_help("Add a person", scene.person_looks.empty() ? "Make a look first, on the Looks tab: how the person is to look." : "Puts someone of this look on the ground in front of the camera.");
    if (scene.person_looks.size() > 1) {
        beside(ImGui::GetFontSize() * 9.0f);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        choose("##new look", m_new_look, nullptr, Typed::no, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.person_looks, find, out); });
        item_help("Look", "How the next person added looks.");
    }
    return made;
}

void PeopleEditors::draw_person(const Person& person) {
    begin_tab(0);
    const world::Scene& scene = m_state.scene;
    if (person.id >= world::k_mod_person_base) {
        hint("Brought by a mod: it is changed in the mod.");
        return;
    }
    m_person_draft.follow(person);
    Person& p = m_person_draft.now;
    ImGui::PushID(static_cast<int>(p.id));
    Json to = Json::object();
    if (const std::optional<std::string> name = text_box("Name", p.name, world::k_max_name_bytes, "(no name)")) to["name"] = *name;
    item_help("Name", "What the person is called. Two may share one.");
    if (choose("Look", p.look, nullptr, Typed::no, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.person_looks, find, out); })) to["look"] = p.look;
    item_help("Look", "How it looks: one of those on the Looks tab.");
    if (const PersonLook* its = world::find_person_look(scene.person_looks, p.look); its != nullptr && its->tints.size() > 1) {
        if (ImGui::SmallButton("Another colour")) to["seed"] = (p.seed + 1u) % static_cast<u32>(its->tints.size());
        item_help("Another colour", "The next of the colours its look comes in.");
    }
    if (choose("Home", p.home, "None", Typed::no, places())) to["home"] = p.home;
    item_help("Home", "The place it goes home to, and looks for others near. Places are made with Add, Place.");
    if (choose("Routine", p.routine, "None", Typed::no, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.routines, find, out); })) to["routine"] = p.routine;
    item_help("Routine", "What it does through the day: one of those on the Routines tab. None: it stays where it is.");
    if (choose("Behaviour", p.behaviour, "None", Typed::no, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.behaviours, find, out); })) to["behaviour"] = p.behaviour;
    item_help("Behaviour", "What it does as things happen to it: one of those on the Behaviours tab. None: its routine alone.");
    if (choose("Group", p.group, "None", Typed::no, [&scene](std::string_view find, std::vector<std::string>& out) { find_names(scene.groups, find, out); })) to["group"] = p.group;
    item_help("Group", "Who it belongs with (a gang, a town's guard): one of those on the Groups tab. None: nobody.");
    double at[3] = {p.position.x, p.position.y, p.position.z};
    room_for_numbers("Starts at");
    if (ImGui::DragScalarN("Starts at", ImGuiDataType_Double, at, 3, 0.05f, nullptr, nullptr, "%.2f")) p.position = {at[0], at[1], at[2]};
    if (ImGui::IsItemDeactivatedAfterEdit()) to["position"] = Json::array({at[0], at[1], at[2]});
    item_help("Starts at", "Where it stands when the world begins, metres.");
    ImGui::SliderFloat("Faces", &p.yaw, -180.0f, 180.0f, "%.0f deg");
    if (ImGui::IsItemDeactivatedAfterEdit()) to["yaw"] = std::clamp(p.yaw, -360.0f, 360.0f);
    item_help("Faces", "Which way it stands when the world begins: 0 looks along Z (blue), 90 along X (red).");
    const bool gone = ImGui::SmallButton("Remove person");
    item_help("Remove person", "Takes this person out of the world. Undo brings it back.");
    ImGui::PopID();
    // (Last: `person` may be gone after either.)
    if (gone) {
        run("remove_people", {{"ids", Json::array({p.id})}});
    } else if (!to.empty()) {
        to["id"] = p.id;
        run("set_person", to);
    }
}

} // namespace giant::editor
