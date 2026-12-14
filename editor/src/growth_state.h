// The editor's growing things: entities drawn larger (or smaller) than the
// scene has them, their size changed smoothly over seconds while the
// physics simulates (`grow`): a character growing on screen. An entity's
// size is how many times the scene's scale it is drawn at, about its
// origin (a character's feet); a spurt takes it from the size it has to
// another over its seconds, by the same share each moment (so it looks as
// fast at 100 m as at 2 m), eased in and out unless `linear`.
//
// Nothing is made again as it grows: the entity is moved in place at its
// new scale (poses(), before every other pose the scene frame knows: the
// physics', a ragdoll's, a walker's, a swing's, with its size put on top;
// kept out of the voxel world only while its size changes: changing()),
// its skin spreads light by the size it is drawn at
// (render::Material::skin_sized), a character's hair is resized as it
// hangs, its hit shapes and the capsules that shade the world round it are
// sized with it (hit_targets.h), and a character's cell stays loaded from
// as far as it is now seen (WorldStreaming::set_seen_more). A ragdoll
// keeps the size the scene has (its bones' bodies are that size), and so
// does any body of the entity's own: growing is for characters with no
// body, or one standing still. A mirror is refused (one moving has its
// cell built again each frame).
//
// View state: the scene keeps the size it was given, nothing is undone;
// game saves keep it (GameSaves). Stopping the simulation (even to start
// it again at once: PhysicsState::runs), or another scene, puts everything
// back to the scene's size. One whose entity has gone (deleted, streamed
// out, a person's given back) keeps its size for when it is back, and its
// place among the k_max_growing, until then or reset().
#pragma once

#include "giant/world/cell.h"
#include "giant/world/scene.h"

#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

class GrowthState {
public:
    using DrawnPoses = std::unordered_map<world::EntityId, world::Transform>;

    static constexpr usize k_max_growing = 256;
    static constexpr float k_least_size = 0.01f;
    static constexpr float k_most_size = 1000.0f;
    static constexpr double k_most_seconds = 3600.0;

    struct Growth {
        float size = 1.0f;    // times the scene's scale, now
        float from = 1.0f;    // a spurt: from, to, over `seconds`, `elapsed` of them gone
        float to = 1.0f;
        double seconds = 0.0; // (0: no spurt under way)
        double elapsed = 0.0;
        bool linear = false;
        bool surge = false;   // fast at first, easing out (a pulse); not kept by saves (eased as usual)
        bool growing() const { return seconds > 0.0 && elapsed < seconds; }
    };

    // The size a spurt has `elapsed` of `seconds` in (pure; a spurt of no length is at its end):
    // eased in and out, `linear`, or a `surge` (most of the way in the first third, easing out).
    static float size_at(float from, float to, double elapsed, double seconds, bool linear, bool surge = false);

    // Where one grown is kept and from how far it is seen (seen_more).
    struct Seen {
        world::CellCoord cell{};
        float metres = 0.0f;
    };

    // Grows `id` to `to` times the scene's scale over `seconds` (0: at once) from the size it
    // has now (to the scene's own at once: it is let go of, as reset; to the size it has: no spurt). Empty: done; else why not (no such entity, a cloth, a mirror, too many growing,
    // a size or a time out of range). The caller sees that the physics simulates (follow()).
    std::string grow(const world::Scene& scene, world::EntityId id, float to, double seconds, bool linear = false,
                     bool surge = false);
    // Its spurt ends at the size it has now. False: none under way.
    bool stop(world::EntityId id);
    // Back to the scene's size at once, whether or not its entity is in. False: it had not grown.
    bool reset(world::EntityId id);
    // As a game save had it (whether or not its entity is in yet; `seen`: where it was kept
    // and from how far it was seen, if the save knew), for the simulation's run `run`. False:
    // too many.
    bool restore(const world::Scene& scene, u64 run, world::EntityId id, const Growth& g, const Seen* seen = nullptr);
    // Everything back to the scene's size.
    void clear();

    // The simulation as it is now: stopped, another run of it (PhysicsState::runs: stopped and
    // started since) or another scene, everything is back to the scene's size.
    void follow(const world::Scene& scene, bool simulating, u64 run);
    // Each frame: follow(), then time moves on (`seconds` of the game's).
    void update(const world::Scene& scene, bool simulating, u64 run, double seconds);
    // Before the scene frame is built: where each is drawn, its size on top of where `under`
    // (the first that has it, else the scene) puts it; one `fallen` (a ragdoll's) has is left
    // to it, and one made a cloth or a mirror since is drawn as the scene has it.
    void place(const world::Scene& scene, std::initializer_list<const DrawnPoses*> under, const DrawnPoses* fallen);

    const DrawnPoses& poses() const { return m_poses; }
    // Those of poses() whose size is changing (a spurt under way): drawn as moving, out of the
    // voxel world, until they stand at a size.
    const std::unordered_set<world::EntityId>& changing() const { return m_changing; }
    // Drawn elsewhere, or at another size, since the last call (moved in place).
    std::vector<world::EntityId> take_moved();
    // Times the scene's scale (1: not grown).
    float size(world::EntityId id) const;
    const Growth* find(world::EntityId id) const;
    const std::map<world::EntityId, Growth>& growing() const { return m_growing; }
    // Changes whenever any size does.
    u64 serial() const { return m_serial; }

    // The cells holding something grown, and from how far each is now seen: `seen_from`
    // (WorldStreaming::seen_from: how far the scene's own size is seen from, 0 for what is no
    // character; nothing when it cannot tell) times its size, up to the next k_seen_step (so
    // it changes now and then, not every frame of a spurt), for those over `least` metres,
    // `most` at most. One whose entity is not in (its cell streamed out) keeps what it had, so
    // its cell comes back when the camera does. For WorldStreaming::set_seen_more.
    static constexpr float k_seen_step = 256.0f;
    const Seen* seen_of(world::EntityId id) const;
    using SeenFrom = std::function<std::optional<float>(const world::Entity&)>;
    const std::unordered_map<world::CellCoord, float, world::CellCoordHash>& seen_more(const world::Scene& scene,
                                                                                       const SeenFrom& seen_from,
                                                                                       float least, float most);

private:
    std::map<world::EntityId, Growth> m_growing;
    DrawnPoses m_poses;
    std::vector<world::EntityId> m_moved;
    std::unordered_set<world::EntityId> m_changing;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_serial = 0;
    std::map<world::EntityId, Seen> m_seen; // each grown one's, as last told
    std::unordered_map<world::CellCoord, float, world::CellCoordHash> m_seen_more;
};

} // namespace giant::editor
