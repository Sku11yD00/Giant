// A living building's roof that is not flat-sided: one map of heights over the whole roof (its sag, and what was sculpted),
// which everything on it goes by alike: its slabs, tiles, ridge, boards and gutters, the gables under it and the tops of the
// walls. So nothing comes apart, whatever the map is: two things that touch are moved by the same height where they touch.
// The map lies over the roof from end to end and eave to eave whatever its size, so it is kept as the building is reshaped.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/building.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::editor {

// Where a planned gable or hip roof lies, in the frame it was planned in.
struct RoofFrame {
    DVec3 corner{};         // of the outline (the walls' middle): along `u` runs the ridge, across it `v`
    DVec3 u{1.0, 0.0, 0.0}, v{0.0, 0.0, 1.0};
    double length = 0.0, span = 0.0;
    double ends = 0.0;      // how far it reaches past the outline at its ends, level
    double eaves = 0.0;     // and at its eaves
    double top = 0.0;       // the walls' top
    double lift = 0.0;      // how far its slabs' top is over that on the outline
    double climb = 0.0;     // the slope: metres up a metre
    double storey = 0.0;    // a storey's height
    bool hip = false;
    bool there() const { return length > 0.0 && span > 0.0; }
};

class RoofField {
public:
    RoofField() = default;
    // `shape`: world::k_roof_shape_points heights in millimetres, or none.
    RoofField(const RoofFrame& frame, float sag, std::span<const i16> shape);
    bool flat() const { return m_flat; }
    const RoofFrame& frame() const { return m_frame; }
    // How far the roof's surface is moved over a point (its height is not looked at), metres up.
    double roof(const DVec3& p) const;
    // How far a piece of the roof is moved at a point of it: as the surface straight out from it is, so that what lies on one
    // another (slab, tiles, caps) moves as one.
    double covering(const DVec3& p) const;
    // How far a point of a wall or gable under it is: nothing up to the top of the walls' last part, as the roof where that is.
    double wall(const DVec3& p) const;
    // The roof's top before it is moved, over a point (in the planned frame).
    double surface(const DVec3& p) const;
    // A point's place on the map: 0 to 1 along the ridge, and from one eave to the other.
    void place(const DVec3& p, double& along, double& across) const;
    // The roof's top as it is now at a place on the map, and where a line from `from` along `dir` first meets it.
    DVec3 at(double along, double across) const;
    std::optional<DVec3> hit(const DVec3& from, const DVec3& dir) const;

private:
    double over_top(const DVec3& p, double& uu, double& vv) const;
    RoofFrame m_frame;
    double m_sag = 0.0;
    std::vector<float> m_shape; // metres; empty: none
    bool m_flat = true;
};

// The kit as it stands at `at`, turned by `turn`, made to follow `field`: what is drawn while it is whole bent, the pieces
// it breaks into moved (and on a roof tipped) each as it is. None: nothing of it is moved. `wall`: a wall or a gable.
// `box_of`: a mesh's box in its own space (false: not known: the piece is moved whole).
std::optional<world::Kit> bend_kit(const world::Kit& kit, const DVec3& at, const Quat& turn, const RoofField& field, bool wall,
                                   const std::function<bool(const std::string& mesh, Vec3& lo, Vec3& hi)>& box_of);
// Whether a kit's name is one bend_kit, the tiles' laying or a floor's sawing gave it; `base`, if given, gets the kit's it was made of.
bool made_for_a_roof(const std::string& kit, std::string* base = nullptr);
// Whether it is a tile's triangle sawn for a slanting wall (KitMaker::sawn_kit_for).
bool sawn_kit(const std::string& kit);
// "<name><mark><twelve hexadecimal digits of `of`>", the name cut short where it must be.
// Whether a kit in the scene is what one made anew of that name would be, but for how its pieces were summed into place: what
// it is made of, its strength and its other settings. (Its source changed since: another name is needed.)
bool made_alike(const world::Kit& there, world::Kit like);
std::string numbered_by(const std::string& name, const char* mark, std::string_view of);

// What a brush does to a map: a dab of `by` metres at `along`, `across` with `radius` metres, over a roof of this frame.
enum class RoofBrush : u8 { raise, smooth };
std::vector<i16> brushed(const RoofFrame& frame, std::span<const i16> shape, RoofBrush brush, double along, double across, double radius, double by);

} // namespace giant::editor
