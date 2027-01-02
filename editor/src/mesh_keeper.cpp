#include "mesh_keeper.h"

#include <algorithm>

namespace giant::editor {

MeshKeeper::Stats MeshKeeper::stats(const MeshLibrary& meshes) const {
    Stats s;
    s.resting = meshes.resting();
    s.waking = static_cast<u32>(m_waking.size());
    s.rested = m_rested;
    s.woken = m_woken;
    s.passes = m_passes;
    return s;
}

void MeshKeeper::used(const MeshLibrary::Mesh* mesh, world::EntityId by, MeshLibrary& meshes, double seconds) {
    if (mesh == nullptr) return;
    m_seen[mesh] = {seconds, m_passes};
    if (!mesh->resting) return;
    if (by != 0) {
        std::vector<world::EntityId>& ids = m_waiting[mesh];
        if (std::find(ids.begin(), ids.end(), by) == ids.end()) ids.push_back(by);
    }
    if (!m_waking.contains(mesh) && meshes.wake(*mesh)) {
        m_waking.insert(mesh);
        ++m_woken;
    }
}

void MeshKeeper::needs(const std::string& path, world::EntityId by, MeshLibrary& meshes, double seconds) {
    if (const MeshLibrary::Mesh* m = meshes.find_normalized(path)) {
        used(m, by, meshes, seconds);
        return;
    }
    if (!m_later_set.contains(path) || m_given_up.contains(path)) return; // (not read later: whoever placed it reads it)
    const auto [at, first] = m_fetching.try_emplace(path);
    if (by != 0 && std::find(at->second.begin(), at->second.end(), by) == at->second.end()) at->second.push_back(by);
    if (first && !meshes.fetch(path)) { // (failed before: drawn as a missing mesh)
        m_fetching.erase(at);
        m_given_up.insert(path);
    }
}

void MeshKeeper::held(const world::Scene& scene, MeshLibrary& meshes, double seconds) {
    const auto hold = [&](const std::string& path) {
        if (!path.empty()) used(meshes.find(path), 0, meshes, seconds);
    };
    for (const world::Kit& kit : scene.kits) {
        world::each_piece(kit, [&](const world::KitPiece& p) {
            if (p.shape == world::Shape::mesh) hold(p.mesh);
        });
    }
    for (const world::Prefab& prefab : scene.prefabs) {
        for (const world::Entity& part : prefab.parts) {
            if (part.shape == world::Shape::mesh) hold(part.mesh);
        }
    }
    for (const world::ScatterLayer& layer : scene.scatter) {
        for (const world::ScatterItem& item : layer.items) {
            if (item.shape == world::Shape::mesh) hold(item.mesh);
        }
    }
    for (const world::PersonLook& look : scene.person_looks) hold(look.mesh);
}

void MeshKeeper::coming(const std::vector<world::Entity>& entities, MeshLibrary& meshes, double seconds) {
    for (const world::Entity& e : entities) {
        if (e.shape == world::Shape::mesh && e.person == 0) needs(e.mesh, e.id, meshes, seconds);
    }
}

void MeshKeeper::world_opened() {
    m_later = nullptr;
    m_later_size = 0;
    m_later_set.clear();
    m_given_up.clear();
    m_fetching.clear(); // (its entities were the last scene's)
}

void MeshKeeper::update(world::Scene& scene, const std::vector<std::string>* world_meshes, MeshLibrary& meshes, double seconds,
                        const std::vector<std::string>* later) {
    // Back: what waited for them is drawn and made solid anew (those alone, not the whole scene).
    for (const MeshLibrary::Mesh* back : meshes.take_woken()) {
        if (const auto it = m_waiting.find(back); it != m_waiting.end()) {
            for (const world::EntityId id : it->second) (void)scene.modify(id); // (one gone meanwhile: nothing)
            m_waiting.erase(it);
        }
        if (const auto it = m_fetching.find(back->path); it != m_fetching.end()) {
            for (const world::EntityId id : it->second) (void)scene.modify(id);
            m_fetching.erase(it);
        }
    }
    // Fetched and there (handed over moving the version: drawn anew all the same), failed, or
    // dropped: looked over only when the library's reads changed.
    if (meshes.loading_serial() != m_loading_serial) {
        m_loading_serial = meshes.loading_serial();
        std::erase_if(m_fetching, [&](const auto& f) {
            if (meshes.find_normalized(f.first) != nullptr) return true;
            if (meshes.is_loading(f.first)) return false;
            if (meshes.failed(f.first)) m_given_up.insert(f.first);
            return true; // (dropped unread, say read ahead and forgotten: the walk asks again)
        });
    }
    const std::vector<std::string>* const fetched = later != nullptr || world_meshes == nullptr ? later : world_meshes;
    if (fetched != m_later || (fetched != nullptr && fetched->size() != m_later_size)) {
        m_later = fetched;
        m_later_size = fetched != nullptr ? fetched->size() : 0;
        m_later_set.clear();
        if (fetched != nullptr) m_later_set.insert(fetched->begin(), fetched->end());
    }
    // Woken and handed over (or given up): no longer on their way.
    std::erase_if(m_waking, [&](const MeshLibrary::Mesh* m) { return !m->resting || !meshes.is_loading(m->path); });
    std::erase_if(m_waiting, [&](const auto& w) { return !w.first->resting && !m_waking.contains(w.first); });
    // With no world to keep, nothing rests: nothing to walk for (a mesh resting from a world closed
    // since wakes when used: load, load_later and cells' files).
    if (world_meshes == nullptr || world_meshes->empty()) {
        m_next_entity = 0;
        return;
    }
    // What the scene uses: a slice of its entities, and what it holds for as long as it names it
    // once a whole walk (the walk then starts again from the first).
    const std::vector<world::Entity>& entities = scene.entities();
    if (m_next_entity >= entities.size()) {
        m_next_entity = 0;
        ++m_passes;
        held(scene, meshes, seconds);
    }
    const usize end = std::min(entities.size(), m_next_entity + std::max<u32>(1, settings.entities_per_frame));
    for (; m_next_entity < end; ++m_next_entity) {
        const world::Entity& e = entities[m_next_entity];
        if (e.shape == world::Shape::mesh && e.person == 0) needs(e.mesh, e.id, meshes, seconds);
    }
    if (!settings.on) return;
    // The world's list, a slice a frame: what nothing used for rest_seconds, and two whole walks, rests.
    u32 rests = 0;
    const usize count = std::min<usize>(world_meshes->size(), std::max<u32>(1, settings.meshes_per_frame));
    for (usize k = 0; k < count; ++k) {
        if (m_next_mesh >= world_meshes->size()) m_next_mesh = 0;
        const MeshLibrary::Mesh* m = meshes.find_normalized((*world_meshes)[m_next_mesh++]);
        if (m == nullptr || m->resting) continue;
        const auto [at, first] = m_seen.try_emplace(m, Seen{seconds, m_passes}); // (first looked at now: its time starts)
        if (first || seconds - at->second.seconds < settings.rest_seconds || m_passes < at->second.pass + 2 ||
            rests >= settings.rests_per_frame) {
            continue;
        }
        if (meshes.rest(*m)) {
            ++rests;
            ++m_rested;
        }
    }
}

} // namespace giant::editor
