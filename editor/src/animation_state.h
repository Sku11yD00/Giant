// The editor's animation: skinned mesh entities playing their clips.
//
// An entity whose mesh is a skinned file (MeshLibrary::Mesh::skinned) and
// that has a clip to play (its saved Entity::animation, or one played by
// command) is animated: it gets its own copy of the character in the
// renderer (render::Renderer::add_skinned_copy), posed as time moves it, which
// it draws instead of the file's shared rest-pose mesh once the copy is
// loaded. Copies of one file share its geometry in the renderer: what the
// library sent with the import (MeshLibrary::Mesh::skin_sources; where the
// renderer refused that, the first copy uploads it and the rest share it). At most
// max_animated (k_max_animated) are animated at once: those animating
// keep their place, and a free one goes to the lowest id waiting; the rest
// stand frozen in the rest pose (as do skinned entities with nothing to
// play, or whose saved clip the file does not have). Copies are made a few
// a frame (each has buffers of its own to make), so loading a scene full of characters
// never stalls one frame.
//
// View state, as the physics' play button: what plays by command
// (play_animation, blend_animations) and where each clip is in time are
// not saved or undoable (a command's play lasts until set_animation, the
// entity hidden or drawing another file, or a new scene); the scene keeps
// only each entity's own clip, speed and loop (set_animation), which it
// starts playing again whenever that changes. Time moves on by the frame's time unless paused (step_animation
// moves it by hand); a clip started this frame starts at its start. Poses
// are worked out on worker threads and handed to the renderer on the main
// thread, only when they changed (a pose the same as the last one sent is
// not sent: it would redraw the shadows under it), and how often by size on
// screen (animation LOD: pose_interval, within poses_per_frame).
//
// Motion matching. An entity whose saved animation names clips to be
// `matched` among is posed by a matcher (anim/matcher.h) instead: it plays
// whichever of them fits the way it is going (its goal, set each frame by
// whoever moves it; none set: standing). The clips' database is built once
// per file and list of clips, on a worker of its own (never the main
// thread), and shared by every entity of that file and list; until it is
// built, or when the file cannot be matched (Motion::problem), the saved
// `clip` plays as ever (one with no such clip then animates no more: it
// stands in its rest pose and takes no place). A command's play takes over
// (a cut: nothing fades between the matcher and a clip). The matcher is
// moved on when the entity is posed (so by animation LOD, on the pose
// workers): a far crowd searches four times a second each, not every
// frame; at most a second at once (a longer step_animation moves a matched
// entity on by one). Entities come to matching a few a frame
// (matches_per_frame), so a crowd whose database arrives is not all posed
// and searched on one frame. Morph weights rest while matching (the
// matched clips' morph channels do not play).
#pragma once

#include "jiggle.h"
#include "lip_shapes.h"
#include "mesh_library.h"

#include "giant/anim/matcher.h"
#include "giant/anim/player.h"
#include "giant/anim/kick.h"
#include "giant/anim/reach.h"
#include "giant/core/jobs.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

class AnimationState {
public:
    static constexpr usize k_max_animated = 4096;
    usize max_animated = k_max_animated; // (tests lower it)
    // Animation LOD: how often a character is posed, by its size on screen
    // (pixels of its pose sphere's radius): every frame near, down to four
    // times a second far. Time still moves on every frame; only working out
    // and sending the pose waits.
    static double pose_interval(float pixels);
    // Poses worked out per frame for characters posed less than every
    // frame (most overdue first, a quarter of it kept for them however
    // many are posed every frame); those posed every frame, and poses a
    // command or a (re)start asks for, always go.
    u32 poses_per_frame = 256;
    // The view whose screen sizes decide (each frame, before update). Never
    // set (tests): every character is posed every frame.
    void set_view(const render::View& view, u32 height_pixels);
    // Where those grown are drawn (GrowthState::poses; null: none): their sizes on screen go by it.
    const std::unordered_map<world::EntityId, world::Transform>* grown = nullptr;
    // How many times as fast as the game's time each one's clips and matching play (one grown
    // moves slower: WalkerState::tempo); not set: all at 1. Asked once a frame for each.
    std::function<float(world::EntityId)> tempo_of;

    // Without a renderer (tests) poses are worked out but drawn by nothing.
    explicit AnimationState(render::Renderer* renderer);
    ~AnimationState(); // the copies leave the renderer
    AnimationState(const AnimationState&) = delete;
    AnimationState& operator=(const AnimationState&) = delete;

    // Each frame, with what the scene changed since the last call (the
    // scene frame's changes for the animation): finds the entities to
    // animate, makes copies (at most copies_per_frame), moves time on by
    // `seconds` unless paused and poses what changed.
    void update(const world::Scene& scene, const MeshLibrary& meshes, const world::SceneChanges& changed,
                double seconds);
    u32 copies_per_frame = 4;

    bool paused() const { return m_paused; }
    void set_paused(bool paused) { m_paused = paused; }
    // Moves every animated entity's time on by `seconds` now (paused or
    // not), and poses them.
    void step(double seconds);
    // The scene's changes followed now, as update would (copies made, poses
    // worked out), without moving time on: a command's edit, or what the
    // scene has not handed out yet, before the scene frame is built (so no
    // frame draws an entity with a copy it should no longer have).
    void follow_now(const world::Scene& scene, const MeshLibrary& meshes, const world::SceneChanges& changed);
    // The entity's saved animation started over now, whatever a command
    // played (set_animation, even when the value saved is the same).
    void restart_saved(const world::Scene& scene, world::EntityId id);
    // A clip `play` began, ended by whoever began it (a crossing's clip, link_clips.h): the
    // entity's saved animation shows again as restart_saved's, but morphs a command holds stay
    // held and a face goes on speaking (it keeps its place by command while either lasts).
    void end_play(const world::Scene& scene, world::EntityId id);
    // How many times as fast as the clock the entity's clips play (tempo_of, as advance bounds
    // it: one grown plays slower); 1 when not told.
    float tempo(world::EntityId id) const;

    // By command. Each makes the entity animated now if it can be (the
    // copy made at once), and returns an error otherwise: no such entity,
    // not a skinned mesh, no such clip, or max_animated animated already.
    // Plays `clip` from `start` seconds (negative: from its start, or its
    // end when playing once backwards), fading from what showed over
    // `blend_seconds`, at `speed`; until the entity's saved animation is set,
    // the entity is hidden or draws another file (or the file is imported
    // again), or the scene is replaced. Both pose it at once.
    std::string play(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, const std::string& clip,
                     float blend_seconds, bool loop, float speed, float start);
    // Whether `play` could play `clip` on the entity (asked without making
    // anything, or a text of why not): its file is not read yet or it
    // draws none (not_ready), or the file has no such clip.
    enum class Playable : u8 { yes, not_ready, no_clip };
    static Playable playable(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, const std::string& clip);
    // Holds clips `a` and `b` blended by `weight` (0 all a), b's time
    // following a's when `sync`.
    std::string blend(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, const std::string& a,
                      const std::string& b, float weight, bool sync);
    // Holds morph targets of the entity's file at weights of its own, over
    // what its clips and rest weights give (a face held smiling while it
    // walks): by name, a weight (within +-k_max_morph_set) or released
    // (nullopt); `release_all` releases every one first. View state, as
    // play: it lasts as long as a command's play would.
    static constexpr float k_max_morph_set = 10.0f;
    std::string set_morphs(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                           std::span<const std::pair<std::string, std::optional<float>>> weights, bool release_all);

    // Soft parts swelled over the pose (a growth pulse: breasts and thighs filling out, then
    // settling): each named joint's scale times its factor (1: as posed; within 0.25 to 4),
    // whatever plays or holds it but a pose held from outside. Joints its file has none of are
    // passed over (another rig has other joints); none: as posed. (Names are looked up again only
    // when their storage or the rig changes: give names that last, as GrowthPulses::swell_joints'.)
    // Only on one animated now
    // (false: not); posed again at once when it changed. View state.
    bool set_swell(world::EntityId id, std::span<const std::pair<std::string_view, float>> swell);
    static constexpr u32 k_no_swell_morph = 0xFFFFFFFFu;
    // A throb through its soft parts (a growth pulse: jiggle.h's JiggleKick, added to any not yet
    // sprung), swinging them from its next pose; near ones only (those that jiggle). Only on one
    // animated now (false: not). View state.
    bool kick_jiggle(world::EntityId id, JiggleKick kick);

    // Its lips move with a line being said (audio::LipSync, from its start,
    // `rate` times as fast: its voice's rate), the mouth shapes laid over its
    // morph weights (lip_shapes.h) until the line ends; a new line replaces
    // it. A face with no mouth shapes of either set turns its jaw joint open
    // instead (find_jaw), over its clip's pose. Made animated now if it can
    // be, as set_morphs. An error (and nothing changes) if it has neither
    // mouth shapes nor a jaw; `rig`: what was found. View state, as play.
    std::string speak(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                      std::shared_ptr<const audio::LipSync> sync, float rate, LipRig* rig = nullptr);
    bool speaking(world::EntityId id) const;
    void stop_speech(); // every face's (stop_sounds)

    // A pose from outside held on the entity (a ragdoll's bones) instead
    // of what its clips or its matcher give: `hold_pose` makes it animated
    // now if it can be (as play: its copy made; an error otherwise) and
    // holds the pose it shows; `set_held_pose` gives each joint's model
    // matrix from then on (false: not held, or not one a joint), posed when
    // due as any other (only when it changed), and with `drawn_at` where
    // the entity's origin is drawn now (its size on screen is told from
    // there, not from where the scene has it); `release_pose` gives it
    // back to its clips (a cut; or, given `from`, each joint's model matrix
    // to begin at, and `fade` seconds over 0: faded from that pose into
    // what its clips or its matcher give, joint by joint, as one getting up
    // from where it lay), or lets its place go when it has nothing
    // to play (no fade then: it stands at rest). Its clips' time moves on underneath (a matcher waits where it
    // was). View state: held until
    // released, the entity hidden or drawing another file, or a new scene.
    std::string hold_pose(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id);
    bool set_held_pose(world::EntityId id, std::span<const Mat4> model, const DVec3* drawn_at = nullptr);
    void release_pose(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                      std::span<const Mat4> from = {}, float fade = 0.0f);
    bool holds_pose(world::EntityId id) const { return m_held.contains(id); }

    // A reach laid over what the entity's clips or its matcher give (anim/reach.h: a hand
    // offered, someone held before its chest): `set_reach` makes it animated now if it can be
    // (as play; an error otherwise, or for joints that are not its skeleton's) and bends each
    // pose worked out from then on toward the goal, posed again the next update whenever the
    // goal is another (every frame while it moves, whatever its size on screen); `clear_reach`
    // ends it (a cut: whoever reaches brings its weight to none first), its place let go when it
    // has nothing to play. A pose held from outside shows instead while it is held. View state:
    // until cleared, the entity hidden or drawing another file, or a new scene (reaches() tells).
    std::string set_reach(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                          const anim::ReachJoints& joints, const anim::ReachGoal& goal);
    void clear_reach(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id);
    bool reaches(world::EntityId id) const { return m_reaching.contains(id); }
    // A kick laid over that (anim/kick.h), as set_reach is: over a reach, if it has one.
    std::string set_kick(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, const anim::ReachJoints& joints,
                         const anim::KickBuild& build, const anim::KickGoal& goal);
    void clear_kick(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id);
    bool kicks(world::EntityId id) const { return m_kicking.contains(id); }
    // The skinned file the entity draws now (null: none, hidden, or not read yet).
    static std::shared_ptr<const MeshLibrary::Skinned> skinned_of(const world::Scene& scene, const MeshLibrary& meshes,
                                                                  world::EntityId id);

    // How a matched entity is being moved, in its own space: metres a
    // second across (+x) and along (+z) its facing, and how far it will
    // have turned (radians about +y, +z toward +x) over the next second.
    // (Its mover does not wait for its clips: they catch up with it.)
    struct MotionGoal {
        float across = 0.0f;
        float along = 0.0f;
        float turn = 0.0f;
    };
    // For the next update (each frame, before it); one not set that frame
    // stands. Numbers that are none count as 0; an entity not animated
    // takes none.
    void set_goal(world::EntityId id, const MotionGoal& goal);
    // A walker's goal: its velocity in the world (as steered) seen from
    // where it faces (`yaw` radians about +y, from +z toward +x).
    static MotionGoal goal_of(const Vec3& velocity, float yaw);
    u32 matches_per_frame = 16;
    // Waits for the databases being built, held or not (tests; a frame never does).
    void finish_motions();
    // Builds wait until let go again (tests: what shows meanwhile).
    void hold_builds(bool hold) { m_hold->store(hold, std::memory_order_release); }
    // Why `e`'s file cannot be matched among its clips, once that is known (else empty).
    std::string motion_problem(const world::Entity& e, const MeshLibrary& meshes) const;
    usize motions() const { return m_motions.size(); } // databases held (built or building)

    // A skinned file's clips as a motion database, shared by the entities matched among them.
    struct Motion {
        std::shared_ptr<const MeshLibrary::Skinned> skinned;
        std::vector<std::string> names; // as the entities' `matched` has them
        std::atomic<bool> ready{false};
        // The build's, read once ready:
        anim::MotionDatabase db;
        std::string problem;              // why the file cannot be matched (empty: it can)
        std::vector<std::string> missing; // names the file has no clip for (left out)
        // The main thread's:
        u32 users = 0;
        bool reported = false;
    };

    struct Animated {
        world::EntityId id = 0;
        const MeshLibrary::Mesh* mesh = nullptr;
        std::shared_ptr<const MeshLibrary::Skinned> skinned; // as copied
        render::MeshId copy = render::k_no_mesh;
        // A file drawn in parts (MeshLibrary::Mesh::parts): `copy` is its
        // first part's, these the rest's in order, all given the one pose.
        std::vector<render::MeshId> part_copies;
        anim::AnimationPlayer player;
        world::EntityAnimation saved; // the entity's own, as last started
        bool by_command = false;      // playing what a command said, not `saved`
        // Worked out on a worker thread.
        anim::PoseScratch scratch;
        std::vector<anim::JointTransform> local;
        std::vector<Mat4> model;
        std::vector<Mat4> skin;
        std::vector<Mat4> unswelled;                // its pose without a growth pulse's swell (swelling: the springs follow it)
        std::vector<anim::JointTransform> unswelled_local; // (scratch)
        // How it was moving: the pose worked out before `model`, and the
        // seconds between the two (0: none, or a cut between them: a clip
        // started, the matcher taking over), and the seconds since `model`
        // was worked out (one long still was last moving long ago). What
        // a ragdoll's bones start with.
        std::vector<Mat4> before;
        double moved_seconds = 0.0;
        double since_model = 0.0;
        bool cut = true; // the next pose does not follow from the last
        geometry::Sphere bounds;
        bool dirty = true;     // its pose must be worked out again now
        bool changed = false;  // time moved it since its last pose (posed when due)
        double since_pose = 0.0; // seconds since its pose was last worked out
        double interval = 0.0;   // seconds between poses, by its size on screen
        float pixels = 0.0f;     // its size on screen (pose sphere radius), last update
        bool posed = false;    // at least once
        bool drawn = false;    // its copy drawn (loaded, posed), in copies()
        bool fresh = true;     // (re)started this update: time moves on from the next
        std::vector<Mat4> sent; // the pose last handed to the renderer
        geometry::Sphere sent_bounds;
        // Morph weights (one per target of the file; none without):
        // worked out with the pose, those held by set_morphs over them.
        std::vector<float> morphs;
        std::vector<float> held;      // set_morphs' weights
        std::vector<u8> holding;      // per target: held
        std::vector<float> sent_morphs;
        // The entity's own shapes and jiggle (world::EntityCharacter, saved with the scene): per
        // target, a weight over its clips' (under a command's and a said line's).
        world::EntityCharacter character;
        std::vector<float> shape;
        std::vector<u8> shaped; // per target: has one
        // A line being said (speak): its lip sync, how far into it (its
        // sound's time) and how fast that moves; the face's mouth shapes
        // (found at its first line).
        std::shared_ptr<const audio::LipSync> speech;
        double speech_seconds = 0.0;
        float speech_rate = 1.0f;
        std::vector<LipShape> lips;
        LipJaw jaw; // (rig jaw: no mouth shapes)
        // Character Creator's mouth-opening morphs (cc_jaw_morphs), found at its first pose, and
        // its jaw joint they turn (by this pose's weights).
        bool cc_jaw_found = false;
        LipJaw cc_jaw;
        std::vector<std::pair<u32, float>> cc_jaw_morphs;
        LipRig rig = LipRig::none;
        bool lips_found = false;
        // Matching: its clips' database (building, or built), the matcher
        // posing it once that is ready (and no command plays), where it
        // should be going and the time the matcher is yet to be moved on.
        std::shared_ptr<Motion> motion;
        bool matching = false;
        anim::MotionMatcher matcher;
        MotionGoal goal;
        std::array<float, 2> going{}; // its goal's velocity (across, along), eased: what the way ahead eases on from
        bool goal_set = false; // since the last frame's update
        double match_seconds = 0.0;
        // A pose held from outside (hold_pose): `given` shows instead.
        bool held_pose = false;
        std::vector<Mat4> given;
        std::optional<DVec3> drawn_at; // where its origin is drawn while held, when told
        // Joints swelled over its pose (set_swell): joint, factor; and the names last looked up
        // in its rig (k_no_joint: none such), kept while it draws the same file and is asked
        // for the same names (so a swell that changes each frame looks nothing up).
        std::vector<std::pair<u32, float>> swell;
        const void* swell_rig = nullptr;
        std::vector<std::string_view> swell_names;
        std::vector<u32> swell_found;
        std::vector<u32> swell_morph_found; // per name, its swell morph (geometry::add_swell_morphs) or k_no_morph
        std::vector<std::pair<u32, float>> swell_morphs; // morph, weight: over its pose's (set_swell)
        // A reach over its pose (set_reach).
        bool reaching = false;
        anim::ReachJoints reach_joints;
        anim::ReachGoal reach;
        // A kick over it (set_kick).
        bool kicking = false;
        anim::ReachJoints kick_joints;
        anim::KickBuild kick_build;
        anim::KickGoal kick;
        // Let go with a fade (release_pose): the pose it fades from, joint
        // by joint in its parent's space, and the seconds left of how many.
        std::vector<anim::JointTransform> rise_from;
        float rise_left = 0.0f;
        float rise_seconds = 0.0f;
        // Jiggle (jiggle.h): its soft joints (found at its first pose), how each springs, where
        // the body is drawn (lod, each frame) and the seconds since it last sprang.
        bool jiggles_found = false;
        std::vector<JiggleJoint> jiggles;
        std::vector<JiggleState> jiggle;
        std::vector<JiggleState> soft; // its soft parts' (Skinned::soft_parts)
        bool jiggling = false;         // a spring still out at its last pose: posed again
        world::Transform at{};
        double jiggle_seconds = 0.0;
        JiggleKick jiggle_kick{}; // kick_jiggle's, for its next pose
        float jiggle_tempo = 0.0f; // (0: by its size alone, until advanced) how fast its motion plays (tempo_of x its clip's speed): its springs keep up
        u64 poses = 0;         // handed to the renderer
        u64 pose_serial = 0;   // when it last changed (as skinned()'s serials: never the same twice)
    };
    // The animated entity, or null (frozen, or not animated at all).
    const Animated* find(world::EntityId id) const;
    // Every animated entity, by id (footprints look for feet coming down near the camera).
    const std::map<world::EntityId, std::unique_ptr<Animated>>& all() const { return m_animated; }
    // What draws each animated entity instead of its file's mesh (the
    // scene frame's skinned meshes); and which to draw again (taken by the frame).
    const std::unordered_map<world::EntityId, render::MeshId>& copies() const { return m_copies; }
    // Of those, the ones drawn in parts: their other parts' copies, in order.
    const std::unordered_map<world::EntityId, std::vector<render::MeshId>>& part_copies() const { return m_part_copies; }
    std::vector<world::EntityId> take_redraw();

    usize animated() const { return m_animated.size(); }
    // Every visible entity drawing a skinned file (animated, frozen or with
    // nothing to play), with a serial that changes whenever it does (its
    // transform, its file): what hit shapes follow.
    const std::unordered_map<world::EntityId, u64>& skinned() const { return m_skinned; }
    // Moves on whenever skinned() or a pose_serial does (nothing changed: the same).
    u64 serial() const { return m_serial; }
    // Moves on only when skinned() changes or a pose is held or let go (not with each pose).
    u64 followed() const { return m_followed; }
    // Whether copies are drawn (a renderer): an animated entity shows its
    // pose once `drawn`, the file's rest pose until then.
    bool draws() const { return m_renderer != nullptr; }
    // Entities that would animate past the limit (standing in the rest pose).
    usize frozen() const;
    usize waiting() const; // to be copied (within the limit), a few a frame
    u64 poses() const { return m_poses; } // handed to the renderer, ever
    u32 posed_last() const { return m_posed_last; }   // worked out by the last frame's update
    u32 overdue() const { return m_overdue; }         // due but left for a later frame (the budget)
    // Why the renderer refused the entity's copy (empty: it did not); not
    // tried again until the entity or its file changes.
    std::string refused(world::EntityId id) const;
    // Matched entities' state: "" (not matched at all), "building" (its
    // database), "ready" (built: it comes to matching within a few
    // frames), "matching", "command" (a command plays meanwhile) or
    // "problem" (the file cannot be matched: Motion::problem).
    static const char* motion_state(const Animated& a);
    // Whether the entity draws skin with relief on `mesh` (a skinned file): its own look
    // (the first part's, or the whole file's) or any other part's, the entity's PartLook
    // or the file's; as the renderer takes skin for relief (one-sided, not cut out, not
    // glass). Skin relief refines only a skinned mesh's posed copy (the file's rest-pose
    // mesh has no relief words: architecture.md, "Skin relief"), so such an entity is
    // animated even with nothing to play while relief can reach it (relief_wanted):
    // posed once, in its rest pose.
    static bool draws_skin_relief(const world::Entity& e, const MeshLibrary::Mesh& mesh);
    // The soft parts' jiggle (jiggle.h; get_jiggle, set_jiggle): view state, not saved. What a
    // character has of its own (world::EntityCharacter) goes over it, but off here is off for all.
    JiggleSettings jiggle_settings;
    static JiggleSettings jiggle_of(const JiggleSettings& all, const world::EntityCharacter& own);
    // Whether skin relief runs (RenderSettings::skin_relief, with GPU culling): set each
    // frame before update, as main does. Off, no one is posed for relief alone.
    bool skin_relief = true;
    // A character with skin relief and nothing to play is posed for it only near: from when
    // its rest sphere's radius (Skinned::rest_radius, round its origin, at the size it is
    // drawn) reaches k_relief_near_pixels on screen until it is under k_relief_far_pixels
    // (between them it keeps what it had, so it does not flip from frame to frame). Further,
    // it stands in the file's mesh (which the far field and voxel GI bounce take too).
    // Never set_view (tests): near.
    static constexpr float k_relief_near_pixels = 150.0f;
    static constexpr float k_relief_far_pixels = 100.0f;
    // Whether the entity is wanted for its skin's relief now (draws_skin_relief, visible,
    // relief on and near). Those with something to play come first for places: one only
    // posed for relief gives its place up to one of them (max_animated).
    bool relief_wanted(world::EntityId id) const;
    // Whether the entity has something to play or shapes of its own to wear (animating or not).
    bool would_play(const world::Entity& e, const MeshLibrary& meshes) const { return plays(e, meshes); }

private:
    // The skinned file an entity draws, or null.
    static const MeshLibrary::Mesh* skinned_mesh(const world::Entity& e, const MeshLibrary& meshes);
    // Whether the entity has something to play (a skinned mesh with a clip, matching, or
    // a command's play, held pose or reach).
    bool plays(const world::Entity& e, const MeshLibrary& meshes) const;
    // Whether the entity should animate now: plays, or its skin's relief (relief_wanted).
    bool wants(const world::Entity& e, const MeshLibrary& meshes) const;
    // Whether it has a shape of its own off its rest weight (what plays() asks of the entity).
    static bool wears_shapes(const Animated& a);
    // Takes the entity's own shapes and jiggle (posed again if they changed).
    static void take_character(Animated& a, const world::EntityCharacter& character);
    // Wanted (m_wanted) if it wants to be, else let go of (its copy dropped).
    void want_or_stop(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id);
    // Its size on screen: pixels of a sphere's radius `r` at `centre` (the view's).
    float pixels_at(const DVec3& centre, double r) const;
    // Where the entity is drawn (one grown: by `grown`).
    const world::Transform& drawn_transform(const world::Entity& e) const;
    // Whether it is near enough for relief, having been (`was`) or not.
    bool relief_near(const world::Entity& e, const MeshLibrary::Mesh& mesh, bool was) const;
    // Each frame: those with relief skin wanted or let go of as the view and skin_relief have them.
    void follow_relief(const world::Scene& scene, const MeshLibrary& meshes);
    // `changed`: the entity itself changed (a refusal is tried again).
    void follow(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, bool changed);
    void follow_all(const world::Scene& scene, const MeshLibrary& meshes);
    // The entity animated now (its copy made); null when it cannot be.
    Animated* start(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id, std::string& error);
    void stop(world::EntityId id);
    // The saved animation started over, fading over `fade` seconds (the
    // rest pose when it has none).
    // Its database goes with it: found (or its build begun) for the saved
    // `matched`, the old one let go.
    void play_saved(Animated& a, float fade);
    void release_motion(Animated& a);
    // Each animated entity matching or not, as its database and commands have it now.
    void match();
    // Where a clip starts: its end when played once backwards.
    static float start_of(const anim::Clip& clip, bool loop, float speed);
    // Animated now (started if not yet), for a command.
    Animated* animate_now(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                          std::string& error);
    void fill(const world::Scene& scene, const MeshLibrary& meshes);
    void advance_speech(double seconds);
    void advance(double seconds);
    void lod(const world::Scene& scene); // each one's screen size and pose interval
    // The frame's update (by_frame), or follow_now (seconds 0).
    void run(const world::Scene& scene, const MeshLibrary& meshes, const world::SceneChanges& changed,
             double seconds, bool by_frame);
    // Which timed poses (those posed less than every frame) go: none (a
    // command, follow_now: only what is asked for now), those due (a frame
    // that moved time on), or all that moved since their last pose, budget
    // allowing (a frame where time stood still: paused, a menu open).
    enum class Timed : u8 { none, frame, still };
    void pose(Timed timed);

    render::Renderer* m_renderer;
    JobSystem m_jobs;
    // Databases are built on a worker of their own: the pose jobs' pool is
    // waited on by the main thread, which would then run a build itself.
    WaitGroup m_building;
    JobSystem m_build_jobs;
    // (One that cannot be matched is kept after its last entity, until a
    // new scene: it is not built again each time one asks.)
    std::map<std::pair<const MeshLibrary::Skinned*, std::vector<std::string>>, std::shared_ptr<Motion>> m_motions;
    std::shared_ptr<std::atomic<bool>> m_hold = std::make_shared<std::atomic<bool>>(false);
    std::vector<world::EntityId> m_unmatched; // scratch
    std::set<world::EntityId> m_wanted;   // would animate (lowest ids get to)
    std::set<world::EntityId> m_commanded; // playing by command (kept wanted)
    std::set<world::EntityId> m_held;      // posed from outside (kept wanted)
    std::set<world::EntityId> m_reaching;  // reaching (kept wanted)
    std::set<world::EntityId> m_kicking;   // kicking (kept wanted)
    // Visible entities drawing skin with relief on a skinned file (draws_skin_relief): near
    // (relief_near, as last told) and wanted for it (relief_wanted).
    struct ReliefSkin {
        bool near = false;
        bool wanted = false;
    };
    std::unordered_map<world::EntityId, ReliefSkin> m_relief;
    std::vector<world::EntityId> m_relief_scratch;
    std::map<world::EntityId, std::unique_ptr<Animated>> m_animated;
    std::unordered_map<world::EntityId, render::MeshId> m_copies;
    // Per skinned file (as copied), its live copies in the renderer: without
    // the library's source, a new one shares their geometry.
    std::unordered_map<const geometry::SkinnedClusterMesh*, std::vector<render::MeshId>> m_copies_of;
    std::unordered_map<world::EntityId, std::vector<render::MeshId>> m_part_copies;
    // A copy of `clusters` in the renderer (k_no_mesh: refused), and one let go.
    render::MeshId make_copy(const geometry::SkinnedClusterMesh& clusters, u32 joints, render::MeshId source);
    void drop_copy(const geometry::SkinnedClusterMesh& clusters, render::MeshId copy);
    void drop_copies(Animated& a);
    std::vector<world::EntityId> m_redraw;
    std::vector<std::pair<u32, float>> m_swell_scratch; // set_swell's
    std::vector<std::pair<u32, float>> m_swell_morph_scratch;
    std::vector<Animated*> m_work; // scratch
    std::vector<Animated*> m_due;  // scratch
    bool m_view_set = false;
    DVec3 m_eye{};
    float m_pixels_per_unit = 0.0f;
    u32 m_posed_last = 0;
    u32 m_overdue = 0;
    struct Refusal {
        std::shared_ptr<const MeshLibrary::Skinned> skinned; // the file refused
        std::string error;
    };
    std::unordered_map<world::EntityId, Refusal> m_refused;
    std::unordered_map<world::EntityId, u64> m_skinned;
    u64 m_serial = 0;              // skinned() and pose_serial
    u64 m_followed = 0;            // skinned() and held poses (followed())
    u64 m_scene = 0;               // identity as last followed
    u64 m_meshes_version = ~u64{0};
    bool m_paused = false;
    u64 m_poses = 0;
};

} // namespace giant::editor
