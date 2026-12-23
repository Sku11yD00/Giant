// Assemblies as the mesh library's meshes: "@assembly/<kind>/<seed>/<wood|leaves>" (a tree made
// as parts) and ".assembly" files (geometry/assembly.h), each drawn far as its merged mesh.
#include "../src/material_maps.h"
#include "../src/mesh_library.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
namespace fs = std::filesystem;

GIANT_TEST("assembly meshes: a tree made as parts loads as its merged far mesh, with its parts counted") {
    MeshLibrary meshes{nullptr};
    const MeshLibrary::Loaded leaves = meshes.load("@assembly/broadleaf/2/leaves");
    const MeshLibrary::Loaded wood = meshes.load("@assembly/conifer/2/wood");
    GIANT_CHECK(leaves.mesh != nullptr && leaves.error.empty());
    GIANT_CHECK(wood.mesh != nullptr && wood.error.empty());
    if (leaves.mesh == nullptr || wood.mesh == nullptr) return;
    GIANT_CHECK(MeshLibrary::normalize("@assembly/broadleaf/2/leaves") == "@assembly/broadleaf/2/leaves");
    GIANT_CHECK(leaves.mesh->assembly_placements > 40);
    GIANT_CHECK(leaves.mesh->assembly_stored_triangles * 10 < leaves.mesh->assembly_drawn_triangles);
    GIANT_CHECK(leaves.mesh->triangles < leaves.mesh->assembly_drawn_triangles); // (the far mesh: merged, fewer)
    GIANT_CHECK(leaves.mesh->material && leaves.mesh->material->two_sided && leaves.mesh->material->canopy > 0.0f);
    GIANT_CHECK(wood.mesh->material && !wood.mesh->material->two_sided);
    for (const char* bad : {"@assembly/palm/1/wood", "@assembly/broadleaf/1", "@assembly/"}) {
        const MeshLibrary::Loaded loaded = meshes.load(bad);
        GIANT_CHECK(loaded.mesh == nullptr && loaded.error.find("@assembly/<broadleaf or conifer>") != std::string::npos);
    }
}

GIANT_TEST("assembly meshes: an assembly file's parts of one material, the first named unless asked") {
    const fs::path dir = fs::temp_directory_path() / ("giant_assembly_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    {
        const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png");
        std::ofstream(dir / "quad.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()),
                                                                static_cast<std::streamsize>(glb.size()));
        std::ofstream(dir / "plant.assembly") << "assembly 1\n"
                                                 "part stem quad.glb bark\n"
                                                 "part leaf quad.glb leaf\n"
                                                 "place stem 0 0 0 0 0 0 1 1 1 1\n"
                                                 "place leaf 0 1 0 0 0 0 1 0.5 0.5 0.5\n"
                                                 "place leaf 1 1 0 0 0 0 1 0.5 0.5 0.5\n"
                                                 "place leaf 2 1 0 0 0 0 1 0.5 0.5 0.5\n";
        std::ofstream(dir / "broken.assembly") << "assembly 1\npart stem quad.glb\nplace twig 0 0 0 0 0 0 1 1 1 1\n";
        std::ofstream(dir / "missing.assembly") << "assembly 1\npart stem nowhere.glb\nplace stem 0 0 0 0 0 0 1 1 1 1\n";
    }
    MeshLibrary meshes{nullptr};
    const std::string plant = (dir / "plant.assembly").string();
    const MeshLibrary::Loaded bark = meshes.load(plant);
    const MeshLibrary::Loaded leaf = meshes.load(plant + "|leaf");
    GIANT_CHECK(bark.mesh != nullptr && bark.error.empty());
    GIANT_CHECK(leaf.mesh != nullptr && leaf.error.empty());
    if (bark.mesh != nullptr && leaf.mesh != nullptr) {
        GIANT_CHECK(bark.mesh->assembly_placements == 1 && leaf.mesh->assembly_placements == 3);
        GIANT_CHECK(bark.mesh != leaf.mesh);
        GIANT_CHECK(leaf.mesh->material.has_value()); // its part file's look
    }
    // Leaves by their material's name (a pack's "MI_Maple_Leaf_Master"): lit from both sides and as
    // a crown, which makes them layers to the shading; the other material of the file not.
    {
        const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png", "PNGDATA1", R"({"name":"MI_Maple_Leaf_Master"})");
        std::ofstream(dir / "maple.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()),
                                                                 static_cast<std::streamsize>(glb.size()));
        std::ofstream(dir / "maple.assembly") << "assembly 1\n"
                                                 "part wood maple.glb rust\n"
                                                 "part crown maple.glb MI_Maple_Leaf_Master\n"
                                                 "place wood 0 0 0 0 0 0 1 1 1 1\n"
                                                 "place crown 0 1 0 0 0 0 1 1 1 1\n";
        const std::string maple = (dir / "maple.assembly").string();
        const MeshLibrary::Loaded wood = meshes.load(maple + "|rust");
        const MeshLibrary::Loaded crown = meshes.load(maple + "|MI_Maple_Leaf_Master");
        GIANT_CHECK(wood.mesh != nullptr && wood.mesh->material && !wood.mesh->material->two_sided &&
                    wood.mesh->material->canopy == 0.0f && wood.mesh->material->translucency == 0.0f);
        GIANT_CHECK(crown.mesh != nullptr && crown.mesh->material && crown.mesh->material->two_sided &&
                    crown.mesh->material->canopy > 0.0f && crown.mesh->material->translucency > 0.0f);
        GIANT_CHECK(crown.mesh->material->roughness >= 0.6f); // (no reflections asked for by a leaf)
        // And what draws them takes those: an entity's or a kit piece's look from the file (drawn
        // from one side, the crown showed a third of its leaves), for the whole mesh too (scatter).
        for (const bool whole : {false, true}) {
            world::Material leaves, trunk;
            if (crown.mesh != nullptr) take_file_look(*crown.mesh, leaves, ai::Json::object(), whole);
            if (wood.mesh != nullptr) take_file_look(*wood.mesh, trunk, ai::Json::object(), whole);
            GIANT_CHECK(leaves.two_sided && leaves.canopy > 0.0f && leaves.translucency > 0.0f && !trunk.two_sided);
            world::Material kept;
            if (crown.mesh != nullptr) take_file_look(*crown.mesh, kept, ai::Json{{"two_sided", false}}, whole);
            GIANT_CHECK(!kept.two_sided); // (what is given stays)
        }
    }
    GIANT_CHECK(meshes.load(plant + "|stone").error.find("no parts of material \"stone\"") != std::string::npos);
    GIANT_CHECK(meshes.load((dir / "broken.assembly").string()).error.find("line 3") != std::string::npos);
    GIANT_CHECK(meshes.load((dir / "missing.assembly").string()).error.find("part \"stem\"") != std::string::npos);
    GIANT_CHECK(meshes.load((dir / "nothing.assembly").string()).error.find("could not open") != std::string::npos);
    // Part meshes only beside the file or under its folder.
    for (const char* outside : {"../quad.glb", "/tmp/quad.glb", "sub/../../quad.glb"}) {
        std::ofstream(dir / "outside.assembly") << "assembly 1\npart p \"" << outside << "\"\nplace p 0 0 0 0 0 0 1 1 1 1\n";
        GIANT_CHECK(meshes.load((dir / "outside.assembly").string()).error.find("beside the assembly file") != std::string::npos);
    }
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

GIANT_TEST("assembly meshes: a wood assembly brings the meshes that draw it notched and chopped down") {
    MeshLibrary meshes{nullptr};
    const MeshLibrary::Loaded wood = meshes.load("@assembly/broadleaf/3/wood");
    const MeshLibrary::Loaded leaves = meshes.load("@assembly/broadleaf/3/leaves");
    GIANT_CHECK(wood.mesh != nullptr && leaves.mesh != nullptr);
    if (wood.mesh == nullptr || leaves.mesh == nullptr) return;
    GIANT_CHECK(leaves.mesh->chop == nullptr);
    const std::shared_ptr<const MeshLibrary::Mesh::Chop> chop = wood.mesh->chop;
    GIANT_CHECK(chop != nullptr);
    if (chop == nullptr) return;
    GIANT_CHECK(chop->height > 0.5f && chop->radius > 0.05f && chop->radius < 1.0f);
    GIANT_CHECK(chop->open != nullptr && chop->top != nullptr && chop->stump != nullptr && chop->stump_face != nullptr &&
                chop->top_face != nullptr);
    GIANT_CHECK(chop->turns >= 1 && chop->bark.size() == 11 * chop->turns && chop->wood.size() == chop->bark.size());
    // Open and top are assemblies still (their branches placed); the rest plain meshes with their looks.
    GIANT_CHECK(chop->open->assembly_placements == wood.mesh->assembly_placements);
    GIANT_CHECK(chop->top->assembly_placements > 0 && chop->top->assembly_placements <= wood.mesh->assembly_placements);
    GIANT_CHECK(chop->stump->assembly_placements == 0 && chop->stump->box_max.y < chop->height + 1e-3f);
    GIANT_CHECK(chop->top->path == "@assembly/broadleaf/3/wood#chop/top" && meshes.find(chop->top->path) == chop->top);
    GIANT_CHECK(chop->stump->material && wood.mesh->material && chop->stump->material->base_color == wood.mesh->material->base_color);
    GIANT_CHECK(chop->stump_face->material && chop->stump_face->material->base_color.x > 0.5f); // pale cut wood
    for (usize k = 0; k < chop->bark.size(); ++k) {
        GIANT_CHECK(chop->bark[k] != nullptr && chop->wood[k] != nullptr);
        if (chop->bark[k] == nullptr || chop->wood[k] == nullptr) return;
        GIANT_CHECK(chop->wood[k]->material && chop->wood[k]->material->base_color.x > 0.5f);
        GIANT_CHECK(chop->bark[k]->box_min.y > chop->height - 1e-3f);
    }
    // A reload makes them again where they are; nothing is added.
    const usize count = meshes.meshes().size();
    const MeshLibrary::Loaded again = meshes.reload("@assembly/broadleaf/3/wood");
    GIANT_CHECK(again.mesh == wood.mesh && again.mesh->chop != nullptr && meshes.meshes().size() == count);
    if (again.mesh->chop != nullptr) GIANT_CHECK(again.mesh->chop->top == chop->top);
    // Asked for by hand: of an assembly only, and only the ones there are.
    GIANT_CHECK(meshes.load("@assembly/broadleaf/3/wood#chop/bark99").mesh == nullptr);
    GIANT_CHECK(meshes.load("@assembly/broadleaf/3/leaves#chop/open").mesh == nullptr);
    GIANT_CHECK(meshes.load("@tree/broadleaf/3/wood#chop/open").mesh == nullptr);
    std::printf("  wood import %.2f s (with its chop meshes)\n", static_cast<double>(wood.mesh->import_seconds));
}
