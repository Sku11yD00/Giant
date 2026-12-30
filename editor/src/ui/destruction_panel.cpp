#include "destruction_panel.h"

#include "icons.h"
#include "look.h"
#include "setting_tips.h"

#include "../destruction_quality.h"
#include "../fire_state.h"
#include "../physics_state.h"
#include "../play_state.h"
#include "../smoke_state.h"

#include "giant/core/log.h"
#include "giant/world/scene.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace giant::editor {

using ai::Json;

namespace {

bool playing(const EditorState& state) { return state.play != nullptr && state.play->playing(); }

// make_breakable's reasons in the panel's words: many things left as they are, and one that cannot.
struct Reason {
    std::string_view said, many, one;
};
constexpr std::array<Reason, 11> k_reasons{{
    {"a kit (set_kit_breakable, or its id here)", "building sets (tick Building sets too)", "It is a building set: tick Breaks."},
    {"not a mesh or a cube", "round shapes and lights", "Only models and blocks can be cut to break."},
    {"a person", "people", "It is a person."},
    {"moves", "things that move", "It moves (its Physics is dynamic, it swings, or a cutscene moves it). Only what stands still can be made to break."},
    {"wears hair", "things with hair", "It wears hair."},
    {"does not collide", "things without collision", "Nothing can bump into it: turn on collision under Physics first."},
    {"a plant", "plants", "It is a plant."},
    {"flesh", "bodies", "It is flesh."},
    {"over 60 m", "things over 60 m", "It is over 60 m."},
    {"the ground", "wide flat ground", "It is the ground."},
    {"could not be cut", "models that could not be cut", "It could not be cut."},
}};

std::string in_many_words(const std::map<std::string, u64>& left) {
    std::string out;
    for (const auto& entry : left) {
        const std::string& why = entry.first;
        const u64 count = entry.second;
        const auto r = std::find_if(k_reasons.begin(), k_reasons.end(), [&why](const Reason& one) { return one.said == why; });
        if (!out.empty()) out += ", ";
        out += std::to_string(count) + " " + (r != k_reasons.end() ? std::string(r->many) : why);
    }
    return out;
}

} // namespace

void DestructionPanel::run(const char* command, const Json& args, u64 merge_group) {
    const ai::CommandResult r = m_commands.execute(command, args, {merge_group, true});
    m_error = r.ok ? std::string() : r.error;
    m_error_in = m_card;
    if (!r.ok) log_warning("editor", std::string(command) + ": " + r.error);
}

void DestructionPanel::error_in(const char* card) {
    m_card = card;
    if (m_error_in == m_card && !m_error.empty()) ImGui::TextWrapped("%s", m_error.c_str());
}

u64 DestructionPanel::edit_group() const { return (static_cast<u64>(ImGui::GetItemID()) << 32) | m_epoch; }

void DestructionPanel::times(const char* label, const char* command, const char* field, float value, float most, const char* about) {
    if (Cards::reset_dot(value != 1.0f, label)) run(command, {{field, 1.0f}});
    float v = value;
    if (ImGui::DragFloat(label, &v, 0.01f, 0.0f, most, "%.2f x", ImGuiSliderFlags_AlwaysClamp)) run(command, {{field, v}}, edit_group());
    item_help(label, about);
}

void DestructionPanel::draw() {
    if (!ImGui::IsAnyItemActive()) ++m_epoch;
    m_cards.find_box();
    make_some();
    if (m_cards.begin("How much at once", icons::gauge, {"Level", "Falling pieces", "Moving pieces", "Flying rubble", "Bent pieces", "Falls as solid within"})) {
        error_in("How much at once");
        draw_quality();
        m_cards.end();
    }
    if (m_cards.begin("Dust, chips and sound", icons::hammer, {"Dust", "Chips", "Sound", "Shake"})) {
        error_in("Dust, chips and sound");
        draw_show();
        m_cards.end();
    }
    if (m_cards.begin("Cracks and dents", icons::layers, {"Leave marks", "Most kept", "Clear marks"})) {
        error_in("Cracks and dents");
        draw_marks();
        m_cards.end();
    }
    if (m_cards.begin("Smoke and fire", icons::flame, {"Smoke", "Blasts set fires", "Fire spreads", "Clear smoke"})) {
        error_in("Smoke and fire");
        draw_smoke_and_fire();
        m_cards.end();
    }
    if (m_cards.begin("Make things break", icons::box, {"Make everything breakable"})) {
        error_in("Make things break");
        draw_make_breakable();
        m_cards.end();
    }
    m_cards.finish();
}

void DestructionPanel::draw_quality() {
    if (m_state.physics == nullptr) {
        ImGui::TextDisabled("No physics here.");
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("To try out on this PC: not saved, no undo. Your game follows the player's graphics level.");
    ImGui::PopStyleColor();
    const DestructionQuality q = m_state.physics->destruction(); // (a copy: a change below moves it)
    static constexpr std::array<const char*, k_destruction_levels> k_names{"Low", "Medium", "High", "Ultra"};
    const AutoEdit<int> level = Cards::auto_choice("Level", static_cast<int>(q.automatic), q.chosen ? std::optional<int>(static_cast<int>(*q.chosen)) : std::nullopt, k_names,
                                                   "How much destruction this PC shows at once. What breaks and which building falls is the same at every level.");
    if (level.changed) {
        run("set_destruction_quality", {{"level", level.value ? to_string(static_cast<DestructionLevel>(*level.value)) : "auto"}});
    }
    DestructionQuality plain = q; // (the level's own amounts)
    plain.max_loose = plain.max_awake = plain.max_flying = plain.max_bends = std::nullopt;
    plain.simulate_radius = std::nullopt;
    const DestructionAmounts own = plain.amounts();
    const auto count = [&](const char* label, const char* field, u32 automatic, std::optional<u32> chosen, u32 most, const char* about) {
        const AutoEdit<float> e = Cards::auto_float(label, static_cast<float>(automatic), chosen ? std::optional<float>(static_cast<float>(*chosen)) : std::nullopt, 0.0f,
                                                    static_cast<float>(most), "%.0f", about, std::max(0.5f, 0.005f * static_cast<float>(chosen.value_or(automatic))));
        if (e.changed) run("set_destruction_quality", {{field, e.value ? Json(static_cast<u32>(*e.value + 0.5f)) : Json(nullptr)}}, edit_group());
    };
    count("Falling pieces", "max_loose", own.max_loose, q.max_loose, DestructionQuality::k_most_loose, "Pieces that fall or lie as solid bodies at once.");
    count("Moving pieces", "max_awake", own.max_awake, q.max_awake, DestructionQuality::k_most_awake, "Moving at once, before small ones fly as rubble that touches nothing.");
    count("Flying rubble", "max_flying", own.max_flying, q.max_flying, DestructionQuality::k_most_flying, "Small rubble in the air at once.");
    count("Bent pieces", "max_bends", own.max_bends, q.max_bends, DestructionQuality::k_most_bends, "Pieces hanging bent at once.");
    const AutoEdit<float> reach =
        Cards::auto_float("Falls as solid within", static_cast<float>(own.simulate_radius), q.simulate_radius ? std::optional<float>(static_cast<float>(*q.simulate_radius)) : std::nullopt,
                          static_cast<float>(DestructionQuality::k_least_radius), static_cast<float>(DestructionQuality::k_most_radius), "%.0f m",
                          "How far from the camera pieces fall as solid bodies.", 2.0f);
    if (reach.changed) run("set_destruction_quality", {{"simulate_radius", reach.value ? Json(*reach.value) : Json(nullptr)}}, edit_group());
}

void DestructionPanel::draw_show() {
    const world::Destruction d = m_state.scene.destruction;
    ImGui::BeginDisabled(m_state.break_effects == nullptr);
    times("Dust", "set_break_effects", "dust", d.dust, world::k_max_destruction_times, "Dust out of what breaks, times what each material makes. 0: none.");
    times("Chips", "set_break_effects", "chips", d.chips, world::k_max_destruction_times, "Chips, splinters and shards out of what breaks. 0: none.");
    times("Sound", "set_break_effects", "sound", d.sound, world::k_max_destruction_times, "How loud breaking is. 0: silent.");
    times("Shake", "set_break_effects", "shake", d.shake, world::k_max_destruction_times, "How much the view shakes near something heavy breaking. 0: not at all.");
    if (Cards::reset_dot(!d.glass_shatters, "Glass shatters by itself")) run("set_break_effects", {{"glass_shatters", true}});
    bool shatters = d.glass_shatters;
    if (ImGui::Checkbox("Glass shatters by itself", &shatters)) run("set_break_effects", {{"glass_shatters", shatters}});
    item_help("Glass shatters by itself", "Plain boxes of glass, mirrors, and boxes of glass in a breakable kit break into shards when struck, with nothing set up first: they are cut when simulating starts (one undo step). Off: they stay whole till made breakable.");
    ImGui::EndDisabled();
}

void DestructionPanel::draw_marks() {
    const world::Destruction d = m_state.scene.destruction;
    ImGui::BeginDisabled(m_state.physics == nullptr);
    if (Cards::reset_dot(!d.marks, "Leave marks")) run("set_damage_marks", {{"on", true}});
    bool on = d.marks;
    if (ImGui::Checkbox("Leave marks", &on)) run("set_damage_marks", {{"on", on}});
    item_help("Leave marks", "Blows leave cracks in walls, dents in metal, webs in glass and gouges in wood.");
    const u32 usual = world::Destruction{}.most_marks;
    if (Cards::reset_dot(d.most_marks != usual, "Most kept")) run("set_damage_marks", {{"most", usual}});
    int most = static_cast<int>(d.most_marks);
    if (ImGui::DragInt("Most kept", &most, 16.0f, 0, static_cast<int>(world::k_max_damage_marks), "%d", ImGuiSliderFlags_AlwaysClamp)) {
        run("set_damage_marks", {{"most", most}}, edit_group());
    }
    item_help("Most kept", "Marks kept at once: on Low and Medium fewer, on Ultra more. The oldest make way.");
    if (ImGui::SmallButton("Clear marks")) run("set_damage_marks", {{"clear", true}});
    item_help("Clear marks", "Takes away the marks there are now (no undo).");
    ImGui::EndDisabled();
}

void DestructionPanel::draw_smoke_and_fire() {
    const world::Destruction d = m_state.scene.destruction;
    ImGui::BeginDisabled(m_state.smoke == nullptr);
    times("Smoke", "set_smoke", "share", d.smoke, world::k_max_destruction_times, "Smoke and dust that fill rooms after a blast or a collapse. 0: none.");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(m_state.fire == nullptr);
    if (Cards::reset_dot(!d.fire, "Blasts set fires")) run("set_fire", {{"on", true}});
    bool on = d.fire;
    if (ImGui::Checkbox("Blasts set fires", &on)) run("set_fire", {{"on", on}});
    item_help("Blasts set fires", "Explosions set wood and plants of buildings alight.");
    times("Fire spreads", "set_fire", "spread", d.fire_spread, world::k_max_fire_spread, "How fast fire goes from one thing to the next. 0: it stays where it is.");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(m_state.smoke == nullptr);
    if (ImGui::SmallButton("Clear smoke")) run("set_smoke", {{"clear", true}});
    item_help("Clear smoke", "Takes away the smoke and dust in the air now (no undo).");
    ImGui::EndDisabled();
    if (m_state.fire != nullptr && m_state.fire->burning() > 0) ImGui::TextDisabled("%zu burning", m_state.fire->burning());
}

void DestructionPanel::begin_making() {
    m_made.clear();
    Making making;
    making.undo_group = (u64{0x6d616b65} << 32) | ++m_makings; // (no control's id: edit_group's ends in an epoch)
    making.generation = m_state.scene_generation;
    std::unordered_map<std::string, usize> of_file;
    const auto entities = std::span<const world::Entity>(m_state.scene.entities().data(), m_state.scene.authored());
    for (const world::Entity& e : entities) {
        std::string key;
        if (e.shape == world::Shape::kit) {
            const world::Kit* kit = m_state.scene.find_kit(e.kit);
            if (kit == nullptr || kit->breakable) continue;
        } else if (e.shape == world::Shape::mesh) {
            key = e.mesh;
        } else if (e.shape == world::Shape::cube) {
            key = "cubes"; // (no mesh's name: a file has an extension)
        } else {
            continue;
        }
        const auto [at, first] = of_file.try_emplace(key, making.groups.size());
        if (first) making.groups.emplace_back();
        making.groups[at->second].push_back(e.id);
    }
    m_making = std::move(making);
}

void DestructionPanel::make_some() {
    if (!m_making) return;
    Making& m = *m_making;
    if (m.generation != m_state.scene_generation) {
        m_making.reset();
        return;
    }
    using Clock = std::chrono::steady_clock;
    const Clock::time_point from = Clock::now();
    while (m.next < m.groups.size() && Clock::now() - from < std::chrono::milliseconds(20)) {
        // (What was deleted since is not asked for.)
        std::vector<world::EntityId>& ids = m.groups[m.next];
        std::erase_if(ids, [this](world::EntityId id) { return m_state.scene.find(id) == nullptr; });
        if (ids.empty()) {
            ++m.next;
            continue;
        }
        const world::Entity* one = m_state.scene.find(ids.front());
        Json args{{"ids", ids}, {"most_kits", 1}};
        if (!(one->shape == world::Shape::kit && m_sets_too)) args["all"] = true; // (all's rules: not the ground, no set)
        const ai::CommandResult r = m_commands.execute("make_breakable", args, {m.undo_group, true});
        if (!r.ok) {
            m_error = r.error;
            m_error_in = "Make things break";
            m.groups.resize(m.next); // (playing since, say: what is done stays)
            break;
        }
        m.made += r.value["made"].get<u64>();
        if (const auto now = r.value.find("breakable_now"); now != r.value.end()) m.made += ids.size();
        if (m.problem.empty() && !r.value["problems"].empty()) m.problem = r.value["problems"][0].get<std::string>();
        if (r.value["left"].get<u64>() > 0 && r.value["made"].get<u64>() > 0) {
            // Another look of the same file next, without what is done.
            std::erase_if(ids, [this](world::EntityId id) { return m_state.scene.find(id)->shape == world::Shape::kit; });
            continue;
        }
        for (const auto& [why, count] : r.value["skipped"].items()) {
            if (why != "breaks already") m.left[why] += count.get<u64>();
        }
        ++m.next;
    }
    if (m.next < m.groups.size()) return;
    m_made = std::to_string(m.made) + " made breakable.";
    if (!m.left.empty()) m_made += " Left as they are: " + in_many_words(m.left) + ".";
    if (!m.problem.empty()) m_made += " " + m.problem + ".";
    m_making.reset();
}

void DestructionPanel::draw_make_breakable() {
    ImGui::TextWrapped("One thing at a time: pick it, then the card Breaking in Details.");
    if (m_making) {
        const float share = static_cast<float>(m_making->next) / static_cast<float>(std::max<usize>(m_making->groups.size(), 1));
        ImGui::ProgressBar(share, ImVec2(-1.0f, 0.0f), ("Model " + std::to_string(m_making->next + 1) + " of " + std::to_string(m_making->groups.size())).c_str());
        if (ImGui::SmallButton("Stop")) {
            m_made = "Stopped: " + std::to_string(m_making->made) + " made breakable. Press it again to go on.";
            m_making.reset();
        }
        item_help("Stop", "What is done stays, and is one undo step.");
        return;
    }
    ImGui::BeginDisabled(playing(m_state));
    ImGui::Checkbox("Building sets too", &m_sets_too);
    item_help("Building sets too", "Also everything placed from a kit that does not break yet: modular walls and floors, but a lamp post or a crate made as a kit too.");
    if (ImGui::Button("Make everything breakable")) begin_making();
    item_help("Make everything breakable", playing(m_state) ? "Stop playing first." :
              "Walls, floors, roofs and blocks are cut to break by what they are made of. The ground, plants, people and what moves stay as they are. "
              "In an open world: what is loaded now. Takes seconds a model the first time; one undo step.");
    ImGui::EndDisabled();
    if (!m_made.empty()) ImGui::TextWrapped("%s", m_made.c_str());
}

namespace {

struct BreakingCard {
    int surface = 0; // what the picked thing is made of: 0 as its files say
    int ways = 0;    // 0: automatic
    std::string said;          // why it could not be made to break
    world::EntityId drawn = 0; // the thing last drawn (another: all this starts again)
    u64 generation = 0;        // its scene
};

struct Named {
    const char* surface;
    const char* name;
};
constexpr std::array<Named, 9> k_surfaces{{{"brick", "Brick"}, {"concrete", "Concrete"}, {"stone", "Stone"}, {"plaster", "Plaster"}, {"drywall", "Plasterboard"},
                                           {"wood", "Wood"}, {"metal", "Metal"}, {"glass", "Glass"}, {"dirt", "Earth"}}};
const char* surface_name(world::Surface surface) {
    const std::string_view said = world::to_string(surface);
    for (const Named& n : k_surfaces) {
        if (said == n.surface) return n.name;
    }
    return "Not said";
}

void draw_unbroken(ai::CommandRegistry& commands, const EditorState& state, const world::Entity& e, BreakingCard& card) {
    ImGui::TextWrapped("It does not break yet.");
    ImGui::BeginDisabled(playing(state));
    if (ImGui::BeginCombo("Made of", card.surface == 0 ? "Auto" : k_surfaces[static_cast<usize>(card.surface - 1)].name)) {
        if (ImGui::Selectable("Auto", card.surface == 0)) card.surface = 0;
        for (int i = 0; i < static_cast<int>(k_surfaces.size()); ++i) {
            if (ImGui::Selectable(k_surfaces[static_cast<usize>(i)].name, card.surface == i + 1)) card.surface = i + 1;
        }
        ImGui::EndCombo();
    }
    item_help("Made of", "How it breaks: brick into bricks, wood into splinters, glass into shards. Auto: by its material and its file's names.");
    const std::string ways = card.ways == 0 ? "Auto" : std::to_string(card.ways);
    if (ImGui::BeginCombo("Ways to break", ways.c_str())) {
        if (ImGui::Selectable("Auto", card.ways == 0)) card.ways = 0;
        for (int i = 1; i <= static_cast<int>(world::k_most_kit_cuts); ++i) {
            if (ImGui::Selectable(std::to_string(i).c_str(), card.ways == i)) card.ways = i;
        }
        ImGui::EndCombo();
    }
    item_help("Ways to break", "How many patterns it is cut in, so that copies side by side do not break alike. Auto: 4, fewer for a whole building.");
    const bool pressed = ImGui::Button("Make breakable");
    item_help("Make breakable", playing(state) ? "Stop playing first." : "Cuts it into the pieces it breaks into, where it stands, with its look. One undo step.");
    ImGui::EndDisabled();
    if (!pressed) return;
    Json args{{"ids", {e.id}}};
    if (card.surface > 0) args["surface"] = k_surfaces[static_cast<usize>(card.surface - 1)].surface;
    if (card.ways > 0) args["cut_ways"] = card.ways;
    const ai::CommandResult r = commands.execute("make_breakable", args, {}); // (`e` is another thing from here on)
    card.said.clear();
    if (!r.ok) {
        card.said = r.error;
        log_warning("editor", "make_breakable: " + r.error);
    } else if (r.value["made"].get<u64>() == 0) {
        const Json& skipped = r.value["skipped"];
        const std::string why = skipped.empty() ? std::string("could not be cut") : skipped.begin().key();
        const auto found = std::find_if(k_reasons.begin(), k_reasons.end(), [&why](const Reason& one) { return one.said == why; });
        card.said = found != k_reasons.end() ? std::string(found->one) : why;
        if (!r.value["problems"].empty()) card.said += " " + r.value["problems"][0].get<std::string>();
    }
}

void draw_kit(const EditorState& state, const world::Kit& kit, DetailsEdit& edit) {
    // What its pieces say of themselves (the uncut look among them left out).
    usize pieces = 0, own_strength = 0, glass = 0;
    std::optional<world::Surface> made_of;
    bool mixed = false;
    float glass_strength = 0.0f;
    for (usize i = 0; i < kit.pieces.size(); ++i) {
        const world::KitPiece& p = kit.pieces[i];
        if (p.whole) continue;
        ++pieces;
        own_strength += p.strength > 0.0f ? 1u : 0u;
        if (p.material.surface == world::Surface::glass) {
            ++glass;
            glass_strength = world::piece_strength(kit, i);
        }
        if (!made_of) made_of = p.material.surface;
        else mixed = mixed || *made_of != p.material.surface;
    }
    const usize ways = kit.other_cuts.size() + 1;
    // (A copy of each: a command changes the kit's.)
    const std::string name = kit.name;
    const bool breakable = kit.breakable, joins = kit.joins;
    const float strength = kit.strength, hold = kit.hold, effects = kit.break_effects, bend = kit.bend, burns = kit.burns;
    // Right after the control it comes from: a drag of it is one undo step.
    const auto set = [&](const char* field, Json value) { edit.run("set_kit_breakable", {{"name", name}, {"breakable", breakable}, {field, std::move(value)}}); };

    ImGui::BeginDisabled(playing(state)); // (its placements are made anew: a half broken one would be whole again)
    bool on = breakable;
    if (ImGui::Checkbox("Breaks", &on)) edit.run("set_kit_breakable", {{"name", name}, {"breakable", on}});
    item_help("Breaks", playing(state) ? "Stop playing first." : "Struck hard enough while playing, its pieces come loose, and what they held up falls.");
    ImGui::EndDisabled();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    std::string about = std::to_string(pieces) + (pieces == 1 ? " piece" : " pieces");
    if (made_of && *made_of != world::Surface::standard) about += std::string(", ") + surface_name(*made_of) + (mixed ? " and more" : "");
    if (breakable && ways > 1) about += ", breaks in one of " + std::to_string(ways) + " ways";
    ImGui::TextWrapped("%s. Shared by everything made from \"%s\".", about.c_str(), name.c_str());
    ImGui::PopStyleColor();
    if (!breakable) return;
    if (pieces > 0 && own_strength == pieces) {
        ImGui::TextDisabled("Strength: set in its file");
        item_help("Strength", "Each piece of it says in its file how hard a blow it takes.");
    } else {
        const AutoEdit<float> s = Cards::auto_float("Strength", world::k_default_kit_strength, strength > 0.0f ? std::optional<float>(strength) : std::nullopt, 1.0f,
                                                    world::k_max_kit_strength, "%.0f",
                                                    "The blow a piece takes before it comes loose: about the mass (kg) times the speed (m/s) of what strikes it. "
                                                    "A 100 kg rock at 15 m/s is 1500, a car at 50 km/h about 20000.",
                                                    std::max(1.0f, 0.01f * (strength > 0.0f ? strength : world::k_default_kit_strength)));
        if (s.changed) set("strength", s.value.value_or(0.0f));
        if (glass > 0) ImGui::TextDisabled("Its glass goes at %.0f", glass_strength);
    }
    const auto times = [&](const char* label, const char* field, float value, float most, const char* tip) {
        if (Cards::reset_dot(value != 1.0f, label)) set(field, 1.0f);
        float v = value;
        if (ImGui::DragFloat(label, &v, std::max(0.01f, 0.01f * value), 0.0f, most, "%.2f x", ImGuiSliderFlags_AlwaysClamp)) set(field, v);
        item_help(label, tip);
    };
    times("How well built", "hold", hold, world::k_max_kit_hold, "How much more the rest carries once pieces are gone. Under 1 shoddy, over 1 a fort, 0 it never gives by its own weight.");
    times("Torn pieces hang on", "bend", bend, world::k_max_kit_bend, "How well they hang by their steel or fibres. 0: all comes clean off.");
    times("Burns", "burns", burns, world::k_max_kit_burns, "How readily it takes light, where its material does. 0: never.");
    times("Dust and noise", "break_effects", effects, world::k_max_kit_break_effects, "How much dust, chips and sound it makes as it breaks. 0: none.");
    if (Cards::reset_dot(!joins, "One with its neighbours")) set("joins", true);
    bool one = joins;
    if (ImGui::Checkbox("One with its neighbours", &one)) set("joins", one);
    item_help("One with its neighbours", "Walls, floors and roofs snapped together carry each other and fall as one building. Off: each stands by itself.");
}

} // namespace

void add_breaking_card(ai::CommandRegistry& commands, EditorState& state) {
    auto card = std::make_shared<BreakingCard>();
    DetailsCardSpec spec;
    spec.title = "Breaking";
    spec.icon = icons::hammer;
    spec.about = "Whether it breaks, and how: its strength, how it hangs together, dust and fire.";
    spec.settings = {"Make breakable", "Made of", "Ways to break", "Breaks", "Strength", "How well built", "Torn pieces hang on", "Burns", "Dust and noise", "One with its neighbours"};
    spec.order = 500;
    spec.shows = [](const world::Entity& e) {
        if (e.shape == world::Shape::kit) return true;
        return (e.shape == world::Shape::mesh || e.shape == world::Shape::cube) && e.person == 0;
    };
    spec.draw = [&commands, &state, card](const world::Entity& e, DetailsEdit& edit) {
        if (card->drawn != e.id || card->generation != state.scene_generation) {
            *card = {};
            card->drawn = e.id;
            card->generation = state.scene_generation;
        }
        if (e.shape != world::Shape::kit) {
            if (!card->said.empty()) ImGui::TextWrapped("%s", card->said.c_str());
            draw_unbroken(commands, state, e, *card);
            return;
        }
        card->said.clear();
        if (const world::Kit* kit = state.scene.find_kit(e.kit)) draw_kit(state, *kit, edit);
        else ImGui::TextDisabled("Its kit is not here.");
    };
    (void)state.details_cards.add(std::move(spec));
}

} // namespace giant::editor
