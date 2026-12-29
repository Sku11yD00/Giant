// How a file is strewn over the ground unless told otherwise (scatter_asset), worked out from what it is.
#pragma once

#include "mesh_library.h"

#include "giant/world/scene.h"

#include <span>

namespace giant::editor {

// `meshes`: the file's, one for each of its materials (null: skipped). `item`, its shape and mesh or kit set and its
// file's look taken, gets its tree (a trunk an axe can cut), wind (leaves), lean (stones) and scales; `layer` (a new
// one's; null: only the item) its spacing, steepest ground and draw distance, by the file's size.
void scatter_by_kind(std::span<const MeshLibrary::Mesh* const> meshes, world::ScatterItem& item, world::ScatterLayer* layer);

} // namespace giant::editor
