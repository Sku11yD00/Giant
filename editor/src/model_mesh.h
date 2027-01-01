// Models (world::Model) in the editor: their triangles as a mesh, and the edits of the blockout tool's modeling
// mode, as Unreal's modeling tools (PolyEdit) and Blender's edit mode have them: move points, extrude, inset,
// bevel, loop cut, cut a face between two corners, delete, weld, bridge, flip, duplicate, mirror and a colour
// on each face. Each edit is a plain function of the model (the commands in model_commands.cpp keep them
// undoable); each keeps the model whole: faces stay counter-clockwise from outside, and edges shared by two
// faces stay shared.
//
// An entity draws a model as the mesh "@model/<name>/<version>": the version is a hash of the model, so an
// edit is a new name and the mesh library never draws an old one. A model's triangles are flat-shaded (each
// face its own normal, as a blockout should read), with uvs in metres of its own space, so the grid picture
// tiles the same on every face however it is stretched or cut. Each colour is one part of the mesh
// (model_part_name), which the entity's parts colour.
#pragma once

#include "giant/core/math.h"
#include "giant/geometry/gltf.h"
#include "giant/world/model.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

inline constexpr std::string_view k_model_prefix = "@model/";

using ModelEdge = std::array<u32, 2>; // two points a face has one after the other (either way round)

// "@model/<name>/<version>" (the version: 16 hex digits of a hash of its points, faces and colours).
std::string model_path(const world::Model& model);
bool is_model_path(std::string_view path);
// The model's name in such a path (none: not one).
std::optional<std::string> model_name_of_path(std::string_view path);
// The part a colour's faces are drawn as ("Colour 1" for colours[0]).
std::string model_part_name(usize colour);

// Its triangles: each face cut into triangles (ear clipping, concave faces too), flat normals, uvs in metres,
// one material a colour in use (by model_part_name, the colour as its base colour). Faces of no area are left
// out. `face_of`, if given, gets each triangle's face.
geometry::ImportResult model_import(const world::Model& model, std::vector<u32>* face_of = nullptr);

// A model of a mesh's triangles, all of `colour`: points at the same place joined (its corners' normals and
// uvs split them in the mesh), and neighbouring triangles in one plane joined into faces while the faces stay
// convex (a box's 12 triangles are its 6 faces). `own_corners`: the mesh gives each of its faces corners of
// its own (blocks do), so the faces are those it was made with: whole where they are not convex (the side of
// stairs), and still cut where a cut goes on from face to face (round a doorway), which a loop cut needs.
world::Model model_from_mesh(std::string name, const geometry::TriangleMesh& mesh, const Vec3& colour, bool own_corners = false);

// What a face is: its normal (Newell's: the way its corners turn, any size), the middle of its corners, its area.
Vec3 face_normal(const world::Model& model, const world::ModelFace& face);
Vec3 face_centre(const world::Model& model, const world::ModelFace& face);
float face_area(const world::Model& model, const world::ModelFace& face);
// Every edge once (the lower point first), in the order faces have them.
std::vector<ModelEdge> model_edges(const world::Model& model);
// The points of faces, edges and points (each once, in order).
std::vector<u32> points_of(const world::Model& model, std::span<const u32> faces, std::span<const ModelEdge> edges, std::span<const u32> points);
// The edges a loop cut across this edge would cut (the ring across quads, both ways; the first is this).
std::vector<ModelEdge> edge_ring(const world::Model& model, const ModelEdge& edge);
// The edges of a loop along this edge (Alt-click: from point to point through corners where four faces
// meet, as Blender and Unreal pick an edge loop).
std::vector<ModelEdge> edge_loop(const world::Model& model, const ModelEdge& edge);

// The edits. Each returns "" when done, else why not (the model then unchanged). Faces, edges and points
// named are checked; a point no face uses after an edit is dropped (later points' numbers move down).
// `faces_out` (if given) gets the faces the edit leaves picked (an extrude's caps, an inset's middles).

// Points moved: each p to `to(p)` (a move, turn and scale about a centre are all such).
std::string move_points(world::Model& model, std::span<const u32> points, const Vec3& offset);
std::string transform_points(world::Model& model, std::span<const u32> points, const Vec3& centre, const Quat& turn, const Vec3& scale,
                             const Vec3& offset);
// The faces pulled out `by` metres (in: less than 0) along their shared normal, as one region: its border
// gets walls, faces inside it move with it.
std::string extrude_faces(world::Model& model, std::span<const u32> faces, float by, std::vector<u32>* faces_out = nullptr);
// Each face gets a smaller copy of itself `by` metres in from its edges, the ring round it quads.
std::string inset_faces(world::Model& model, std::span<const u32> faces, float by, std::vector<u32>* faces_out = nullptr);
// Each face's edges chamfered: inset `by`, and the middle pushed out `by` (a bevelled top, as Unreal's face bevel).
std::string bevel_faces(world::Model& model, std::span<const u32> faces, float by, std::vector<u32>* faces_out = nullptr);
// Cuts round the ring of quads across `edge`, `at` (0 to 1) of the way along it from its first point; where
// the ring meets a face that is no quad the cut ends there (that face gets a corner more). `cuts` > 1: that
// many cuts evenly (`at` unused).
std::string loop_cut(world::Model& model, const ModelEdge& edge, float at, u32 cuts = 1);
// A face cut in two between two of its corners that are not neighbours.
std::string cut_face(world::Model& model, u32 face, u32 a, u32 b);
// A face cut in two by a line from `from` to `to`, two points on its edges (each edge (a, b) and how far
// along it, 0 to 1): the knife. New points on those edges are shared with the faces across them.
std::string knife_face(world::Model& model, u32 face, const ModelEdge& edge_a, float at_a, const ModelEdge& edge_b, float at_b);
std::string delete_faces(world::Model& model, std::span<const u32> faces);
std::string flip_faces(world::Model& model, std::span<const u32> faces);
// The points joined into one at their middle (a face left with fewer than three corners goes).
std::string weld_points(world::Model& model, std::span<const u32> points);
// Points closer than `distance` joined (all of them when `points` is empty).
std::string weld_close(world::Model& model, float distance, std::span<const u32> points = {});
// Two faces with as many corners taken out, and a tube of quads joining their edges.
std::string bridge_faces(world::Model& model, u32 a, u32 b);
// A copy of the faces `offset` away (their own points).
std::string duplicate_faces(world::Model& model, std::span<const u32> faces, const Vec3& offset, std::vector<u32>* faces_out = nullptr);
// The whole model mirrored across its own plane through its origin on `axis` (0 x, 1 y, 2 z) and joined to
// itself there (what lay on the plane is welded, faces left inside go).
std::string mirror_model(world::Model& model, usize axis);
// The faces take `colour` (a colour the model has, or a new one while there are fewer than k_max_model_colours;
// colours no face uses are let go).
std::string colour_faces(world::Model& model, std::span<const u32> faces, const Vec3& colour);
// Every face one colour.
void colour_all(world::Model& model, const Vec3& colour);

// Where a ray (in the model's own space) first meets a face: the face, how far, where.
struct ModelHit {
    u32 face = 0;
    float distance = 0.0f;
    Vec3 point{};
};
std::optional<ModelHit> pick_face(const world::Model& model, const Vec3& from, const Vec3& dir);

} // namespace giant::editor
