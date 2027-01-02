// Meshes that follow the world's cells: a mesh of the open world's list that nothing in the scene
// has used for a while is put to rest (MeshLibrary::rest: out of the renderer, its geometry gone
// from memory and the GPU), and is read again in the background as soon as something uses it
// again (MeshLibrary::wake): a cell read from its file, a placement, an undo.
//
// What uses a mesh is found by walking the scene a slice a frame (entities_per_frame), so a frame
// pays the same however large the world is (rule 9), and whatever changed the scene is seen
// without a hook for each kind of change. Kits' pieces, prefabs' parts, scatter items and person
// looks are held for as long as the scene names them. Only meshes the open world lists rest
// (WorldIndex::meshes), and only those MeshLibrary::can_rest says may. A cell's file just read
// wakes what it needs before its entities join the scene (coming).
//
// View state: nothing of it is saved.
#pragma once

#include "mesh_library.h"

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

class MeshKeeper {
public:
    struct Settings {
        bool on = true;
        // Unused for so long before it rests (walking back over a cell's edge brings nothing back).
        double rest_seconds = 30.0;
        u32 entities_per_frame = 4096; // the scene walked a slice a frame
        u32 meshes_per_frame = 256;    // the world's list looked over a slice a frame
        u32 rests_per_frame = 4;
    };
    Settings settings;

    struct Stats {
        u32 resting = 0;  // now (the library's count)
        u32 waking = 0;   // woken and on their way
        u64 rested = 0;   // since the editor started
        u64 woken = 0;
        u64 passes = 0;   // times the whole scene was walked
    };
    Stats stats(const MeshLibrary& meshes) const;

    // Once a frame on the main thread. `world_meshes`: the open world's list (null: no world
    // open, nothing rests). `seconds`: a clock that only goes on.
    // Meshes handed back (MeshLibrary::take_woken) mark the entities seen waiting for them changed
    // (Scene::modify), so those alone are drawn and made solid anew.
    // `later`: those of the list read as their cells come (WorldIndex::meshes_later; null: the whole
    // list), fetched when something needs one never read.
    void update(world::Scene& scene, const std::vector<std::string>* world_meshes, MeshLibrary& meshes, double seconds,
                const std::vector<std::string>* later = nullptr);
    // Another world opened (or the same again): what was fetched for or given up on is forgotten.
    void world_opened();
    // A cell's entities, read and about to join the scene: their resting meshes woken now.
    void coming(const std::vector<world::Entity>& entities, MeshLibrary& meshes, double seconds);
    // Whether something woken is still on its way (poll hands it over, in play too).
    bool waking() const { return !m_waking.empty() || !m_fetching.empty(); }
    // How many meshes things in the scene (or cells coming) wait for.
    u32 awaited() const { return static_cast<u32>(m_waking.size() + m_fetching.size()); }

private:
    void used(const MeshLibrary::Mesh* mesh, world::EntityId by, MeshLibrary& meshes, double seconds);
    // An entity's mesh: used, or (not read yet, one of the world's) fetched.
    void needs(const std::string& path, world::EntityId by, MeshLibrary& meshes, double seconds);
    void held(const world::Scene& scene, MeshLibrary& meshes, double seconds);

    usize m_next_entity = 0;
    usize m_next_mesh = 0;
    // When each mesh was last seen used (first looked at, if never), and in which walk of the scene:
    // one rests only once two whole walks have not seen it, however long a walk takes.
    struct Seen {
        double seconds = 0.0;
        u64 pass = 0;
    };
    std::unordered_map<const MeshLibrary::Mesh*, Seen> m_seen;
    std::unordered_set<const MeshLibrary::Mesh*> m_waking;
    // The entities seen using a resting mesh (and those of cells coming with it): marked changed
    // when it is back.
    std::unordered_map<const MeshLibrary::Mesh*, std::vector<world::EntityId>> m_waiting;
    // The same for the world's meshes never read yet (opened without reading them), by path.
    std::unordered_map<std::string, std::vector<world::EntityId>> m_fetching;
    // The paths that may be fetched as a set (made again when the list changes or a world opens).
    const std::vector<std::string>* m_later = nullptr;
    usize m_later_size = 0;
    std::unordered_set<std::string> m_later_set;
    // Fetched and failed: not asked for again until a world opens (import_mesh reads it by hand).
    std::unordered_set<std::string> m_given_up;
    u64 m_loading_serial = ~u64{0}; // the library's, when m_fetching was last looked over
    u64 m_rested = 0;
    u64 m_woken = 0;
    u64 m_passes = 0;
};

} // namespace giant::editor
