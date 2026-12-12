// Motion matching's database: joints found by name, loops told from
// one-off clips, each frame's numbers (feet, velocities, the way ahead) in
// the character's space, loops going round (turning ones too), and the
// search against checking every frame.
#include "giant/anim/motion.h"

#include "motion_test_clips.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::anim;
using namespace giant::anim::testing;

namespace {

// Checking every startable frame.
MotionMatch slow_search(const MotionDatabase& db, const MotionFeatures& query, float pose = 1.0f) {
    MotionMatch best;
    for (const MotionRange& r : db.ranges) {
        for (u32 f = r.first; f < r.first + r.startable; ++f) {
            const float cost = motion_cost(db, f, query, pose);
            if (cost < best.cost) best = {f, cost};
        }
    }
    return best;
}

} // namespace

GIANT_TEST("motion: the hips and feet are found by the usual names, whatever the prefix and case") {
    const MotionJoints plain = find_motion_joints(biped());
    GIANT_CHECK(plain.found());
    GIANT_CHECK(plain.hips == 0 && plain.left_foot == 1 && plain.right_foot == 2);

    const MotionJoints mixamo =
        find_motion_joints(biped("mixamorig:Hips", "mixamorig:LeftFoot", "mixamorig:RightFoot"));
    GIANT_CHECK(mixamo == plain);
    GIANT_CHECK(find_motion_joints(biped("pelvis", "foot_l", "foot_r")) == plain);
    GIANT_CHECK(find_motion_joints(biped("Armature|PELVIS", "L_Foot", "R_Foot")) == plain);

    const MotionJoints none = find_motion_joints(biped("spine", "LeftFoot", "hand_r"));
    GIANT_CHECK(!none.found());
    GIANT_CHECK(none.hips == k_no_joint && none.left_foot == 1 && none.right_foot == k_no_joint);
    GIANT_CHECK(!find_motion_joints(Skeleton{}).found());
}

GIANT_TEST("motion: Character Creator's hips and feet are found by their CC_Base names") {
    // As Character Creator 5 exports a rig: a root bone, then "CC_Base_Hip" with "CC_Base_Pelvis"
    // under it (listed first here, so only its name can tell the two apart).
    Skeleton s;
    s.names = {"CC_Base_BoneRoot", "CC_Base_Pelvis", "CC_Base_Hip", "CC_Base_L_Thigh", "CC_Base_L_Foot",
               "CC_Base_R_Foot"};
    s.parents = {-1, 0, 0, 1, 3, 1};
    s.rest.resize(s.names.size());
    s.inverse_bind.resize(s.names.size());
    const MotionJoints joints = find_motion_joints(s);
    GIANT_CHECK(joints.found());
    GIANT_CHECK(joints.hips == 2);
    GIANT_CHECK(joints.left_foot == 4);
    GIANT_CHECK(joints.right_foot == 5);
    // (A rig that only calls its hips "pelvis" still has them.)
    GIANT_CHECK(find_motion_joints(biped("pelvis", "CC_Base_L_Foot", "CC_Base_R_Foot")) == find_motion_joints(biped()));
}

GIANT_TEST("motion: a clip that ends posed as it began loops, wherever it has got to") {
    const Skeleton s = biped();
    const MotionJoints joints = find_motion_joints(s);
    GIANT_CHECK(clip_loops(s, go("walk", 1.5f, 1.0f), joints));
    GIANT_CHECK(clip_loops(s, turn(), joints));
    GIANT_CHECK(clip_loops(s, idle(), joints));
    GIANT_CHECK(clip_loops(s, Clip{}, joints)); // a pose

    // Three quarters of a stride: the feet end apart.
    Clip part = go("part", 1.5f, 1.0f);
    part.channels.resize(1);
    swing_feet(part, 0.3f, 0.75f);
    GIANT_CHECK(!clip_loops(s, part, joints));
    GIANT_CHECK(!clip_loops(s, part, MotionJoints{}));
}

GIANT_TEST("motion: each clip's frames, and which of them may be jumped into") {
    Set set;
    GIANT_CHECK(set.problem.empty());
    const MotionDatabase& db = set.db;
    GIANT_CHECK(db.ranges.size() == 5);
    // idle 2 s, walk 1 s, run 0.5 s, turn 2 s as loops; stop 1.5 s and its last frame.
    const u32 counts[] = {60, 30, 15, 60, 46};
    u32 first = 0;
    for (usize i = 0; i < 5; ++i) {
        GIANT_CHECK(db.ranges[i].clip == i);
        GIANT_CHECK(db.ranges[i].first == first);
        GIANT_CHECK(db.ranges[i].count == counts[i]);
        GIANT_CHECK(db.ranges[i].startable == (i < 4 ? counts[i] : 16)); // a second before the stop's end
        first += counts[i];
    }
    GIANT_CHECK(db.frames() == first);
    GIANT_CHECK(db.features.size() == usize{first} * k_motion_features);

    GIANT_CHECK(&db.range_of(0) == &db.ranges[0]);
    GIANT_CHECK(&db.range_of(59) == &db.ranges[0]);
    GIANT_CHECK(&db.range_of(60) == &db.ranges[1]);
    GIANT_CHECK(&db.range_of(first - 1) == &db.ranges[4]);
    GIANT_CHECK(near(db.time_of(75), 0.5f, 1e-5f));
    GIANT_CHECK(db.next(60) == 61);
    GIANT_CHECK(db.next(89) == 60);                // the walk goes round
    GIANT_CHECK(db.next(first - 2) == first - 1);
    GIANT_CHECK(db.next(first - 1) == first - 1);  // the stop holds its end
}

GIANT_TEST("motion: a walk's frames say where the feet are, how fast it goes and where it will be") {
    Set set;
    const MotionDatabase& db = set.db;
    const MotionRange& walk = db.ranges[1];
    for (const u32 f : {walk.first, walk.first + 7, walk.first + walk.count - 1}) {
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 0), 0.0f, 1e-3f));
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 1), 0.0f, 1e-3f));
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 2), 1.5f, 1e-3f));
        for (usize h = 0; h < k_motion_horizons; ++h) {
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 2 * h), 0.0f, 1e-3f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 2 * h + 1), 1.5f * db.settings.horizons[h], 2e-3f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_facings + 2 * h), 0.0f, 1e-4f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_facings + 2 * h + 1), 1.0f, 1e-4f));
        }
        // The feet a tenth of a metre either side, on the ground.
        GIANT_CHECK(near(db.raw(f, k_motion_foot_places + 0), 0.1f, 1e-4f));
        GIANT_CHECK(near(db.raw(f, k_motion_foot_places + 1), 0.0f, 1e-4f));
        GIANT_CHECK(near(db.raw(f, k_motion_foot_places + 3), -0.1f, 1e-4f));
    }
    // A quarter through, the left foot is furthest forward (0.3 m) and going as the hips do.
    const u32 quarter = walk.first + walk.count / 4;
    GIANT_CHECK(db.raw(quarter, k_motion_foot_places + 2) > 0.28f);
    GIANT_CHECK(db.raw(quarter, k_motion_foot_places + 5) < -0.28f);
    GIANT_CHECK(near(db.raw(quarter, k_motion_foot_velocities + 2), 1.5f, 0.25f));
    // At its start the left foot swings forward fastest: the hips' speed and 0.3 * tau more.
    GIANT_CHECK(near(db.raw(walk.first, k_motion_foot_velocities + 2), 1.5f + 0.3f * k_tau, 0.1f));
    GIANT_CHECK(near(db.raw(walk.first, k_motion_foot_velocities + 5), 1.5f - 0.3f * k_tau, 0.1f));

    // The root runs on along the clip.
    GIANT_CHECK(near(db.roots[walk.first + 15].z, 0.75f, 1e-3f));
    GIANT_CHECK(near(db.roots[walk.first + 15].x, 0.0f, 1e-4f));
    GIANT_CHECK(near(db.roots[walk.first + 15].yaw, 0.0f, 1e-4f));
}

GIANT_TEST("motion: a one-off clip's velocities and way ahead reach its end and hold there") {
    Set set;
    const MotionDatabase& db = set.db;
    const MotionRange& stop_range = db.ranges[4];
    // It starts at 1.5 m/s and slows evenly to a stand at 1.5 s.
    const u32 at_half = stop_range.first + 15; // 0.5 s in: 1 m/s
    GIANT_CHECK(near(db.raw(at_half, k_motion_hips_velocity + 2), 1.0f, 0.05f));
    // A second on it stands 1.125 m along; half a second in it is 0.625 m (the root is smoothed: nearly).
    GIANT_CHECK(near(db.raw(at_half, k_motion_ahead_places + 5), 0.5f, 0.05f));
    const u32 last = stop_range.first + stop_range.count - 1;
    GIANT_CHECK(near(db.raw(last, k_motion_hips_velocity + 2), 0.0f, 0.06f));
    for (usize h = 0; h < k_motion_horizons; ++h) {
        GIANT_CHECK(near(db.raw(last, k_motion_ahead_places + 2 * h + 1), 0.0f, 1e-4f));
    }
}

GIANT_TEST("motion: a loop that turns goes round turned: every frame sees the same curve ahead") {
    Set set;
    const MotionDatabase& db = set.db;
    const MotionRange& turning = db.ranges[3];
    const float radius = k_turn_speed / k_turn_rate;
    for (u32 f = turning.first; f < turning.first + turning.count; ++f) {
        for (usize h = 0; h < k_motion_horizons; ++h) {
            const float a = k_turn_rate * db.settings.horizons[h];
            // (The root is the hips averaged along the curve: a little inside it.)
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 2 * h), radius * (1.0f - std::cos(a)), 0.03f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 2 * h + 1), radius * std::sin(a), 0.03f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_facings + 2 * h), std::sin(a), 2e-3f));
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_facings + 2 * h + 1), std::cos(a), 2e-3f));
            // And just what the first frame sees.
            GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 2 * h),
                             db.raw(turning.first, k_motion_ahead_places + 2 * h), 5e-3f));
        }
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 2), k_turn_speed, 0.02f));
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 0), 0.0f, 0.03f));
    }
    // The root's yaw runs on through the turn.
    GIANT_CHECK(near(db.roots[turning.first + 30].yaw, k_turn_rate * 1.0f, 2e-3f));
}

GIANT_TEST("motion: the model's forward at rest can be any level way") {
    MotionSettings settings;
    settings.forward = {2.0f, 0.5f, 0.0f}; // +x (not unit, not level: made so)
    const Skeleton s = biped();
    const std::vector<Clip> clips{go("walk", 1.5f, 1.0f, {1.0f, 0.0f, 0.0f})};
    const MotionClip chosen[] = {{0, true}};
    MotionDatabase db;
    GIANT_CHECK(build_motion_database(s, clips, chosen, find_motion_joints(s), settings, db).empty());
    GIANT_CHECK(near(db.raw(3, k_motion_ahead_places + 5), 1.5f, 2e-3f)); // along its facing
    GIANT_CHECK(near(db.raw(3, k_motion_ahead_places + 4), 0.0f, 2e-3f));
    GIANT_CHECK(near(db.raw(3, k_motion_hips_velocity + 2), 1.5f, 1e-3f));
    GIANT_CHECK(near(db.roots[0].yaw, 0.25f * k_tau, 1e-4f));
}

GIANT_TEST("motion: the search finds the clip that goes as wanted") {
    Set set;
    const MotionDatabase& db = set.db;
    const auto clip_for = [&](const MotionAhead& ahead) {
        const MotionMatch m = motion_search(db, motion_query(db, k_no_frame, ahead), {}, 0.0f);
        GIANT_CHECK(m.frame != k_no_frame);
        return db.range_of(m.frame).clip;
    };
    GIANT_CHECK(clip_for(straight(0.0f)) == 0);
    GIANT_CHECK(clip_for(straight(1.5f)) == 1);
    GIANT_CHECK(clip_for(straight(4.0f)) == 2);
    GIANT_CHECK(clip_for(straight(3.2f)) == 2); // nearer a run than a walk

    MotionAhead curve;
    const float radius = k_turn_speed / k_turn_rate;
    for (usize h = 0; h < k_motion_horizons; ++h) {
        const float a = k_turn_rate * db.settings.horizons[h];
        curve.place[h] = {radius * (1.0f - std::cos(a)), radius * std::sin(a)};
        curve.facing[h] = {std::sin(a), std::cos(a)};
    }
    GIANT_CHECK(clip_for(curve) == 3);

    // Walking and wanting to slow to a stand: the stop, which starts posed as the walk is.
    const u32 walking = db.ranges[1].first + 2;
    MotionAhead slowing;
    slowing.place = {{{0.0f, 0.4f}, {0.0f, 0.7f}, {0.0f, 0.9f}}};
    const MotionMatch m = motion_search(db, motion_query(db, walking, slowing));
    GIANT_CHECK(db.range_of(m.frame).clip == 4);
    GIANT_CHECK(m.frame < db.ranges[4].first + 8);
    // Still wanting to walk on, it stays in the walk.
    const MotionMatch on = motion_search(db, motion_query(db, walking, straight(1.5f)));
    GIANT_CHECK(on.frame == walking);
    GIANT_CHECK(on.cost < 1e-4f);
}

GIANT_TEST("motion: the search is the nearest startable frame, as checking every one finds") {
    Set set;
    const MotionDatabase& db = set.db;
    u32 seed = 12345;
    const auto random = [&](float least, float most) {
        seed = seed * 1664525u + 1013904223u;
        return least + (most - least) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    for (int i = 0; i < 2000; ++i) {
        MotionAhead ahead;
        const float speed = random(-1.0f, 5.0f);
        const float bend = random(-1.5f, 1.5f);
        for (usize h = 0; h < k_motion_horizons; ++h) {
            const float t = db.settings.horizons[h];
            ahead.place[h] = {bend * t * t, speed * t};
            ahead.facing[h] = {std::sin(bend * t), std::cos(bend * t)};
        }
        const u32 now = i % 3 == 0 ? k_no_frame : static_cast<u32>(random(0.0f, static_cast<float>(db.frames() - 1)));
        const MotionFeatures query = motion_query(db, now, ahead);
        // (With no frame playing only the way ahead counts; else the pose by some weight.)
        const float weights[] = {1.0f, 0.3f, 2.5f, 0.0f};
        const float pose = now != k_no_frame ? weights[(i / 3) % 4] : 0.0f;
        const MotionMatch fast = motion_search(db, query, {}, pose);
        const MotionMatch slow = slow_search(db, query, pose);
        GIANT_CHECK(fast.frame == slow.frame);
        GIANT_CHECK(near(fast.cost, slow.cost, 1e-4f * (1.0f + slow.cost)));
        const MotionRange& r = db.range_of(fast.frame);
        GIANT_CHECK(fast.frame < r.first + r.startable);

        // A frame handed in is kept unless another is nearer.
        const MotionMatch kept = motion_search(db, query, {7, slow.cost}, pose);
        GIANT_CHECK(kept.frame == 7);
        const MotionMatch beaten = motion_search(db, query, {7, slow.cost * 1.01f + 1e-3f}, pose);
        GIANT_CHECK(beaten.frame == slow.frame);
    }
    // The stop's last second is never jumped into, though its frames stand stillest.
    const MotionRange& stop_range = db.ranges[4];
    const u32 last = stop_range.first + stop_range.count - 1;
    MotionFeatures still{};
    const auto frame = db.frame(last);
    std::copy(frame.begin(), frame.end(), still.begin());
    const MotionMatch m = motion_search(db, still);
    GIANT_CHECK(m.frame != last);
    GIANT_CHECK(m.cost > 0.0f);
    GIANT_CHECK(motion_cost(db, last, still) == 0.0f);

    GIANT_CHECK(motion_search(MotionDatabase{}, still).frame == k_no_frame);
}

GIANT_TEST("motion: weights change what counts") {
    // With only the facing counted, a walk and a run are as good as each other for going straight.
    MotionSettings settings;
    settings.foot_place_weight = 0.0f;
    settings.foot_velocity_weight = 0.0f;
    settings.hips_velocity_weight = 0.0f;
    settings.ahead_place_weight = 0.0f;
    Set set(settings);
    GIANT_CHECK(set.problem.empty());
    const MotionFeatures query = motion_query(set.db, k_no_frame, straight(4.0f));
    GIANT_CHECK(near(motion_cost(set.db, set.db.ranges[1].first, query),
                     motion_cost(set.db, set.db.ranges[2].first, query), 1e-5f));
    // A number that no longer counts reads as the mean.
    GIANT_CHECK(set.db.raw(0, k_motion_hips_velocity + 2) == set.db.offset[k_motion_hips_velocity + 2]);
}

GIANT_TEST("motion: what cannot be built says why and leaves nothing") {
    const Skeleton s = biped();
    const MotionJoints joints = find_motion_joints(s);
    const std::vector<Clip> clips{go("walk", 1.5f, 1.0f), stop(1.5f, 0.5f)};
    const MotionClip walk[] = {{0, true}};
    MotionDatabase db;
    const auto fails = [&](std::span<const MotionClip> chosen, const MotionJoints& j, const MotionSettings& settings) {
        const std::string problem = build_motion_database(s, clips, chosen, j, settings, db);
        return !problem.empty() && db.frames() == 0 && db.ranges.empty() && db.features.empty();
    };
    GIANT_CHECK(build_motion_database(s, clips, walk, joints, {}, db).empty());
    GIANT_CHECK(db.frames() == 30);

    GIANT_CHECK(fails(walk, MotionJoints{}, {}));
    GIANT_CHECK(fails(walk, MotionJoints{0, 1, 3}, {}));
    GIANT_CHECK(fails({}, joints, {}));
    const MotionClip missing[] = {{2, true}};
    GIANT_CHECK(fails(missing, joints, {}));
    const MotionClip short_one[] = {{1, false}}; // half a second: nothing a second from its end
    GIANT_CHECK(fails(short_one, joints, {}));

    MotionSettings settings;
    settings.frame_rate = 5.0f;
    GIANT_CHECK(fails(walk, joints, settings));
    settings = {};
    settings.frame_rate = std::nanf("");
    GIANT_CHECK(fails(walk, joints, settings));
    settings = {};
    settings.horizons = {0.5f, 0.5f, 1.0f};
    GIANT_CHECK(fails(walk, joints, settings));
    settings.horizons = {0.5f, 1.0f, 3.0f};
    GIANT_CHECK(fails(walk, joints, settings));
    settings = {};
    settings.smoothing_seconds = -1.0f;
    GIANT_CHECK(fails(walk, joints, settings));
    settings = {};
    settings.forward = {0.0f, 1.0f, 0.0f};
    GIANT_CHECK(fails(walk, joints, settings));
    settings = {};
    settings.ahead_place_weight = -1.0f;
    GIANT_CHECK(fails(walk, joints, settings));

    // Too many frames: an hour-long clip nine times and more.
    std::vector<Clip> hour{Clip{}};
    hour[0].duration = k_max_clip_seconds;
    const std::vector<MotionClip> many(10, MotionClip{0, false});
    GIANT_CHECK(!build_motion_database(s, hour, many, joints, {}, db).empty());
    GIANT_CHECK(db.frames() == 0);

    // A short one-off clip beside a loop is kept, with no frame of it to jump into.
    const MotionClip both[] = {{0, true}, {1, false}};
    GIANT_CHECK(build_motion_database(s, clips, both, joints, {}, db).empty());
    GIANT_CHECK(db.ranges[1].startable == 0 && db.ranges[1].count == 16);
}

GIANT_TEST("motion: a pose of no length is a loop of one frame, standing") {
    const Skeleton s = biped();
    const std::vector<Clip> clips{Clip{}, go("walk", 1.5f, 1.0f)};
    const MotionClip chosen[] = {{0, true}, {1, true}};
    MotionDatabase db;
    GIANT_CHECK(build_motion_database(s, clips, chosen, find_motion_joints(s), {}, db).empty());
    GIANT_CHECK(db.ranges[0].count == 1 && db.ranges[0].startable == 1);
    GIANT_CHECK(db.next(0) == 0);
    GIANT_CHECK(db.time_of(0) == 0.0f);
    GIANT_CHECK(near(db.raw(0, k_motion_hips_velocity + 2), 0.0f, 1e-5f));
    GIANT_CHECK(near(db.raw(0, k_motion_ahead_places + 5), 0.0f, 1e-5f));
    const MotionMatch m = motion_search(db, motion_query(db, k_no_frame, straight(0.0f)), {}, 0.0f);
    GIANT_CHECK(m.frame == 0);
}

GIANT_TEST("motion: a loop shorter than half a frame is a pose, built at once") {
    const Skeleton s = biped();
    for (const float seconds : {1e-4f, 1e-12f, 1e-40f}) {
        Clip tiny = go("tiny", 1.5f, 1.0f);
        tiny.duration = seconds;
        for (Channel& c : tiny.channels) {
            c.times = {0.0f, seconds};
            c.values.resize(2);
        }
        const std::vector<Clip> clips{tiny, go("walk", 1.5f, 1.0f)};
        const MotionClip chosen[] = {{0, true}, {1, true}};
        MotionDatabase db;
        GIANT_CHECK(build_motion_database(s, clips, chosen, find_motion_joints(s), {}, db).empty());
        GIANT_CHECK(db.ranges[0].count == 1);
        GIANT_CHECK(near(db.ranges[0].frame_seconds, 1.0f / 30.0f, 1e-6f));
        GIANT_CHECK(db.raw(0, k_motion_ahead_places + 5) == 0.0f); // it goes nowhere, whatever its end says
        GIANT_CHECK(db.raw(0, k_motion_hips_velocity + 2) == 0.0f);
    }
}

GIANT_TEST("motion: a loop's frames divide its length, whatever the rate") {
    const Skeleton s = biped();
    const std::vector<Clip> clips{go("walk", 1.5f, 1.01f)};
    const MotionClip chosen[] = {{0, true}};
    MotionSettings settings;
    settings.frame_rate = 60.0f;
    settings.smoothing_seconds = 0.0f;
    MotionDatabase db;
    GIANT_CHECK(build_motion_database(s, clips, chosen, find_motion_joints(s), settings, db).empty());
    GIANT_CHECK(db.ranges[0].count == 61);
    GIANT_CHECK(near(db.ranges[0].frame_seconds, 1.01f / 61.0f, 1e-7f));
    GIANT_CHECK(near(db.time_of(60), 1.01f * 60.0f / 61.0f, 1e-5f));
    for (const u32 f : {0u, 30u, 60u}) {
        GIANT_CHECK(near(db.raw(f, k_motion_hips_velocity + 2), 1.5f, 2e-3f));
        GIANT_CHECK(near(db.raw(f, k_motion_ahead_places + 5), 1.5f, 0.02f)); // 60 frames on: 0.993 s
    }
    GIANT_CHECK(near(db.roots[30].z, 1.5f * 1.01f * 30.0f / 61.0f, 1e-4f)); // not smoothed: the hips themselves
}

GIANT_TEST("motion: a skeleton or clip that does not validate is refused, not read") {
    const Skeleton s = biped();
    const MotionJoints joints = find_motion_joints(s);
    const MotionClip chosen[] = {{0, true}};
    MotionDatabase db;

    Skeleton broken = s;
    broken.parents = {-1, 0, 100000};
    const std::vector<Clip> walk{go("walk", 1.5f, 1.0f)};
    GIANT_CHECK(!build_motion_database(broken, walk, chosen, joints, {}, db).empty());
    GIANT_CHECK(!clip_loops(broken, walk[0], joints));
    Skeleton no_rest = s;
    no_rest.rest.clear();
    GIANT_CHECK(!build_motion_database(no_rest, walk, chosen, joints, {}, db).empty());

    std::vector<Clip> short_values{go("walk", 1.5f, 1.0f)};
    short_values[0].channels[0].times = {0.0f, 0.5f, 1.0f};
    short_values[0].channels[0].values.resize(1);
    GIANT_CHECK(!build_motion_database(s, short_values, chosen, joints, {}, db).empty());
    GIANT_CHECK(!clip_loops(s, short_values[0], joints));

    std::vector<Clip> no_number{go("walk", 1.5f, 1.0f)};
    no_number[0].channels[0].values[1].z = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!build_motion_database(s, no_number, chosen, joints, {}, db).empty());
    GIANT_CHECK(db.frames() == 0);

    std::vector<Clip> endless{go("walk", 1.5f, 1.0f)};
    endless[0].duration = std::numeric_limits<float>::infinity();
    GIANT_CHECK(!build_motion_database(s, endless, chosen, joints, {}, db).empty());

    // Feet a world away: the numbers would not stay floats.
    std::vector<Clip> flung{go("walk", 1.5f, 2.0f)};
    for (Vec4& v : flung[0].channels[1].values) v.y = 3.3e38f;
    flung[0].channels[1].values[0].y = -3.3e38f;
    const MotionClip once[] = {{0, false}};
    GIANT_CHECK(!build_motion_database(s, flung, once, joints, {}, db).empty());
    std::vector<Clip> leaping{go("leap", 1e12f, 1.0f / 30.0f)}; // a one-frame loop going 2^60 m a round or so
    GIANT_CHECK(!build_motion_database(s, leaping, chosen, joints, {}, db).empty());
    GIANT_CHECK(db.frames() == 0);

    const std::vector<MotionClip> crowd(k_max_motion_clips + 1, MotionClip{0, true});
    GIANT_CHECK(!build_motion_database(s, walk, crowd, joints, {}, db).empty());

    MotionSettings far;
    far.forward = {1e20f, 0.0f, 0.0f};
    GIANT_CHECK(!build_motion_database(s, walk, chosen, joints, far, db).empty());
    far.forward = {0.0f, std::numeric_limits<float>::infinity(), 1.0f};
    GIANT_CHECK(!build_motion_database(s, walk, chosen, joints, far, db).empty());
}

GIANT_TEST("motion: a way ahead that is no number, or beyond reach, still finds a frame") {
    Set set;
    const MotionDatabase& db = set.db;
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e20f,
                            -1e30f}) {
        MotionAhead ahead = straight(1.5f);
        ahead.place[1][1] = bad;
        ahead.facing[2][0] = bad;
        const MotionFeatures query = motion_query(db, 70, ahead);
        GIANT_CHECK(std::all_of(query.begin(), query.end(), [](float v) { return std::isfinite(v); }));
        const MotionMatch m = motion_search(db, query);
        GIANT_CHECK(m.frame < db.frames());
        GIANT_CHECK(std::isfinite(m.cost));
        GIANT_CHECK(motion_search(db, query, {}, 0.0f).frame < db.frames());
    }
    // The pose handed on is the frame's own.
    const MotionFeatures query = motion_query(db, 70, straight(1.5f));
    GIANT_CHECK(std::equal(query.begin(), query.begin() + k_motion_ahead_places, db.frame(70).begin()));
}

GIANT_TEST("motion: runs of frames with none to jump into are skipped, far from any query") {
    // A long one-off clip's last second fills whole runs of 16.
    const Skeleton s = biped();
    const std::vector<Clip> clips{go("walk", 1.5f, 4.0f)};
    const MotionClip chosen[] = {{0, false}};
    MotionDatabase db;
    GIANT_CHECK(build_motion_database(s, clips, chosen, find_motion_joints(s), {}, db).empty());
    GIANT_CHECK(db.ranges[0].count == 121 && db.ranges[0].startable == 91);
    const usize last = (db.frames() - 1) / 16; // frames 112 on: none startable
    for (usize i = 0; i < k_motion_features; ++i) {
        GIANT_CHECK(db.small_least[last * k_motion_features + i] == 1e18f);
        GIANT_CHECK(db.small_most[last * k_motion_features + i] == 1e18f);
        GIANT_CHECK(db.small_least[i] <= db.small_most[i]);
    }
    const MotionMatch m = motion_search(db, motion_query(db, 120, straight(0.0f)));
    GIANT_CHECK(m.frame < 91);
}

GIANT_TEST("motion: the pose counts by its weight beside the way ahead") {
    Set set;
    const MotionDatabase& db = set.db;
    const u32 walking = db.ranges[1].first + 18;
    const u32 running = db.ranges[2].first + 3;
    const MotionFeatures query = motion_query(db, walking, straight(4.0f));
    const float ahead = motion_cost(db, running, query, 0.0f);
    const float whole = motion_cost(db, running, query);
    GIANT_CHECK(whole > ahead);
    GIANT_CHECK(near(motion_cost(db, running, query, 0.25f), ahead + 0.25f * (whole - ahead), 1e-3f * whole));
    GIANT_CHECK(motion_cost(db, running, query, -3.0f) == ahead); // under 0, or no number: 0
    GIANT_CHECK(motion_cost(db, running, query, std::nanf("")) == ahead);
    GIANT_CHECK(std::isfinite(motion_cost(db, running, query, 1e30f))); // kept to 1000

    // Posed as a walk and wanting a run's way: the walk is stayed in while the pose counts for much
    // (nothing here goes from one to the other), and left once it counts for little.
    const MotionMatch staying = motion_search(db, query, {walking, motion_cost(db, walking, query, 2.0f)}, 2.0f);
    GIANT_CHECK(staying.frame == walking);
    const MotionMatch leaving = motion_search(db, query, {walking, motion_cost(db, walking, query, 0.25f)}, 0.25f);
    GIANT_CHECK(db.range_of(leaving.frame).clip == 2);
}

GIANT_TEST("motion: a run in the set does not make the way ahead or the hips' speed count for less") {
    // The way ahead's places and the hips' velocity are scaled by their spread over the set, but by no
    // more than a set that stands and walks spreads: with a run, as without.
    const PersonSet walks(false);
    const PersonSet runs(true);
    GIANT_CHECK(walks.problem.empty() && runs.problem.empty());
    const float place = runs.db.scale[k_motion_ahead_places + 5];
    const float speed = runs.db.scale[k_motion_hips_velocity + 2];
    GIANT_CHECK(near(place, 1.0f / 0.35f, 1e-4f) && near(speed, 1.0f / 0.4f, 1e-4f));
    // (Standing and walking alone spread a little less than the caps: scaled by its own spread, as before.)
    GIANT_CHECK(walks.db.scale[k_motion_ahead_places + 5] > place && walks.db.scale[k_motion_ahead_places + 5] < 1.1f * place);
    GIANT_CHECK(walks.db.scale[k_motion_hips_velocity + 2] > speed && walks.db.scale[k_motion_hips_velocity + 2] < 1.1f * speed);
    // The other groups are scaled by all of their spread: the feet's, which a run spreads wider.
    GIANT_CHECK(runs.db.scale[k_motion_foot_velocities + 2] < 0.6f * walks.db.scale[k_motion_foot_velocities + 2]);
}

namespace {

// A Character Creator rig's hips and feet under its root joint ("CC_Base_BoneRoot", which moves
// nothing), walking in place: each foot planted for half the round sliding back from `reach`
// before the hips to `reach` behind, then lifted 0.15 m as it swings forward (one round a
// `seconds`; the left planted first). Its planted feet slide back at 4 reach / seconds.
struct InPlace {
    Skeleton skeleton;
    Clip clip;
    InPlace(float reach, float seconds) {
        skeleton.names = {"CC_Base_BoneRoot", "CC_Base_Hip", "CC_Base_L_Foot", "CC_Base_R_Foot"};
        skeleton.parents = {-1, 0, 1, 1};
        skeleton.rest = {JointTransform{}, JointTransform{{0.0f, 1.0f, 0.0f}}, JointTransform{{0.1f, -1.0f, 0.0f}},
                         JointTransform{{-0.1f, -1.0f, 0.0f}}};
        skeleton.inverse_bind = std::vector<Mat4>(4);
        clip.name = "walk in place";
        clip.duration = seconds;
        for (u32 side = 0; side < 2; ++side) {
            Channel foot = channel(2 + side, Path::translation);
            for (int i = 0; i <= 64; ++i) {
                const float u = static_cast<float>(i) / 64.0f;
                const float w = std::fmod(u + 0.5f * static_cast<float>(side), 1.0f);
                const float s = 2.0f * w - 1.0f;
                const float z = w < 0.5f ? reach * (1.0f - 4.0f * w) : -reach * std::cos(std::numbers::pi_v<float> * s);
                const float y = w < 0.5f ? -1.0f : -1.0f + 0.15f * std::sin(std::numbers::pi_v<float> * s);
                foot.times.push_back(u * seconds);
                foot.values.push_back({side == 0 ? 0.1f : -0.1f, y, z, 0.0f});
            }
            clip.channels.push_back(foot);
        }
    }
};

} // namespace

GIANT_TEST("motion: a walk exported in place is given the travel its planted feet show; it still loops, and reads as walking") {
    InPlace walk(0.25f, 1.0f);
    const MotionJoints joints = find_motion_joints(walk.skeleton);
    GIANT_CHECK(joints.found() && clip_loops(walk.skeleton, walk.clip, joints));
    const Vec3 v = travel_in_place(walk.skeleton, walk.clip, joints);
    GIANT_CHECK(near(v.z, 1.0f, 0.05f) && near(v.x, 0.0f, 1e-3f) && v.y == 0.0f);
    // The rig's root goes (all of it with the hips): a loop still, seen from its root.
    GIANT_CHECK(walk.clip.channels.size() == 3 && walk.clip.channels.back().joint == 0 &&
                walk.clip.channels.back().path == Path::translation);
    GIANT_CHECK(validate(walk.clip, walk.skeleton).empty() && clip_loops(walk.skeleton, walk.clip, joints));
    std::vector<JointTransform> local(4);
    std::vector<Mat4> model(4);
    sample(walk.skeleton, walk.clip, 1.0f, local);
    model_matrices(walk.skeleton, local, model);
    GIANT_CHECK(near(model[1].m[14], 1.0f, 0.05f) && near(model[1].m[13], 1.0f, 1e-4f));
    // Matched, it goes as fast as its feet slide.
    const std::vector<Clip> clips{walk.clip};
    const MotionClip chosen[] = {{0, true}};
    MotionDatabase db;
    GIANT_CHECK(build_motion_database(walk.skeleton, clips, chosen, joints, {}, db).empty());
    GIANT_CHECK(near(db.raw(10, k_motion_hips_velocity + 2), 1.0f, 0.05f));
    // Its travel is not given twice.
    GIANT_CHECK(travel_in_place(walk.skeleton, walk.clip, joints) == Vec3{});

    // Left alone: an idle (its feet hardly shift), a clip that travels already, a short one, one
    // whose feet are not named.
    const Skeleton biped_rig = biped();
    const MotionJoints biped_joints = find_motion_joints(biped_rig);
    for (Clip c : {idle(), go("walk", 1.4f, 1.0f), stride("walk", 1.4f, 1.0f, 0.39f, 0.16f)}) {
        const Clip before = c;
        GIANT_CHECK(travel_in_place(biped_rig, c, biped_joints) == Vec3{});
        GIANT_CHECK(c.channels.size() == before.channels.size() && c.channels[0].values == before.channels[0].values);
    }
    InPlace brief(0.1f, 0.4f);
    GIANT_CHECK(travel_in_place(brief.skeleton, brief.clip, joints) == Vec3{});
    GIANT_CHECK(travel_in_place(walk.skeleton, walk.clip, MotionJoints{}) == Vec3{});
}

GIANT_TEST("motion: a walk in place whose root joint has a short translation channel of its own is keyed over all of it") {
    // Its root joint keyed only over the clip's first fifth: its key times are not the travel's.
    InPlace walk(0.25f, 1.0f);
    Channel root = channel(0, Path::translation);
    root.times = {0.0f, 0.2f};
    root.values = {{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};
    walk.clip.channels.push_back(root);
    const MotionJoints joints = find_motion_joints(walk.skeleton);
    const Vec3 v = travel_in_place(walk.skeleton, walk.clip, joints);
    GIANT_CHECK(near(v.z, 1.0f, 0.05f));
    GIANT_CHECK(walk.clip.channels.size() == 3 && walk.clip.channels.back().joint == 0);
    const Channel& moved = walk.clip.channels.back();
    GIANT_CHECK(moved.times.size() == 61 && moved.times.front() == 0.0f && moved.times.back() == 1.0f);
    GIANT_CHECK(validate(walk.clip, walk.skeleton).empty() && clip_loops(walk.skeleton, walk.clip, joints));
    // It goes all the clip's length, not just its first fifth.
    std::vector<JointTransform> local(4);
    std::vector<Mat4> model(4);
    for (const float t : {0.5f, 1.0f}) {
        sample(walk.skeleton, walk.clip, t, local);
        model_matrices(walk.skeleton, local, model);
        GIANT_CHECK(near(model[1].m[14], v.z * t, 0.02f));
    }
}

GIANT_TEST("motion: a turn on the spot, its planted foot swept round, is given no travel") {
    // Its hips turn half round over a second; the left foot, turned with them, stays down and sweeps a
    // half circle 0.15 m round them (0.3 m from where it began: fast enough to read as a walk, were it
    // one way), the right held up.
    InPlace turning(0.25f, 1.0f);
    turning.clip.name = "turn in place";
    turning.clip.channels.clear();
    turning.skeleton.rest[2].translation = {0.15f, -1.0f, 0.0f};
    Channel facing = channel(1, Path::rotation);
    Channel lifted = channel(3, Path::translation);
    for (int i = 0; i <= 32; ++i) {
        const float t = static_cast<float>(i) / 32.0f;
        facing.times.push_back(t);
        facing.values.push_back(q4(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, std::numbers::pi_v<float> * t)));
        lifted.times.push_back(t);
        lifted.values.push_back({-0.15f, -0.85f, 0.0f, 0.0f});
    }
    turning.clip.channels = {facing, lifted};
    const MotionJoints joints = find_motion_joints(turning.skeleton);
    GIANT_CHECK(joints.found());
    const Clip before = turning.clip;
    GIANT_CHECK(travel_in_place(turning.skeleton, turning.clip, joints) == Vec3{});
    GIANT_CHECK(turning.clip.channels.size() == before.channels.size());
}
