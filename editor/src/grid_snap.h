// Placing things exactly: the world grid and pieces that click together.
// Modular walls, floors and roofs line up when every piece lands on one
// shared grid (not steps from where a drag began), and when a piece brought
// near another clicks flush with its faces. Plain functions on world boxes:
// the move handles, asset drops and the snap_to_grid command share them.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

// A box along the world's axes, in metres.
struct WorldBox {
    DVec3 lo;
    DVec3 hi;
};

// Which point of a thing lands on the grid (set_viewport_tool's grid_anchor).
// pivot: its own origin. corner: its box's low corner (a piece whose origin
// is its middle still lines up edge to edge). automatic: per axis, the
// origin where it lies on a face of the box (the usual modular piece, made
// with its origin on a corner or an edge), else the box's low face.
enum class GridAnchor : u8 { automatic, pivot, corner };
const char* to_string(GridAnchor anchor);
std::optional<GridAnchor> grid_anchor_from_string(const char* name);

// v to the nearest whole number of steps (step <= 0: v).
double to_step(double v, double step);

// A step kept as a float (the tool's), as the decimal it was typed as (0.1f is
// 0.10000000149: a grid of it would drift 1.5 mm off round numbers 100 km out).
double grid_step(float step);

// The axes a drag moved a thing along, from where it was when the drag began:
// those it moved by more than `tolerance` metres (a tenth of a millimetre;
// what the handles' float maths leaves on the others is far less).
std::array<bool, 3> moved_axes(const DVec3& from, const DVec3& to, double tolerance = 1e-4);

// How far to move a thing (origin `pivot`, box `box` or none) so that its
// anchor lands on the grid of `step` metres, on the axes `axes` says (the
// others 0). Lines of the grid go through the world's origin.
DVec3 grid_offset(const DVec3& pivot, const std::optional<WorldBox>& box, double step, GridAnchor anchor,
                  std::array<bool, 3> axes = {true, true, true});

// Clicking a moved box flush with the boxes near it: on each axis `axes`
// allows, the smallest move (at most `reach` metres) that puts one of its
// faces on a face of a box that is within `reach` of it on every axis (so
// a wall brought beside another meets it, and its ends line up with the
// other's). `snapped` says on which axes it found one; others move 0.
struct PieceSnap {
    DVec3 offset;
    std::array<bool, 3> snapped{};
};
PieceSnap snap_to_pieces(const WorldBox& moving, std::span<const WorldBox> others, double reach,
                         std::array<bool, 3> axes = {true, true, true});

// The boxes a moved thing may click flush with, kept in cells of `cell`
// metres so that one only meets those near it (a city of pieces is not
// walked a frame). `around` and `radius`: where they were gathered from
// (covers says whether a box is still well inside that).
class SnapNeighbours {
public:
    explicit SnapNeighbours(double cell = 8.0) : m_cell(cell) {}
    void add(const WorldBox& b);
    // The boxes within `reach` of b, each once, into `out` (emptied first).
    void near(const WorldBox& b, double reach, std::vector<WorldBox>& out) const;
    usize size() const { return m_boxes.size(); }
    // Whether a box still lies well inside where they were gathered (half the radius to spare).
    bool covers(const WorldBox& b) const;
    WorldBox around{};
    double radius = 0.0;

private:
    std::array<i64, 3> cell_of(const DVec3& p) const;
    static u64 key(i64 x, i64 y, i64 z);
    double m_cell;
    std::vector<WorldBox> m_boxes;
    std::unordered_map<u64, std::vector<u32>> m_cells;
    std::vector<u32> m_big;           // boxes over too many cells: always tried
    mutable std::vector<u32> m_seen;  // (each box once a query: its query's number)
    mutable u32 m_query = 0;
};

// A box moved by `by`.
inline WorldBox moved(const WorldBox& b, const DVec3& by) { return {b.lo + by, b.hi + by}; }

// The world box of a box `lo` to `hi` in a thing's own space, placed by its
// position, turn and size (a turned box: the box round it).
WorldBox world_box(const DVec3& position, const Quat& rotation, const Vec3& scale, const Vec3& lo, const Vec3& hi);

} // namespace giant::editor
