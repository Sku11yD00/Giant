// The glTF import from bytes in memory, for importers of other formats that
// hand it a .glb they made (src/fbx.cpp): as import_gltf_file reads a file.
#pragma once

#include "giant/geometry/gltf.h"

namespace giant::geometry {

// `path_utf8`: the file the bytes stand for (images and buffers they name
// are beside it; only with `allow_files`). `morph_values`: morph target
// values read at most (import_gltf_file: k_max_import_vertices).
// `animations_only`: as import_gltf_animations.
ImportResult import_gltf_bytes(std::span<const u8> bytes, const std::string& path_utf8, bool allow_files,
                               u64 morph_values, bool animations_only = false);

} // namespace giant::geometry
