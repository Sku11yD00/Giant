// Trees made from rules as the mesh library's meshes: "@tree/<kind>/<seed>/<wood|leaves>"
// (MeshLibrary::k_tree_prefix), with their own looks.
#include "../src/material_maps.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include <string>

using namespace giant;
using namespace giant::editor;

GIANT_TEST("tree meshes: a tree's name gives its wood or its leaves, with the look of each") {
    MeshLibrary meshes{nullptr};
    const MeshLibrary::Loaded wood = meshes.load("@tree/broadleaf/3/wood");
    GIANT_CHECK(wood.mesh != nullptr && wood.error.empty());
    const MeshLibrary::Loaded leaves = meshes.load("@tree/broadleaf/3/leaves");
    GIANT_CHECK(leaves.mesh != nullptr && leaves.error.empty());
    if (wood.mesh == nullptr || leaves.mesh == nullptr) {
        return;
    }
    // (The name is kept as given: no file path made of it.)
    GIANT_CHECK(wood.mesh->path == "@tree/broadleaf/3/wood" && leaves.mesh->path == "@tree/broadleaf/3/leaves");
    GIANT_CHECK(MeshLibrary::normalize("@tree/broadleaf/3/wood") == "@tree/broadleaf/3/wood");
    // A real tree's worth of triangles, in levels down to a few for far away.
    GIANT_CHECK(wood.mesh->triangles > 5000 && leaves.mesh->triangles > 50000);
    GIANT_CHECK(wood.mesh->levels > 1 && leaves.mesh->levels > 1);
    GIANT_CHECK(leaves.mesh->coarsest_triangles * 20 < leaves.mesh->triangles);
    GIANT_CHECK(wood.mesh->has_uvs && leaves.mesh->has_uvs);
    // Bark: one-sided, rough, brown. Leaves: two-sided, lit as a crown, the sun through them, fluttering.
    GIANT_CHECK(wood.mesh->material.has_value() && leaves.mesh->material.has_value());
    if (wood.mesh->material && leaves.mesh->material) {
        const world::Material& bark = *wood.mesh->material;
        const world::Material& leaf = *leaves.mesh->material;
        GIANT_CHECK(!bark.two_sided && bark.canopy == 0.0f && bark.base_color.x > bark.base_color.z);
        // (The twigs tremble a little with the leaves: by that the voxel world takes them for part of the crown.)
        GIANT_CHECK(bark.flutter > 0.0f && bark.flutter < 0.1f * leaf.flutter);
        GIANT_CHECK(leaf.two_sided && leaf.canopy > 0.0f && leaf.translucency > 0.0f && leaf.flutter > 0.0f);
        GIANT_CHECK(leaf.base_color.y > leaf.base_color.x && leaf.base_color.y > leaf.base_color.z);
    }
    // What places the mesh (an entity, a kit's piece, a scatter item) takes the whole of that look,
    // not only the colour a file would say: leaves drawn one-sided and opaque were dark from below
    // and no leaves to the voxel world. What the caller gives stays.
    for (const bool whole : {false, true}) {
        world::Material placed;
        take_file_look(*leaves.mesh, placed, ai::Json::object(), whole);
        GIANT_CHECK(placed.two_sided && placed.translucency > 0.0f && placed.canopy > 0.0f && placed.flutter > 0.0f);
        GIANT_CHECK(placed.base_color.y > placed.base_color.x);
        world::Material given;
        given.flutter = 0.25f;
        take_file_look(*leaves.mesh, given, ai::Json{{"flutter", 0.25}}, whole);
        GIANT_CHECK(given.flutter == 0.25f && given.two_sided);
        world::Material trunk;
        take_file_look(*wood.mesh, trunk, ai::Json::object(), whole);
        GIANT_CHECK(!trunk.two_sided && trunk.translucency == 0.0f && trunk.canopy == 0.0f && trunk.flutter > 0.0f);
    }
    // Asked for again: the same mesh, not made twice.
    GIANT_CHECK(meshes.load("@tree/broadleaf/3/leaves").mesh == leaves.mesh);
    // Another seed is another tree; a conifer is its own kind.
    const MeshLibrary::Loaded other = meshes.load("@tree/broadleaf/4/leaves");
    GIANT_CHECK(other.mesh != nullptr && other.mesh != leaves.mesh);
    const MeshLibrary::Loaded spruce = meshes.load("@tree/conifer/1/leaves");
    GIANT_CHECK(spruce.mesh != nullptr && spruce.mesh->material.has_value());
}

GIANT_TEST("tree meshes: a name that is not a tree's is refused, with what one looks like") {
    MeshLibrary meshes{nullptr};
    for (const char* bad : {"@tree/", "@tree/palm/1/wood", "@tree/broadleaf/x/wood", "@tree/broadleaf/1", "@tree/broadleaf/1/roots",
                            "@tree/broadleaf/-1/wood", "@tree/broadleaf/99999999999/wood", "@tree/broadleaf//wood"}) {
        const MeshLibrary::Loaded loaded = meshes.load(bad);
        GIANT_CHECK(loaded.mesh == nullptr);
        GIANT_CHECK(loaded.error.find("@tree/<broadleaf or conifer>/<seed>/<wood or leaves>") != std::string::npos);
    }
}
