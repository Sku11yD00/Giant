// Water put down and moved by hand: a new lake or river takes its level from the ground and digs its bed into it, and
// both follow a point dragged (place_water, edit_water_points). A body with a Water::bed_depth keeps its bed whatever
// is changed about it (set_water, remove_water): the ground it lay in comes back as it was and it is dug anew, so moving
// water leaves no trail of old beds. The ground under the beds is known for as long as the scene is open (not saved:
// after loading, the ground as it lies is what comes back).
#pragma once

#include "giant/ai/json.h"
#include "giant/world/scene.h"

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::ai {
class CommandContext;
class CommandRegistry;
}

namespace giant::editor {

struct EditorState;

// One command's change to a body of water and the ground its bed is in, as one undo step (a drag's runs joined):
//
//   shaping.begin(context, name);    // a drag's: the scene as it was before the drag
//   shaping.uncover();               // when levels are to be read off the ground as it is without the old bed
//   if (error = shaping.finish(context, w)) ... // changed (or added, or none: removed), its bed dug, recorded
//
// Only for the main thread; between begin and finish nothing else may touch the scene.
class WaterShaping {
public:
    explicit WaterShaping(EditorState& state) : m_state(state) {}
    // Work is on the body called `name` (one not there yet: it is added).
    void begin(ai::CommandContext& context, const std::string& name);
    void uncover();
    // Makes the body `now` (none: takes it away). An error leaves the scene as it was before begin.
    std::optional<std::string> finish(ai::CommandContext& context, std::optional<world::Water> now);
    // How many tiles the last finish changed.
    usize tiles_changed() const { return m_tiles_changed; }

    // Whether its bed is no more ground than is dug at once.
    bool can_dig(const world::Water& water) const;

private:
    struct Tile {
        world::Terrain::Heights heights;
        u64 version = 0;
    };
    using Tiles = std::map<std::pair<i32, i32>, Tile>; // by z, x
    // The ground where beds were dug: as it was, and as digging left it. A height that differs from that now was
    // changed since: by hand (sculpted: it is the ground), or by the ground recipe, which adds its own difference.
    struct Dug {
        world::Terrain::Heights ground, left;
        std::shared_ptr<const world::GroundRecipe> recipe; // the scene's then
    };
    using Under = std::map<std::pair<i32, i32>, std::shared_ptr<const Dug>>;
    struct Step {
        u64 group = 0;
        std::string name;     // the body's now (a drag may rename it)
        std::string old_name; // and before the step
        bool undone = false; // (never joined then: the scene is not as it left it)
        Tiles before, after; // of the tiles it changed
        std::vector<world::Water> waters_before, waters_after;
        Under under_before, under_after;
    };

    Tiles tiles_of(const Tiles& of) const;
    void put_back(const Tiles& tiles);
    world::Terrain::Heights ground_under(std::pair<i32, i32> cell, const world::Terrain::Heights& now) const;
    void keep(std::span<const world::CellCoord> cells);
    std::optional<std::string> cannot_dig(const world::Water& water) const;
    std::vector<const world::Water*> beds_touched(const std::string& name) const;
    void let_go(const world::Water& was);
    void remember(std::pair<i32, i32> cell, world::Terrain::Heights ground, const world::Terrain::Heights& left);
    std::string give_up(std::string why);
    Under& under();

    EditorState& m_state;
    std::map<u64, Under> m_unders; // by scene generation (a scene comes back when opening another is undone)
    std::shared_ptr<const world::GroundRecipe> m_recipe; // the scene's now
    std::shared_ptr<Step> m_step;
    // From begin to finish:
    std::string m_name;
    bool m_joins = false;
    bool m_uncovered = false;
    Tiles m_left;  // a run that joins: the ground as the last one left it
    std::vector<world::Water> m_waters_left;
    Under m_under_left;
    Tiles m_base;  // the ground as it was before the step, wherever this run may change it
    std::map<std::pair<i32, i32>, world::Terrain::Heights> m_ground; // and without any bed
    usize m_tiles_changed = 0;
};

// About how deep the bed of a river or a lake this wide is, when nobody says (metres).
float usual_bed_depth(const world::Water& water);
// A river's width on the whole: its mean from end to end.
float river_width(const world::Water& water);

// A look water can be given by name: + Add's ready entries, the preset list on its Details card.
struct WaterPreset {
    const char* name;  // in commands ("mountain_lake")
    const char* title; // "Mountain lake"
    const char* about;
    world::WaterKind kind; // what it is put down as (its look fits any)
    Vec3 color;
    Vec3 absorption;
    float turbidity;
    float waves;
    float flow;  // a river's (metres a second)
    float size;  // a lake's width, a river's length (metres)
    float width; // a river's (metres)
    float depth; // of its bed (metres; the sea has none)
    float fall = 0.0f; // a river's: the most it falls a metre where it is put down (0: as the ground does)
    float lilies = 0.0f; // a lake's lily pads
    float tide = 0.0f;   // a sea's
};
std::span<const WaterPreset> water_presets();
const WaterPreset* water_preset(std::string_view name);
// A river's path with its bends rounded, as edit_water_points' `round` leaves it: the same number of points where
// no corner is left to cut (water_place.cpp `rounded`).
std::vector<world::RiverPoint> rounded_river(const std::vector<world::RiverPoint>& path);
// The same for a lake's shore (its corners), and whether any is left that shows.
bool shore_rounds(const std::vector<world::WaterPoint>& shore);
std::vector<world::WaterPoint> rounded_shore(const std::vector<world::WaterPoint>& shore);
// The preset whose look this is (its colour, clearness and waves), or null.
const WaterPreset* water_preset_of(const world::Water& water);
// Its look as set_water takes it (color, absorption, turbidity, waves; a river's flow, a lake's lilies).
ai::Json water_look_args(const WaterPreset& preset, world::WaterKind kind);

// place_water, edit_water_points (register_water_commands registers them with its own).
void register_water_place_commands(ai::CommandRegistry& registry, EditorState& state, const std::shared_ptr<WaterShaping>& shaping);

} // namespace giant::editor
