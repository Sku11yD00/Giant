// Living buildings (giant/world/building.h): a building that keeps the outline, the storeys and the look it was made
// from. add_building makes one; set_building changes its shape, its look or its place and makes it again where it
// stands, only what changed being changed (a piece keeps its entity while its place is there); copy_building_look,
// duplicate_building, delete_building and release_building do the rest. Which variant stands where comes from the
// building's seed and each place's number, so a building moved or stretched keeps its own, and two of one look differ.
// A piece changed by hand (swapped for a window, moved, deleted) stays so while its place is there.
#pragma once

#include "editor_commands.h"
#include "roof_shape.h"

#include "giant/world/building.h"

#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

const world::Building* find_building(const world::Scene& scene, u64 id);
// The living building an entity is a piece of (null: none, or one no longer there).
const world::Building* building_of(const world::Scene& scene, const world::Entity& e);
// The picked piece's building, when its piece stands for the whole of it (EditorState::building_part).
const world::Building* picked_building(const EditorState& state);

// A building's storey height and module (its set's; the grey box's own sizes when the set is gone).
world::BuildingSet module_of(const world::Scene& scene, const world::Building& b);
// Its outline where it stands, at its foot.
std::vector<DVec3> building_outline(const world::Building& b);
// The way side `side` (from its point to the next) faces, out of the building.
DVec3 building_side_out(const world::Building& b, usize side);
// Its points with a side moved `by` metres out (in under 0), the sides beside it made longer or shorter in their own
// lines. None when the outline would cross itself or a side would turn round or vanish.
std::optional<std::vector<world::BuildingPoint>> push_building_side(const world::Building& b, usize side, double by);
// Where its gable or hip roof lies, in its own frame (none: it has none).
std::optional<RoofFrame> roof_frame_of(EditorState& state, const world::Building& b);
// That roof as it is sculpted, in the world: what a brush in the viewport works on (ui/roof_brush.cpp).
class LivingRoof {
public:
    LivingRoof() = default;
    LivingRoof(EditorState& state, const world::Building& b);
    bool there() const { return m_frame.there(); }
    // As `b` has it now: its sag and what was sculpted (its outline and the rest as when it was made).
    void follow(const world::Building& b) { m_field = RoofField(m_frame, b.look.sag, b.roof_shape); }
    const RoofFrame& frame() const { return m_frame; }
    double wide() const { return m_frame.length + 2.0 * m_frame.ends; }
    double deep() const { return m_frame.span + 2.0 * m_frame.eaves; }
    DVec3 at(double along, double across) const;
    // Where a line of sight meets it, as a place on the map.
    bool hit(const DVec3& from, const Vec3& dir, double& along, double& across) const;

private:
    RoofFrame m_frame;
    RoofField m_field;
    DVec3 m_position{};
    double m_cos = 1.0, m_sin = 0.0;
};
// What is wrong with an outline (empty: nothing): a side under 10 cm, sides that cross.
std::string outline_problem(const std::vector<world::BuildingPoint>& points);

// Whether a change of the building named so waits for its set's files (build_when_ready).
bool building_waits(const EditorState& state, const std::string& name);

// The seed New variation takes after `seed`.
inline u32 other_building_seed(u32 seed) { return static_cast<u32>((static_cast<u64>(seed) * 1103515245u + 12345u) % 1000000000u); }

// Called by whatever takes entities away for good (delete_entities, create_kit, import_blockout) before they go: their buildings remember the places left empty, and one with no piece
// left goes too. Returns the scene's buildings as they were when any changed.
std::optional<std::vector<world::Building>> forget_building_pieces(world::Scene& scene, const std::vector<world::EntityId>& going);
// The same, with its undo recorded.
void forget_building_pieces(EditorState& state, ai::CommandContext& context, const std::vector<world::EntityId>& going);

} // namespace giant::editor
