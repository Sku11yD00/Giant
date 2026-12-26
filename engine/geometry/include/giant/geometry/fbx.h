// FBX import (binary or ASCII .fbx), through ufbx: how characters come from
// Reallusion Character Creator, Mixamo, Maya, 3ds Max and Blender.
//
// The file is read as the glTF import reads a .glb (gltf.h: one triangle
// mesh, one skin with its skeleton, clips, morph targets, materials), and
// gives the same ImportResult. It is turned to metres with +Y up whatever
// units and axes it was written in (Character Creator writes centimetres).
//
// Read: every mesh a node shows, its polygons cut into triangles, with
// normals (made where the file has none), the first uv set, and one part
// per material; skin clusters (all of the file's skinned meshes as one
// character on one skeleton: the four heaviest bones a vertex; every node
// above a bone is a joint too, so root motion is kept), blend shapes as
// morph targets (named by their shape, merged by name over the meshes, so
// one weight moves a face, its lashes and its teeth; their normals are made
// from the moved surface, as files' own are not to be trusted), and each
// animation stack as a clip of the joints and blend shape weights it moves,
// sampled 30 times a second.
// As for glTF, a character keeps k_max_morph_targets morph targets (2048,
// after merging by name): shapes past them are skipped, warned of, and so
// are their weights' curves.
//
// Materials: the colour, roughness and metalness the file gives, and its
// colour and normal maps where they are image files in the FBX's folder
// (its "relative filename", else a file of that name beside it or in
// "textures" or "<file>.fbm"); a material with an opacity map or opacity
// under 1 is read as blended (cut out by its colour map's alpha, or by an
// opacity map that is a file of its own: ImportedMaterial::opacity_image).
// A physically based material's roughness and metalness maps, an image
// each in FBX, are handed on as they are (roughness_image, metallic_image);
// a Phong material's shininess map is not read, warned of. Images inside
// the file are not read, warned of. Cameras and lights are not read
// (docs/architecture.md "FBX files").
#pragma once

#include "giant/geometry/gltf.h"

namespace giant::geometry {

// The budget of a file's blend shapes: the vertices its shapes move, and
// the values the glTF read of them visits (about three a vertex of each
// part a shape touches), each at most this many (more: refused); grown
// with k_max_morph_targets (4x since 512).
inline constexpr u64 k_max_fbx_morph_values = 32 * k_max_import_vertices;

// Reads an .fbx file (at most k_max_import_file_bytes).
ImportResult import_fbx_file(const std::filesystem::path& path);

// Reads an .fbx for its animations (to add them to a character imported
// from another file): as import_fbx_file, but a file with no skinned mesh
// (Character Creator's "Motion" export: a skeleton and its clips) gives its
// bones as the skeleton (`skinned`, its mesh empty; `mesh` empty too) and
// the clips that move them (as gltf.h's import_gltf_animations).
ImportResult import_fbx_animations(const std::filesystem::path& path);

// Reads an .fbx from memory: images it names are listed, none looked for.
ImportResult import_fbx_memory(std::span<const u8> data);

// The image files an .fbx names that are there in its folder (as the import
// finds a material's maps; every texture of the file, used or not): paths
// from the folder, UTF-8 with '/'. For what packs a game's files. False if
// the file cannot be read.
bool fbx_image_names(const std::filesystem::path& path, std::vector<std::string>& names);

// The bytes of texture file `index` kept inside an .fbx (an imported map's
// ImportedImage::embedded), reading the file again without its meshes and
// animation. False with why if it has none of that index.
bool read_fbx_image(const std::filesystem::path& path, u32 index, std::vector<u8>& out, std::string& error);

// True for a path ending ".fbx" (any case).
bool is_fbx_path(const std::filesystem::path& path);

} // namespace giant::geometry
