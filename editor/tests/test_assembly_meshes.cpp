// Assemblies as the mesh library's meshes: "@assembly/<kind>/<seed>/<wood|leaves>" (a tree made
// as parts) and ".assembly" files (geometry/assembly.h), each drawn far as its merged mesh.
#include "../src/asset_files.h"
#include "../src/editor_commands.h"
#include "../src/material_maps.h"
#include "../src/mesh_library.h"
#include "../src/scatter_by_kind.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>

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
        // Or said by the file itself, whatever the material is called, with its share of light through.
        {
            const std::vector<u8> said = geometry::testing::two_material_quad(
                "normal.png", "PNGDATA1", R"({"name":"MI_Crown","extras":{"giant_leaves":true,"giant_through":0.25}})");
            std::ofstream(dir / "said.glb", std::ios::binary).write(reinterpret_cast<const char*>(said.data()),
                                                                    static_cast<std::streamsize>(said.size()));
            std::ofstream(dir / "said.assembly") << "assembly 1\n"
                                                    "part wood said.glb rust\n"
                                                    "part crown said.glb MI_Crown\n"
                                                    "place wood 0 0 0 0 0 0 1 1 1 1\n"
                                                    "place crown 0 1 0 0 0 0 1 1 1 1\n";
            const MeshLibrary::Loaded top = meshes.load((dir / "said.assembly").string() + "|MI_Crown");
            GIANT_CHECK(top.mesh != nullptr && top.mesh->material && top.mesh->material->two_sided &&
                        top.mesh->material->canopy > 0.0f && top.mesh->material->translucency == 0.25f);
            // Names a kit piece or a mesh path cannot carry are said, not made into a kit that
            // saves and will not load again.
            const auto names = [&](const std::string& material, const std::string& second = {}) {
                std::ofstream(dir / "odd.assembly", std::ios::binary)
                    << "assembly 1\npart a said.glb " << material << "\n"
                    << (second.empty() ? std::string() : "part b said.glb " + second + "\n") << "place a 0 0 0 0 0 0 1 1 1 1\n"
                    << (second.empty() ? "" : "place b 0 0 0 0 0 0 1 1 1 1\n");
                std::string why;
                const std::vector<std::string> paths = MeshLibrary::whole_file_paths((dir / "odd.assembly").string(), why);
                return paths.empty() ? "!" + why : std::to_string(paths.size());
            };
            GIANT_CHECK(names("rust") == "1" && names("rust", "MI_Crown") == "2");
            GIANT_CHECK(names(std::string(200, 'm')).starts_with("!"));
            GIANT_CHECK(names("bad\xff\xfe").starts_with("!"));
            GIANT_CHECK(names("\"a#chop\"").starts_with("!") && names("a/b").starts_with("!") && names("\"a b\"") == "1");
            GIANT_CHECK(names("caf\xc3\xa9") == "1");
        }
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
    GIANT_CHECK(chop->stump_splinters != nullptr && chop->top_splinters != nullptr);
    if (!(chop->stump_splinters != nullptr && chop->top_splinters != nullptr)) return;
    GIANT_CHECK(chop->stump_splinters->box_max.y > chop->height + 0.3f * chop->radius && chop->top_splinters->box_min.y < chop->height - 0.3f * chop->radius);
    // Where its trunk breaks once down: the crown and the lower trunk meet there.
    GIANT_CHECK(chop->break_at > chop->height + 0.5f && chop->break_at < 0.5f * wood.mesh->box_max.y);
    GIANT_CHECK(chop->crown != nullptr && chop->butt != nullptr && chop->crown_splinters != nullptr && chop->butt_splinters != nullptr);
    if (!(chop->crown != nullptr && chop->butt != nullptr && chop->crown_splinters != nullptr && chop->butt_splinters != nullptr)) return;
    GIANT_CHECK(chop->butt->box_min.y > chop->height - 1e-3f && chop->crown->box_max.y == chop->top->box_max.y);
    GIANT_CHECK(chop->butt_splinters->box_max.y > chop->break_at && chop->crown_splinters->box_min.y < chop->break_at);
    GIANT_CHECK(chop->crown->assembly_placements + chop->butt->assembly_placements == chop->top->assembly_placements + 1); // (the trunk twice)
    GIANT_CHECK(chop->butt->assembly_parts.size() <= chop->crown->assembly_parts.size());
    GIANT_CHECK(chop->turns >= 1 && chop->bark.size() == 11 * chop->turns && chop->wood.size() == chop->bark.size());
    // Open and top are assemblies still (their branches placed); the rest plain meshes with their looks.
    GIANT_CHECK(chop->open->assembly_placements == wood.mesh->assembly_placements);
    GIANT_CHECK(chop->top->assembly_placements > 0 && chop->top->assembly_placements <= wood.mesh->assembly_placements);
    GIANT_CHECK(chop->stump->assembly_placements == 0 && chop->stump->box_max.y < chop->height + 1e-3f);
    GIANT_CHECK(chop->top->path == "@assembly/broadleaf/3/wood#chop/top" && meshes.find(chop->top->path) == chop->top);
    GIANT_CHECK(chop->stump->material && wood.mesh->material && chop->stump->material->base_color == wood.mesh->material->base_color);
    GIANT_CHECK(chop->stump_face->material && chop->stump_face->material->maps.base_color == "@image/end_grain"); // cut wood: its end grain
    GIANT_CHECK(chop->stump_face->material->base_color.x > 0.4f && chop->stump_face->material->base_color.x < 0.6f &&
                chop->stump_face->material->base_color.z < 0.3f); // (wood's brown while the image is not there, not white)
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

GIANT_TEST("assembly meshes: a kit made of a file whole has a piece for each material an assembly names") {
    const fs::path dir = fs::temp_directory_path() / ("giant_assembly_kit_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    {
        const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png", "PNGDATA1", R"({"name":"MI_Maple_Leaf_Master"})");
        std::ofstream(dir / "maple.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()),
                                                                 static_cast<std::streamsize>(glb.size()));
        std::ofstream(dir / "maple.assembly") << "assembly 1\n"
                                                 "part wood maple.glb rust\n"
                                                 "part crown maple.glb MI_Maple_Leaf_Master\n"
                                                 "place wood 0 0 0 0 0 0 1 1 1 1\n"
                                                 "place crown 0 1 0 0 0 0 1 1 1 1\n"
                                                 "place crown 1 1 0 0 0 0 1 1 1 1\n";
        std::ofstream(dir / "broken.assembly") << "assembly 1\npart stem maple.glb\nplace twig 0 0 0 0 0 0 1 1 1 1\n";
        std::ofstream(dir / "missing.assembly") << "assembly 1\npart stem nowhere.glb rust\nplace stem 0 0 0 0 0 0 1 1 1 1\n";
    }
    const std::string maple = MeshLibrary::normalize((dir / "maple.assembly").string());
    std::string why;
    const std::vector<std::string> paths = MeshLibrary::whole_file_paths(maple, why);
    GIANT_CHECK(why.empty() && paths.size() == 2);
    if (paths.size() == 2) {
        GIANT_CHECK(paths[0] == maple + "|rust" && paths[1] == maple + "|MI_Maple_Leaf_Master");
    }
    // (A part asked for by name, a made tree and any other file: themselves.)
    GIANT_CHECK(MeshLibrary::whole_file_paths(maple + "|rust", why) == std::vector<std::string>{maple + "|rust"});
    GIANT_CHECK(MeshLibrary::whole_file_paths("@assembly/broadleaf/2/wood", why) ==
                std::vector<std::string>{"@assembly/broadleaf/2/wood"});
    GIANT_CHECK(MeshLibrary::whole_file_paths("a\\rock.glb", why) == std::vector<std::string>{"a/rock.glb"});
    GIANT_CHECK(MeshLibrary::whole_file_paths((dir / "nothing.assembly").string(), why).empty() &&
                why.find("could not open") != std::string::npos);

    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const auto run = [&](const char* name, const ai::Json& args) { return commands.execute(name, args, {}); };
    const ai::CommandResult made = run("create_kit", {{"name", "maple"}, {"from_file", maple}, {"sway", 0.1}});
    GIANT_CHECK(made.ok);
    if (made.ok) {
        GIANT_CHECK(made.value["pieces"] == 2 && made.value["made_of"].size() == 2);
        // (Its meshes are small: none worth keeping on disk.)
        GIANT_CHECK(made.value["import_seconds"].get<double>() >= 0.0 && made.value["big_meshes_built"] == 0 && made.value["big_meshes_read"] == 0);
        const world::Kit* kit = state.scene.find_kit("maple");
        GIANT_CHECK(kit != nullptr && kit->pieces.size() == 2);
        if (kit != nullptr && kit->pieces.size() == 2) {
            GIANT_CHECK(kit->pieces[0].name == "rust" && kit->pieces[0].mesh == maple + "|rust");
            GIANT_CHECK(kit->pieces[1].name == "MI_Maple_Leaf_Master" && kit->pieces[1].mesh == maple + "|MI_Maple_Leaf_Master");
            // (Each with its file's look: the leaves lit from both sides, the wood not.)
            GIANT_CHECK(kit->pieces[1].material.two_sided && kit->pieces[1].material.canopy > 0.0f);
            GIANT_CHECK(!kit->pieces[0].material.two_sided);
            GIANT_CHECK(kit->pieces[0].material.sway == 0.1f && kit->pieces[1].material.sway == 0.1f);
        }
        // And it is placed as any kit.
        GIANT_CHECK(run("create_entities", {{"entities", {{{"kit", "maple"}}}}}).ok);
    }
    // What is wrong with a file is said, and no kit made of it; one way of giving pieces at a time.
    const ai::CommandResult broken = run("create_kit", {{"name", "b"}, {"from_file", (dir / "broken.assembly").string()}});
    GIANT_CHECK(!broken.ok && broken.error.find("line 3") != std::string::npos);
    const ai::CommandResult missing = run("create_kit", {{"name", "m"}, {"from_file", (dir / "missing.assembly").string()}});
    GIANT_CHECK(!missing.ok && missing.error.find("part \"stem\"") != std::string::npos);
    GIANT_CHECK(state.scene.find_kit("b") == nullptr && state.scene.find_kit("m") == nullptr);
    GIANT_CHECK(!run("create_kit", {{"name", "x"}, {"from_file", maple}, {"pieces", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(!run("create_kit", {{"name", "x"}, {"pieces", {{{"shape", "cube"}}}}, {"sway", 0.1}}).ok);
    // A plain mesh file: one piece, its materials its parts.
    const ai::CommandResult plain = run("create_kit", {{"name", "quad"}, {"from_file", (dir / "maple.glb").string()}});
    GIANT_CHECK(plain.ok && plain.value["pieces"] == 1);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

namespace {
// Polled as the editor's frames do until `path` is there; the longest poll in ms.
double poll_until(MeshLibrary& meshes, const std::string& path, bool again = false) {
    double longest = 0.0;
    for (int frame = 0; frame < 60000 && !meshes.load_later(path, again).done; ++frame) {
        const auto start = std::chrono::steady_clock::now();
        meshes.poll();
        longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return longest;
}
} // namespace

GIANT_TEST("assembly meshes: a tree read in the background is the tree load gives, and is never there without its cut meshes") {
    const std::string path = "@assembly/broadleaf/3/wood";
    MeshLibrary at_once{nullptr};
    const MeshLibrary::Loaded want = at_once.load(path);
    GIANT_CHECK(want.mesh != nullptr && want.mesh->chop != nullptr);
    if (want.mesh == nullptr || want.mesh->chop == nullptr) return;
    // (Into a renderer, on the device that draws nothing.)
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    const std::unique_ptr<render::Renderer> renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes{renderer.get()};
    GIANT_CHECK(!meshes.load_later(path).done && meshes.loading().size() == 1);
    GIANT_CHECK(!meshes.load_later(path).done && meshes.loading().size() == 1); // (asked twice: one load)
    bool whole = true;
    const u64 empty = meshes.version();
    for (int frame = 0; frame < 60000 && !meshes.load_later(path).done; ++frame) {
        meshes.poll();
        const MeshLibrary::Mesh* there = meshes.find(path);
        whole = whole && (there == nullptr || there->chop != nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const MeshLibrary::Loading got = meshes.load_later(path);
    GIANT_CHECK(whole && got.done && got.loaded.mesh != nullptr && got.loaded.mesh == meshes.find(path));
    GIANT_CHECK(got.meshes > 0 && got.meshes_made == got.meshes && meshes.loading().empty() && meshes.version() == empty + 1);
    if (got.loaded.mesh == nullptr || got.loaded.mesh->chop == nullptr) return;
    GIANT_CHECK(got.loaded.mesh->id != render::k_no_mesh && !got.loaded.mesh->assembly_parts.empty());
    GIANT_CHECK(meshes.meshes().size() == at_once.meshes().size());
    for (const std::unique_ptr<MeshLibrary::Mesh>& m : at_once.meshes()) {
        const MeshLibrary::Mesh* same = meshes.find(m->path);
        GIANT_CHECK(same != nullptr && same->triangles == m->triangles && same->clusters == m->clusters && same->levels == m->levels &&
                    same->box_min == m->box_min && same->box_max == m->box_max);
    }
    GIANT_CHECK(got.loaded.mesh->chop->bark.size() == want.mesh->chop->bark.size() && got.loaded.mesh->chop->radius == want.mesh->chop->radius);
    meshes.forget_loading(path);
    GIANT_CHECK(meshes.load_later(path).done); // (there: nothing is read)
    // Read again in the background: where it was, its cut meshes too.
    const usize count = meshes.meshes().size();
    const MeshLibrary::Mesh* const top = got.loaded.mesh->chop->top;
    const u64 version = meshes.version();
    const double longest = poll_until(meshes, path, true);
    GIANT_CHECK(meshes.load_later(path, true).loaded.mesh == got.loaded.mesh && meshes.meshes().size() == count && meshes.version() == version + 1); // (the scene is made anew once)
    GIANT_CHECK(got.loaded.mesh->chop != nullptr && got.loaded.mesh->chop->top == top);
    std::printf("  %zu meshes handed over; the longest poll %.2f ms\n", count, longest);
}

GIANT_TEST("assembly meshes: loads in the background asked for by hand, let go, failed and many at once") {
    const std::string wood = "@assembly/conifer/4/wood";
    {
        // Asked for at once while on its way: finished then and there, once.
        MeshLibrary meshes{nullptr};
        (void)meshes.load_later(wood);
        meshes.poll();
        const MeshLibrary::Loaded now = meshes.load(wood);
        GIANT_CHECK(now.mesh != nullptr && now.mesh->chop != nullptr && meshes.load_later(wood).done);
        GIANT_CHECK(meshes.load_later(wood).loaded.mesh == now.mesh);
        // Still waiting for its turn (never polled), and read again by hand while on its way.
        (void)meshes.load_later("@tree/broadleaf/9/leaves");
        GIANT_CHECK(meshes.load("@tree/broadleaf/9/leaves").mesh != nullptr);
        meshes.forget_loading(wood);
        (void)meshes.load_later(wood, true);
        meshes.poll();
        GIANT_CHECK(meshes.reload(wood).mesh == now.mesh && meshes.loading().empty());
    }
    {
        // Let go of in the middle of it.
        MeshLibrary meshes{nullptr};
        (void)meshes.load_later(wood);
        (void)meshes.load_later("@assembly/broadleaf/5/leaves");
        meshes.poll();
    }
    MeshLibrary meshes{nullptr};
    (void)poll_until(meshes, "no/such.assembly");
    const MeshLibrary::Loading failed = meshes.load_later("no/such.assembly");
    GIANT_CHECK(failed.done && failed.loaded.mesh == nullptr && failed.loaded.error.find("could not open") != std::string::npos);
    // Loaded in the background and never asked after; its file made anew since and asked for again:
    // the answer is not the old one. One that failed is not held against a file loaded since.
    const fs::path dir = fs::temp_directory_path() / ("giant_assembly_later_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png");
    const std::string quad = MeshLibrary::normalize((dir / "quad.glb").string());
    (void)poll_until(meshes, quad);
    GIANT_CHECK(meshes.load_later(quad).done && meshes.load_later(quad).loaded.mesh == nullptr);
    std::ofstream(dir / "quad.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    GIANT_CHECK(meshes.load(quad).mesh != nullptr && meshes.load_later(quad).done && meshes.load_later(quad).loaded.mesh != nullptr);
    meshes.forget_loading(quad);
    GIANT_CHECK(!meshes.load_later(quad, true).done);
    (void)poll_until(meshes, quad, true);
    GIANT_CHECK(meshes.load_later(quad, true).done && meshes.load_later(quad, true).loaded.mesh == meshes.find(quad));
    (void)meshes.load_later(wood);
    (void)poll_until(meshes, wood);
    GIANT_CHECK(meshes.load_later(wood).done && !meshes.load_later(wood, true).done);
    (void)poll_until(meshes, wood, true);
    GIANT_CHECK(meshes.find(wood) != nullptr && meshes.find(wood)->chop != nullptr);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    meshes.forget_loading("no/such.assembly");
    GIANT_CHECK(!meshes.load_later("no/such.assembly").done); // (a failure is not kept: tried again)
    std::vector<std::string> many;
    for (int seed = 0; seed < 3; ++seed) {
        for (const char* what : {"wood", "leaves"}) many.push_back("@tree/conifer/" + std::to_string(seed) + "/" + what);
        many.push_back("@assembly/broadleaf/" + std::to_string(seed) + "/leaves");
    }
    for (const std::string& path : many) (void)meshes.load_later(path);
    for (const std::string& path : many) (void)poll_until(meshes, path);
    for (const std::string& path : many) GIANT_CHECK(meshes.find(path) != nullptr);
    GIANT_CHECK(meshes.loading().empty());
}

GIANT_TEST("assembly meshes: a kit of a file read in the background is made when its meshes are there") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const auto run = [&](const char* name, const ai::Json& args) { return commands.execute(name, args, {}); };
    const ai::Json ask{{"name", "oak"}, {"from_file", "@assembly/broadleaf/7/wood"}, {"background", true}, {"replace", true}};
    ai::CommandResult made = run("create_kit", ask);
    GIANT_CHECK(made.ok && made.value.value("loading", false) && made.value["meshes"].size() == 1 && state.scene.find_kit("oak") == nullptr);
    GIANT_CHECK(run("list_meshes", ai::Json::object()).value["loading"].size() == 1);
    for (int frame = 0; frame < 60000 && made.ok && made.value.value("loading", false); ++frame) {
        meshes.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        made = run("create_kit", ask);
    }
    GIANT_CHECK(made.ok && made.value["pieces"] == 1 && made.value["import_seconds"].get<double>() > 0.0);
    GIANT_CHECK(state.scene.find_kit("oak") != nullptr);
    GIANT_CHECK(!run("create_kit", {{"name", "x"}, {"pieces", {{{"shape", "cube"}}}}, {"background", true}}).ok);
    ai::CommandResult mesh = run("import_mesh", {{"path", "no/such.glb"}, {"background", true}});
    for (int frame = 0; frame < 60000 && mesh.ok; ++frame) {
        meshes.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        mesh = run("import_mesh", {{"path", "no/such.glb"}, {"background", true}});
    }
    GIANT_CHECK(!mesh.ok && mesh.error.find("no/such.glb") != std::string::npos);
}

GIANT_TEST("assembly meshes: a file strewn over the ground becomes a layer, or an item of one, set up by what it is (scatter_asset)") {
    const fs::path dir = fs::temp_directory_path() / ("giant_strew_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png");
    std::ofstream(dir / "quad.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    std::ofstream(dir / "maple.assembly") << "assembly 1\n"
                                             "part stem quad.glb bark\n"
                                             "part leaf quad.glb leaf\n"
                                             "place stem 0 0 0 0 0 0 1 1 1 1\n"
                                             "place leaf 0 1 0 0 0 0 1 1 1 1\n";
    const std::string maple = (dir / "maple.assembly").string(), quad = (dir / "quad.glb").string();
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_scatter_commands(commands, state);
    const auto run = [&](const char* name, const ai::Json& args) { return commands.execute(name, args, {}); };
    const ai::Json none = ai::Json::object();
    const auto wait = [&] {
        for (int frame = 0; frame < 60000 && !state.placing.empty(); ++frame) {
            meshes.poll();
            place_loaded(commands, state);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const std::vector<world::ScatterLayer>& layers = state.scene.scatter;

    // Behind the editor: a layer named after the file with its kit; what was picked stays picked. One step, both ways.
    state.selected = 7;
    ai::CommandResult r = run("scatter_asset", {{"path", maple}});
    GIANT_CHECK(r.ok && r.value.value("loading", false) && layers.empty() && state.selected == 7);
    wait();
    GIANT_CHECK(layers.size() == 1 && layers[0].name == "maple" && layers[0].items.size() == 1 && layers[0].items[0].kit == "maple");
    GIANT_CHECK(state.scene.kits.size() == 1 && state.scene.entities().empty() && state.selected == 7);
    GIANT_CHECK(run("undo", none).ok && layers.empty() && state.scene.kits.empty());
    GIANT_CHECK(run("redo", none).ok && layers.size() == 1 && state.scene.kits.size() == 1);
    // Undone before it is there: it never comes.
    GIANT_CHECK(run("scatter_asset", {{"path", maple}}).ok && run("undo", none).ok && state.placing.empty() && layers.size() == 1);
    // Into a layer that is there, the same kit; a second layer of the file has a name of its own.
    r = run("scatter_asset", {{"path", quad}, {"layer", "maple"}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["new_layer"] == false && layers[0].items.size() == 2 && layers[0].items[1].shape == world::Shape::mesh);
    r = run("scatter_asset", {{"path", maple}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["layer"] == "maple 2" && layers.size() == 2 && state.scene.kits.size() == 1);
    GIANT_CHECK(run("undo", none).ok && layers.size() == 1 && run("undo", none).ok && layers[0].items.size() == 1);
    GIANT_CHECK(run("redo", none).ok && layers[0].items.size() == 2);
    // Landed after a later edit: that edit's undo and redo keep it, in a layer of its own and in the edited (and
    // renamed) one; its own undo takes it out.
    fs::copy_file(dir / "quad.glb", dir / "after.glb");
    fs::copy_file(dir / "quad.glb", dir / "too.glb");
    GIANT_CHECK(run("scatter_asset", {{"path", (dir / "after.glb").string()}}).ok);
    GIANT_CHECK(run("scatter_asset", {{"path", (dir / "too.glb").string()}, {"layer", "maple"}}).ok);
    GIANT_CHECK(run("set_scatter_layer", {{"name", "maple"}, {"density", 0.25}}).ok);
    wait();
    GIANT_CHECK(layers.size() == 2 && layers[0].items.size() == 3 && layers[0].density == 0.25f);
    GIANT_CHECK(run("undo", none).ok && layers.size() == 2 && layers[0].items.size() == 3 && layers[0].density == 0.5f);
    GIANT_CHECK(run("redo", none).ok && layers.size() == 2 && layers[0].items.size() == 3 && layers[0].density == 0.25f);
    GIANT_CHECK(run("undo", none).ok && run("undo", none).ok && layers[0].items.size() == 2 && run("undo", none).ok && layers.size() == 1);
    GIANT_CHECK(run("redo", none).ok && run("redo", none).ok && run("redo", none).ok && layers.size() == 2 && layers[0].items.size() == 3);
    GIANT_CHECK(run("undo", none).ok && run("undo", none).ok && run("undo", none).ok && layers.size() == 1 && layers[0].items.size() == 2);
    // A dense layer takes no tree of parts: said at once.
    GIANT_CHECK(run("add_scatter_layer", {{"name", "grass"}, {"dense", true}, {"spacing", 0.5}, {"items", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(!run("scatter_asset", {{"path", maple}, {"layer", "grass"}}).ok && state.placing.empty() && run("undo", none).ok);
    // Refused; a layer removed while its file was read: said, nothing changed.
    GIANT_CHECK(!run("scatter_asset", {{"path", quad}, {"layer", "none"}}).ok && !run("scatter_asset", {{"path", "none.glb"}}).ok);
    fs::copy_file(dir / "quad.glb", dir / "late.glb");
    GIANT_CHECK(run("scatter_asset", {{"path", (dir / "late.glb").string()}, {"layer", "maple"}}).ok);
    GIANT_CHECK(run("remove_scatter_layer", {{"name", "maple"}}).ok);
    wait();
    GIANT_CHECK(layers.empty() && state.placing.empty() && !state.strew_failed.empty());

    // By what it is: a wood with a trunk an axe can cut falls, its height the tree's and its neighbours a crown away.
    const MeshLibrary::Mesh* const wood = meshes.load("@assembly/broadleaf/5/wood").mesh;
    const MeshLibrary::Mesh* const leaves = meshes.load("@assembly/broadleaf/5/leaves").mesh;
    GIANT_CHECK(wood != nullptr && leaves != nullptr && wood->chop != nullptr);
    if (wood == nullptr || leaves == nullptr || wood->chop == nullptr) return;
    world::ScatterItem item;
    item.shape = world::Shape::kit;
    item.kit = "oak";
    world::ScatterLayer layer;
    const MeshLibrary::Mesh* const both[] = {wood, leaves};
    scatter_by_kind(both, item, &layer);
    GIANT_CHECK(item.tree && item.tree->trunk_radius == wood->chop->radius);
    GIANT_CHECK(item.tree && item.tree->height >= wood->box_max.y - 0.01f && item.tree->height >= leaves->box_max.y - 0.01f);
    GIANT_CHECK(layer.spacing >= 2.0f && layer.spacing <= 1.5f * (leaves->box_max.x - leaves->box_min.x) && layer.draw_distance == 0.0f);
    // A low plant of cut-out leaves: moved by the wind, and not drawn far off; nothing known: as it was.
    MeshLibrary::Mesh plant;
    plant.box_min = {-0.2f, 0.0f, -0.2f};
    plant.box_max = {0.2f, 0.5f, 0.2f};
    plant.material = world::Material{};
    plant.material->alpha_cutoff = 0.5f;
    world::ScatterItem herb;
    herb.shape = world::Shape::mesh;
    world::ScatterLayer herbs;
    const MeshLibrary::Mesh* const one[] = {&plant};
    scatter_by_kind(one, herb, &herbs);
    GIANT_CHECK(herb.material.sway > 0.0f && herb.material.flutter > 0.0f && !herb.tree);
    // No rows: half the squares of a finer grid, each point anywhere in its square, as many as one each 2 m.
    GIANT_CHECK(herbs.jitter == 1.0f && herbs.density == 0.5f && std::abs(herbs.spacing * herbs.spacing / herbs.density - 4.0f) < 1e-3f);
    GIANT_CHECK(herbs.draw_distance >= world::k_min_scatter_draw_distance && herbs.draw_distance <= 100.0f);
    // A hut with some ivy cut out is no plant; a tall thing of little width stays within its share of the budget.
    MeshLibrary::Mesh hut = plant;
    hut.material->alpha_cutoff = 0.0f;
    hut.box_max.y = 9.0f;
    hut.parts.resize(2);
    hut.parts[0].triangles = 900;
    hut.parts[1].triangles = 100;
    hut.parts[1].cut_out = true;
    world::ScatterItem shed;
    shed.shape = world::Shape::mesh;
    world::ScatterLayer sheds;
    const MeshLibrary::Mesh* const built[] = {&hut};
    scatter_by_kind(built, shed, &sheds);
    GIANT_CHECK(shed.material.sway == 0.0f && sheds.draw_distance > 100.0f);
    GIANT_CHECK(3.15f * sheds.draw_distance * sheds.draw_distance * sheds.density / (sheds.spacing * sheds.spacing) < 140000.0f);
    world::ScatterItem crate;
    const MeshLibrary::Mesh* const nothing[] = {nullptr};
    const world::ScatterItem plain;
    scatter_by_kind(nothing, crate, nullptr);
    GIANT_CHECK(crate == plain);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

GIANT_TEST("assembly meshes: a file placed in the world is read behind the editor and stands there once it is there (place_asset)") {
    const fs::path dir = fs::temp_directory_path() / ("giant_place_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("normal.png");
    std::ofstream(dir / "quad.glb", std::ios::binary).write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    std::ofstream(dir / "maple.assembly") << "assembly 1\n"
                                             "part stem quad.glb bark\n"
                                             "part leaf quad.glb leaf\n"
                                             "place stem 0 0 0 0 0 0 1 1 1 1\n"
                                             "place leaf 0 1 0 0 0 0 1 1 1 1\n";
    std::ofstream(dir / "broken.assembly") << "assembly 1\npart stem nowhere.glb\nplace stem 0 0 0 0 0 0 1 1 1 1\n";
    const std::string maple = (dir / "maple.assembly").string();
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const auto run = [&](const char* name, const ai::Json& args) { return commands.execute(name, args, {}); };
    const auto wait = [&] {
        for (int frame = 0; frame < 60000 && !state.placing.empty(); ++frame) {
            meshes.poll();
            place_loaded(commands, state);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };

    // Two dropped before the file is there: nothing yet, then both, of one kit, the first there picked.
    ai::CommandResult r = run("place_asset", {{"path", maple}, {"position", ai::Json::array({1.0, 2.0, 3.0})}, {"stand", true}});
    GIANT_CHECK(r.ok && r.value.value("loading", false) && state.scene.entities().empty() && state.scene.kits.empty());
    GIANT_CHECK(run("place_asset", {{"path", maple}, {"position", ai::Json::array({5.0, 0.0, 0.0})}}).ok);
    wait();
    GIANT_CHECK(state.scene.entities().size() == 2 && state.scene.kits.size() == 1 && meshes.loading().empty());
    GIANT_CHECK(state.scene.kits[0].name == "maple" && state.scene.kits[0].pieces.size() == 2 && state.scene.kits[0].pieces[1].name == "leaf");
    const world::Entity first = state.scene.entities()[0];
    GIANT_CHECK(first.shape == world::Shape::kit && first.kit == "maple" && first.transform.position.y == 2.0 && first.name.starts_with("maple"));
    GIANT_CHECK(state.selected == state.scene.entities()[0].id);
    // Each one step: the first one's undo takes the kit with it, and redo brings both.
    GIANT_CHECK(run("undo", ai::Json::object()).ok && state.scene.entities().size() == 1 && state.scene.kits.size() == 1);
    GIANT_CHECK(run("undo", ai::Json::object()).ok && state.scene.entities().empty() && state.scene.kits.empty());
    GIANT_CHECK(run("redo", ai::Json::object()).ok && state.scene.entities().size() == 1 && state.scene.kits.size() == 1);

    // Undone while its file is read: it never comes, and nothing else was undone; redone, it does. Steps made
    // meanwhile keep their kits, and what was undone before it landed can still be redone after.
    GIANT_CHECK(run("place_asset", {{"path", maple}, {"position", ai::Json::array({9.0, 0.0, 0.0})}}).ok);
    GIANT_CHECK(run("undo", ai::Json::object()).ok && state.placing.empty() && state.scene.entities().size() == 1);
    GIANT_CHECK(run("redo", ai::Json::object()).ok && state.placing.size() == 1);
    wait();
    GIANT_CHECK(state.scene.entities().size() == 2 && state.scene.entities()[1].transform.position.x == 9.0);
    GIANT_CHECK(run("undo", ai::Json::object()).ok && run("undo", ai::Json::object()).ok && state.scene.kits.empty());
    GIANT_CHECK(run("place_asset", {{"path", maple}}).ok);
    GIANT_CHECK(run("create_kit", {{"name", "box"}, {"pieces", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(run("create_entity", ai::Json::object()).ok && run("undo", ai::Json::object()).ok);
    const u64 changes = commands.changes();
    state.selected = 7; // (being dragged)
    wait();
    GIANT_CHECK(state.selected == 7 && commands.changes() == changes + 1 && state.scene.kits.size() == 2 && commands.can_redo());
    GIANT_CHECK(run("undo", ai::Json::object()).ok && state.scene.kits.size() == 1 && state.scene.kits[0].name == "maple");
    GIANT_CHECK(run("redo", ai::Json::object()).ok && state.scene.kits.size() == 2);

    // Of a kit as it is. Another file of that name: a kit of its own.
    r = run("place_asset", {{"path", maple}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value.contains("id") && r.value["kit"] == "maple" && state.scene.kits.size() == 2);
    fs::create_directories(dir / "other");
    fs::copy_file(dir / "quad.glb", dir / "other" / "quad.glb");
    fs::copy_file(dir / "maple.assembly", dir / "other" / "maple.assembly");
    r = run("place_asset", {{"path", (dir / "other" / "maple.assembly").string()}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["kit"] == "maple 2" && state.scene.kits.size() == 3);
    r = run("place_asset", {{"path", (dir / "quad.glb").string()}, {"stand", true}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["shape"] == "mesh" && state.scene.kits.size() == 3);
    GIANT_CHECK(r.value["sway"] == 0.0 && r.value["flutter"] == 0.0); // (not a plant: still)
    // A plant placed by itself moves in the wind as one strewn does, and can be stilled again. A grate, cut out as
    // leaves are but of metal, stands still.
    for (const char* file : {"herb.glb", "grate.glb"}) {
        const std::string metal = std::string(file) == "herb.glb" ? R"("metallicFactor":0,)" : "";
        const std::vector<u8> cut = geometry::testing::two_material_quad(
            "normal.png", "PNGDATA1", R"({"name":"blade","alphaMode":"MASK","pbrMetallicRoughness":{)" + metal + R"("baseColorTexture":{"index":0}}})",
            R"({"name":"flower","alphaMode":"MASK","alphaCutoff":0.4,"pbrMetallicRoughness":{)" + metal + R"("baseColorTexture":{"index":0}}})");
        std::ofstream(dir / file, std::ios::binary).write(reinterpret_cast<const char*>(cut.data()), static_cast<std::streamsize>(cut.size()));
    }
    r = run("place_asset", {{"path", (dir / "grate.glb").string()}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["sway"] == 0.0 && r.value["flutter"] == 0.0);
    r = run("place_asset", {{"path", (dir / "herb.glb").string()}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["shape"] == "mesh" && r.value["sway"] == 1.0 && std::abs(r.value["flutter"].get<double>() - 0.3) < 1e-6);
    GIANT_CHECK(run("set_entity", {{"id", r.value["id"]}, {"sway", 0.0}, {"flutter", 0.0}}).ok);
    GIANT_CHECK(state.scene.find(r.value["id"].get<world::EntityId>())->material.sway == 0.0f);
    GIANT_CHECK(run("undo", ai::Json::object()).ok && run("undo", ai::Json::object()).ok && run("redo", ai::Json::object()).ok);
    GIANT_CHECK(state.scene.entities().back().material.sway == 1.0f);

    // Its file renamed: its pieces follow, materials and all.
    GIANT_CHECK(rename_asset_paths(state.scene, MeshLibrary::normalize(maple), "trees/oak.assembly") == 2);
    GIANT_CHECK(state.scene.find_kit("maple")->pieces[0].mesh == "trees/oak.assembly|bark");

    // One that cannot be read: said in the log, nothing placed, nothing left waiting. Nor in a scene opened since.
    const usize before = state.scene.entities().size();
    GIANT_CHECK(run("place_asset", {{"path", (dir / "broken.assembly").string()}}).ok);
    GIANT_CHECK(!run("place_asset", {{"path", (dir / "none.assembly").string()}}).ok);
    std::ofstream(dir / "bad.glb") << "not a model";
    GIANT_CHECK(run("place_asset", {{"path", (dir / "bad.glb").string()}}).ok);
    GIANT_CHECK(!run("place_asset", {{"path", (dir / "none.glb").string()}}).ok);
    GIANT_CHECK(!run("place_asset", {{"path", (dir / "none.glb").string()}, {"wait", true}}).ok);
    wait();
    GIANT_CHECK(state.placing.empty() && state.scene.entities().size() == before);
    GIANT_CHECK(run("place_asset", {{"path", "@assembly/broadleaf/3/leaves"}}).ok && state.placing.size() == 1);
    GIANT_CHECK(run("new_scene", ai::Json::object()).ok);
    wait();
    GIANT_CHECK(state.placing.empty() && state.scene.entities().empty());
    // No more than so many at once, and no more than a few put in the scene a frame.
    bool refused = false;
    fs::copy_file(dir / "maple.assembly", dir / "Again.ASSEMBLY"); // (its ending in any case)
    for (int i = 0; i < 300 && !refused; ++i) refused = !run("place_asset", {{"path", (dir / "Again.ASSEMBLY").string()}}).ok;
    GIANT_CHECK(refused && state.placing.size() == 256);
    usize most = 0;
    for (int frame = 0; frame < 60000 && !state.placing.empty(); ++frame) {
        const usize had = state.scene.entities().size();
        meshes.poll();
        place_loaded(commands, state);
        most = std::max(most, state.scene.entities().size() - had);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(state.placing.empty() && state.scene.entities().size() == 256 && state.scene.kits.size() == 1 && most == 16);
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}
