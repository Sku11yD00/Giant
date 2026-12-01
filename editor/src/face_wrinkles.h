// A face's expression wrinkles: which sets of wrinkle maps show where as
// its shapes (morph targets) move it. The renderer blends up to three
// sets of whole-face maps by a coarse grid of weights over the uvs
// (render::SkinWrinkles); this is what fills that grid from a pose.
//
// A rule is one crease family ("the left brow raised"): the set its
// creases are painted in, the shapes that bring it on, and its region,
// where on the face it shows. Reallusion's own region masks are not in a
// Character Creator export, so regions are made here from the mesh: skin
// creases where it is squeezed or stretched, so a rule's region is where
// its shapes change the lengths of the face's edges (the strain), put on
// the grid over the uvs. docs/architecture.md "Expression wrinkles".
#pragma once

#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"

#include <span>
#include <string>
#include <vector>

namespace giant::editor {

struct FaceWrinkles {
    static constexpr u32 k_grid = render::k_wrinkle_grid;
    static constexpr usize k_max_rules = 96;
    std::string part; // the material (part) of the mesh they are on
    // Image files (as MaterialMaps' paths; "" for none), a set each.
    std::string normal[render::k_wrinkle_sets];
    std::string roughness[render::k_wrinkle_sets];
    std::string base_color[render::k_wrinkle_sets];
    bool normal_green_down = false;
    struct Rule {
        std::string name;
        u8 set = 0;                 // 0 to 2
        float weight = 1.0f;        // 0 to 1: how strongly it shows at most
        std::vector<u32> shapes;    // the mesh's morph targets that bring it on (the strongest counts)
        std::vector<u8> region;     // k_grid * k_grid, row by row from v = 0: 255 where it shows most
        // The texels of `region` that are not 0 lie in columns box[0] to box[2] and rows
        // box[1] to box[3] (fit_box; the whole grid until then): all a pose's grid reads.
        u8 box[4] = {0, 0, static_cast<u8>(k_grid - 1), static_cast<u8>(k_grid - 1)};
    };
    std::vector<Rule> rules;
};

// Where the shapes `shapes` (of `mesh.morphs`) strain the triangles of
// `mesh` whose entry in `triangle_parts` is `part`: on the grid over
// their uvs, most where an edge changes length most (255 over a patch of
// it; a thin line of strain less, being smoothed a texel), 0 where none
// does. The grid knows nothing of uv islands: a region at an island's rim
// reaches a texel onto its neighbour. All 0 when the shapes move nothing of the part.
std::vector<u8> strain_region(const geometry::SkinnedTriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part,
                              std::span<const u32> shapes);

// `rule.box` drawn in round what its region holds (an empty region: one texel).
void fit_box(FaceWrinkles::Rule& rule);

// The grid for a pose: `weights` the mesh's morph weights now (one per
// target; fewer: the rest 0). Each rule shows by its strongest shape's
// weight (0 to 1) times its own; a set's weight in a texel is the sum of
// its rules' there, 255 at most. `shown` is each rule's value this call
// (sized to the rules): the grid is only written, and true returned, when
// they differ from what `shown` held (so a face holding still costs a
// compare). `scale` (0 to 1) fades every rule (a face going small on
// screen). Rules past k_max_rules show nothing.
bool wrinkle_grid(const FaceWrinkles& face, std::span<const float> weights, std::vector<float>& shown,
                  std::vector<u32>& grid, float scale = 1.0f);

} // namespace giant::editor
