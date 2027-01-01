// Models: meshes made and edited in the editor (the blockout tool's modeling mode, like Unreal's
// modeling tools): points, and faces of three or more of them, each face with its own colour. Kept
// with the scene or world by name (saved as text); an entity draws one as the mesh
// "@model/<name>/<version>" (editor/src/model_mesh.h makes its triangles). Points are in metres, in
// the entity's own space; a face's corners run counter-clockwise seen from outside.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <string>
#include <vector>

namespace giant::world {

inline constexpr usize k_max_models = 16384;
inline constexpr usize k_max_model_points = 262144; // in one model
inline constexpr usize k_max_model_faces = 262144;
inline constexpr usize k_max_face_corners = 1024;
inline constexpr usize k_max_model_colours = 32;   // an entity's parts (k_max_entity_parts)
inline constexpr float k_most_model_extent = 100000.0f; // metres from its origin

struct ModelFace {
    std::vector<u32> corners; // points, counter-clockwise seen from outside; three or more, each once
    u8 colour = 0;            // in Model::colours
    bool operator==(const ModelFace&) const = default;
};

struct Model {
    std::string name;
    std::vector<Vec3> points;
    std::vector<ModelFace> faces;
    std::vector<Vec3> colours{Vec3{0.5f, 0.5f, 0.5f}}; // linear, 0 to 1; at least one
    bool operator==(const Model&) const = default;
};

// Why it cannot be kept ("" when it can): no name, too many, a point off (not finite or too far),
// a face with fewer than three corners, one used twice, one not a point, or a colour not there.
std::string model_problem(const Model& model);

} // namespace giant::world
