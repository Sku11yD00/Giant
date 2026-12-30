#include "limb_state.h"

#include "growth_state.h"
#include "hand_state.h"
#include "pose_math.h"

#include "giant/anim/reach.h"
#include "walker_state.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <span>

namespace giant::editor {

namespace {

using pose::apply;
using pose::place;
using pose::stretch;

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// The least turn that takes unit `from` to unit `to`.
Quat least_turn(const Vec3& from, const Vec3& to) {
    Vec3 axis = cross(from, to);
    const float sine = length(axis);
    const float cosine = dot(from, to);
    if (!(sine > 1e-12f)) {
        if (cosine >= 0.0f) return {};
        // (Straight back: about any axis across it.)
        axis = cross(from, std::fabs(from.x) < 0.9f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f});
        return quat_from_axis_angle(normalize_or_zero(axis), 3.14159265f);
    }
    return quat_from_axis_angle(axis * (1.0f / sine), std::atan2(sine, cosine));
}

// The turn that lays +y along `d` (a unit vector).
Quat along_y(const Vec3& d) {
    return least_turn({0.0f, 1.0f, 0.0f}, d);
}

// Whether `joint` is `top` or under it.
bool under(const anim::Skeleton& skeleton, u32 joint, u32 top) {
    for (usize guard = 0; joint < skeleton.size() && guard < skeleton.size() + 1; ++guard) {
        if (joint == top) return true;
        const i32 parent = skeleton.parents[joint];
        if (parent < 0) return false;
        joint = static_cast<u32>(parent);
    }
    return false;
}

} // namespace

void LimbState::set_settings(const Settings& settings) {
    m_settings = settings;
    const auto radius = [](float v, float otherwise) { return std::isfinite(v) ? std::clamp(v, 0.01f, 1000.0f) : otherwise; };
    m_settings.from_radius = radius(settings.from_radius, 0.5f);
    m_settings.least_radius = radius(settings.least_radius, 0.1f);
    m_settings.most = std::min(settings.most, 1024u);
    m_settings.within = std::isfinite(settings.within) ? std::clamp(settings.within, 0.0f, 1.0e6f) : 150.0f;
    m_seen_settings = false;
}

void LimbState::forget(PhysicsState& physics, Limb& limb, bool remove) {
    if (limb.body == sim::k_no_body) return;
    if (remove && physics.world().contains(limb.body)) physics.world().remove(limb.body);
    physics.clear_stand_in(limb.body);
    m_owner.erase(limb.body);
    limb.body = sim::k_no_body;
}

void LimbState::drop(PhysicsState& physics, Giant& her) {
    // (Bodies of a world since cleared are not ours to remove: their ids may be others' now.)
    const bool ours = physics.world().clears() == m_clears;
    for (Limb& limb : her.limbs) forget(physics, limb, ours);
}

void LimbState::clear(PhysicsState& physics) {
    for (auto& [id, her] : m_giants) drop(physics, her);
    m_giants.clear();
    m_owner.clear();
    const u64 made = m_stats.made;
    m_stats = {};
    m_stats.made = made;
    m_seen_settings = false;
}

world::EntityId LimbState::owner(sim::BodyId body) const {
    const auto it = m_owner.find(body);
    return it != m_owner.end() ? it->second : 0;
}

u32 LimbState::bodies_of(world::EntityId id) const {
    const auto it = m_giants.find(id);
    if (it == m_giants.end()) return 0;
    u32 n = 0;
    for (const Limb& limb : it->second.limbs) n += limb.body != sim::k_no_body ? 1u : 0u;
    return n;
}

LimbBlow limb_blow(const LimbSweep& sweep, const DVec3& point, const Vec3& normal) {
    LimbBlow out;
    const Vec3 v = sweep.velocity;
    const float speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!std::isfinite(speed) || speed <= 0.0f || !std::isfinite(sweep.mass) || sweep.mass <= 0.0f ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        return out;
    }
    const float facing = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
    // (The surface's normal faces the limb: it closes against it.)
    const float closing = std::isfinite(facing) && facing > 1e-6f ? -(v.x * normal.x + v.y * normal.y + v.z * normal.z) / facing : speed;
    if (!(closing > sim::PhysicsWorld::k_least_strike_speed)) return out;
    out.blow = sweep.mass * closing;
    out.direction = v * (1.0f / speed);
    return out;
}

void LimbState::update(const Around& around) {
    PhysicsState& physics = around.physics;
    sim::PhysicsWorld& world = physics.world();
    m_sweeps.clear();
    if (!m_settings.on || !physics.simulating() || around.scene.identity() != m_scene || world.clears() != m_clears) {
        m_scene = around.scene.identity();
        if (!m_giants.empty()) clear(physics);
        m_clears = world.clears();
        if (!m_settings.on || !physics.simulating()) {
            m_stats.too_far = 0;
            return;
        }
    }
    // With no giants, and nothing skinned, grown or set since that was found: none now either.
    const u64 animated = around.animation.followed();
    const u64 grown = around.growth != nullptr ? around.growth->serial() : 0;
    if (m_giants.empty() && m_stats.too_far == 0 && m_seen_settings && animated == m_seen_animation && grown == m_seen_growth) return;
    m_seen_animation = animated;
    m_seen_growth = grown;
    m_seen_settings = true;
    // The giants now, the nearest to the focus first.
    for (auto& [id, her] : m_giants) her.seen = false;
    m_order.clear();
    u32 too_far = 0;
    for (const auto& [id, serial] : around.animation.skinned()) {
        const world::Entity* e = around.scene.find(id);
        if (e == nullptr || !e->visible || e->body != world::BodyKind::none) continue;
        const AnimationState::Animated* a = around.animation.find(id);
        if (a != nullptr && a->held_pose) continue; // (a ragdoll: its bones have bodies of their own)
        std::shared_ptr<const MeshLibrary::Skinned> skinned = a != nullptr ? a->skinned : nullptr;
        if (skinned == nullptr) {
            const MeshLibrary::Mesh* mesh = around.meshes.find_normalized(e->mesh);
            if (mesh != nullptr) skinned = mesh->skinned;
        }
        if (skinned == nullptr || skinned->capsules.empty()) continue;
        // Its file's thickest capsule (worked out once a file).
        Thickest& thick = m_thickest[skinned.get()];
        if (thick.of.lock() != skinned) {
            thick.of = skinned;
            thick.radius = 0.0f;
            thick.tall = 0.0f;
            for (const Mat4& m : skinned->rest_model) thick.tall = std::max(thick.tall, m.column(3).y);
            for (const anim::BoneCapsule& b : skinned->capsules) {
                if (b.joint < skinned->rest_model.size()) {
                    thick.radius = std::max(thick.radius, b.radius * stretch(skinned->rest_model[b.joint]));
                }
            }
        }
        const float size = around.growth != nullptr ? around.growth->size(id) : 1.0f;
        const Vec3 s = e->transform.scale * (size > 0.0f ? size : 1.0f);
        const float scale = std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
        const float thickest = thick.radius * scale;
        Giant* her = nullptr;
        if (const auto it = m_giants.find(id); it != m_giants.end()) her = &it->second;
        // (One that is a giant stays one until a twentieth under: none comes and goes at the line.)
        const float from = her != nullptr ? m_settings.from_radius * (1.0f - k_limb_change) : m_settings.from_radius;
        if (!std::isfinite(thickest) || thickest < from) continue;
        DVec3 drawn = e->transform.position;
        if (around.walkers != nullptr) {
            if (const auto w = around.walkers->poses().find(id); w != around.walkers->poses().end()) drawn = w->second.position;
        }
        const DVec3 d = drawn - around.focus;
        const double away = std::sqrt(dot(d, d));
        const double reach = static_cast<double>(m_settings.within) + 20.0 * static_cast<double>(thickest);
        if (!(away <= (her != nullptr ? reach * 1.1 : reach))) {
            ++too_far;
            continue;
        }
        if (her == nullptr) her = &m_giants[id];
        if (her->skinned != skinned) {
            drop(physics, *her);
            her->skinned = skinned;
            const MeshLibrary::Skinned& sk = *skinned;
            const anim::ReachJoints reach_joints = anim::find_reach_joints(sk.skeleton);
            // The hulls first (the feet's, then the bones'): a foot is what a player on the ground meets,
            // so they are made first and are the last left out when bodies run short.
            her->limbs.assign(sk.hulls.size() + sk.capsules.size(), {});
            // Which hull stands for each capsule (the first: a foot's before a bone's), and each hull's
            // size and its bone's thickness, worked out once.
            her->stood_by.assign(sk.capsules.size(), -1);
            for (usize c = 0; c < sk.capsules.size(); ++c) {
                for (usize h = 0; h < sk.hulls.size(); ++h) {
                    if (anim::stands_for(sk.skeleton, sk.hulls[h], sk.capsules[c].joint)) {
                        her->stood_by[c] = static_cast<i32>(h);
                        break;
                    }
                }
            }
            her->extent.assign(sk.hulls.size(), 0.0f);
            her->thick.assign(sk.hulls.size(), -1.0f);
            for (usize h = 0; h < sk.hulls.size(); ++h) {
                for (const Vec3& p : sk.hulls[h].points) her->extent[h] = std::max(her->extent[h], length(p));
                if (sk.hulls[h].subtree) continue;
                for (const anim::BoneCapsule& b : sk.capsules) {
                    if (b.joint == sk.hulls[h].joint) her->thick[h] = b.radius;
                }
            }
            for (usize i = 0; i < sk.capsules.size(); ++i) {
                const anim::BoneCapsule& b = sk.capsules[i];
                Limb& limb = her->limbs[sk.hulls.size() + i];
                limb.a = b.a;
                limb.b = b.b;
                if (!(length(b.b - b.a) > 1e-6f)) continue; // (a ball: a head, a chest)
                // To the joint it turns about, and to the nearest child's that has a bone of its own,
                // where the fitted ends stop within a radius and a half of them. (Not to a hand's: a
                // forearm's end ball there would stand over the palm.)
                const float near_enough = 1.5f * b.radius;
                const bool a_first = length(b.a) <= length(b.b);
                Vec3& inner = a_first ? limb.a : limb.b;
                Vec3& outer = a_first ? limb.b : limb.a;
                if (length(inner) <= near_enough) inner = {};
                float best = near_enough;
                for (const anim::BoneCapsule& other : sk.capsules) {
                    if (other.joint >= sk.skeleton.size() || other.joint >= sk.skeleton.rest.size() ||
                        sk.skeleton.parents[other.joint] != static_cast<i32>(b.joint) ||
                        other.joint == reach_joints.hand[0] || other.joint == reach_joints.hand[1]) {
                        continue;
                    }
                    const Vec3 child = sk.skeleton.rest[other.joint].translation;
                    const Vec3 end = a_first ? b.b : b.a;
                    if (length(child - end) <= best) {
                        best = length(child - end);
                        outer = child;
                    }
                }
            }
        }
        her->seen = true;
        her->drawn = drawn;
        her->tall = static_cast<double>(thick.tall * scale);
        m_order.emplace_back(away, id);
    }
    for (auto it = m_giants.begin(); it != m_giants.end();) {
        if (!it->second.seen) {
            drop(physics, it->second);
            it = m_giants.erase(it);
        } else {
            ++it;
        }
    }
    // (Files no longer loaded are forgotten now and then.)
    if (m_thickest.size() > 256) std::erase_if(m_thickest, [](const auto& t) { return t.second.of.expired(); });
    if (m_shapes.size() > 64) std::erase_if(m_shapes, [](const auto& t) { return t.second.of.expired(); });
    const auto started = std::chrono::steady_clock::now();
    bool shaped = false; // (a hull shape made this frame: at least one is, whatever the time)
    std::sort(m_order.begin(), m_order.end());
    const u64 made_before = m_stats.made;
    m_stats = {};
    m_stats.made = made_before;
    m_stats.too_far = too_far;
    u32 made_now = 0;
    u32 again_now = 0;
    u32 room = m_settings.most;
    bool full = false; // (the physics took no more: not asked again this frame)
    for (const auto& [distance, id] : m_order) {
        Giant& her = m_giants[id];
        const MeshLibrary::Skinned& sk = *her.skinned;
        const world::Entity* e = around.scene.find(id);
        if (e == nullptr) continue;
        // Where it is drawn: a walker's pose, its size on top.
        world::Transform root = e->transform;
        if (around.walkers != nullptr) {
            if (const auto w = around.walkers->poses().find(id); w != around.walkers->poses().end()) root = w->second;
        }
        const float size = around.growth != nullptr ? around.growth->size(id) : 1.0f;
        root.scale = root.scale * (size > 0.0f ? size : 1.0f);
        const float scale = std::max({std::fabs(root.scale.x), std::fabs(root.scale.y), std::fabs(root.scale.z)});
        const AnimationState::Animated* a = around.animation.find(id);
        const bool posed = a != nullptr && a->posed && a->skinned == her.skinned && a->model.size() == sk.skeleton.size();
        const std::vector<Mat4>& model = posed ? a->model : sk.rest_model;
        // The hand whose palm is solid, and that hand's fingers: its palm stands for them.
        u32 hand = anim::k_no_reach_joint;
        if (around.hands != nullptr) {
            if (const HandState::Hand* h = around.hands->find(id); h != nullptr && h->palm_made) hand = h->joints.hand[h->side];
        }
        u32 has = 0;
        // A hull with a body: the capsules it stands for have none (a foot's and its toes', a bone's own and
        // its twist joints'). A hull not wanted, not made yet, or that cannot be made leaves its capsules.
        Shapes* shapes = nullptr;
        if (!sk.hulls.empty()) {
            shapes = &m_shapes[her.skinned.get()];
            if (shapes->of.lock() != her.skinned) {
                shapes->of = her.skinned;
                shapes->unit.assign(sk.hulls.size(), {});
                shapes->state.assign(sk.hulls.size(), 0);
            }
        }
        // (Even: the giant scaled alike along every axis, not mirrored; her hulls are then their joint's
        // shape scaled.)
        m_covered.assign(sk.hulls.size(), 0);
        const bool even = root.scale.x > 0.0f && std::fabs(root.scale.y - root.scale.x) <= 1e-5f * root.scale.x &&
                          std::fabs(root.scale.z - root.scale.x) <= 1e-5f * root.scale.x;
        for (usize i = 0; i < her.limbs.size(); ++i) {
            Limb& limb = her.limbs[i];
            // A hull (a foot's, anim::fit_hull: flat under, toes and heel in; a bone's, anim::fit_bone_hull: its
            // skin), turned as its joint is. (The hulls come first, then the capsules.)
            const bool is_hull = i < sk.hulls.size();
            const anim::BoneHull* hull = is_hull ? &sk.hulls[i] : nullptr;
            const usize capsule = is_hull ? 0 : i - sk.hulls.size();
            if (!is_hull && capsule >= sk.capsules.size()) continue;
            const u32 joint = is_hull ? hull->joint : sk.capsules[capsule].joint;
            bool wanted = joint < model.size() && finite(root.position) && !(is_hull && limb.refused);
            if (!is_hull && capsule < her.stood_by.size() && her.stood_by[capsule] >= 0) {
                wanted = wanted && m_covered[static_cast<usize>(her.stood_by[capsule])] == 0;
            }
            float radius = 0.0f;
            DVec3 middle{};
            Vec3 way{0.0f, 1.0f, 0.0f};
            float half = 0.0f;
            Quat hull_turn{};
            Vec3 hull_scale{};
            if (wanted && is_hull) {
                const Mat4& m = model[joint];
                const anim::JointTransform t = anim::decompose(m);
                hull_scale = t.scale * scale;
                radius = her.extent[i] * std::max({std::fabs(hull_scale.x), std::fabs(hull_scale.y), std::fabs(hull_scale.z)}) * 0.5f;
                // (A bone's as thick as its capsule, as thin ones get none: a finger's, an eye's; a foot's by its size.)
                const float thick = her.thick[i] >= 0.0f ? her.thick[i] * stretch(m) * scale : radius;
                middle = place(root, apply(m, Vec3{}));
                hull_turn = normalize(root.rotation * t.rotation);
                const float least_scale = std::min({std::fabs(hull_scale.x), std::fabs(hull_scale.y), std::fabs(hull_scale.z)});
                wanted = finite(middle) && std::isfinite(radius) && thick >= m_settings.least_radius && radius <= 10000.0f &&
                         std::isfinite(hull_scale.x) && std::isfinite(hull_scale.y) && std::isfinite(hull_scale.z) &&
                         least_scale > 1e-3f * std::max({std::fabs(hull_scale.x), std::fabs(hull_scale.y), std::fabs(hull_scale.z)}) &&
                         !(hand != anim::k_no_reach_joint && under(sk.skeleton, joint, hand));
                m_covered[i] = wanted ? 1 : 0;
            } else if (wanted) {
                const anim::BoneCapsule& b = sk.capsules[capsule];
                const Mat4& m = model[b.joint];
                radius = b.radius * stretch(m) * scale;
                const DVec3 pa = place(root, apply(m, limb.a));
                const DVec3 pb = place(root, apply(m, limb.b));
                const DVec3 ab = pb - pa;
                const double span = std::sqrt(dot(ab, ab));
                wanted = finite(pa) && finite(pb) && std::isfinite(radius) && radius >= m_settings.least_radius &&
                         radius <= 10000.0f && span < 1e6 && !(hand != anim::k_no_reach_joint && under(sk.skeleton, b.joint, hand));
                middle = (pa + pb) * 0.5;
                half = static_cast<float>(span * 0.5);
                if (span > 1e-6) {
                    way = {static_cast<float>(ab.x / span), static_cast<float>(ab.y / span), static_cast<float>(ab.z / span)};
                }
            }
            const bool have = limb.body != sim::k_no_body && world.contains(limb.body);
            if (!have) forget(physics, limb, false);
            // What it strikes with (k_strike_share times its flesh at the density of water): a capsule's
            // volume; a hull's about a tenth of the cube on its length (a foot's, a thigh's).
            const float strike_mass =
                k_strike_share * 1000.0f *
                (is_hull ? 0.8f * radius * radius * radius
                         : 3.14159265f * radius * radius * (2.0f * half + 4.0f / 3.0f * radius));
            const DVec3 before = limb.at;
            const bool moving_on = have;
            // A limb with a body this frame: its sweep (what roadside things are met against).
            const auto swept = [&]() {
                LimbSweep& sw = m_sweeps.emplace_back();
                sw.giant = id;
                sw.radius = radius;
                sw.mass = std::isfinite(strike_mass) ? strike_mass : 0.0f;
                if (is_hull) {
                    sw.a = sw.b = limb.at;
                } else {
                    const DVec3 h{way.x * static_cast<double>(half), way.y * static_cast<double>(half), way.z * static_cast<double>(half)};
                    sw.a = limb.at - h;
                    sw.b = limb.at + h;
                }
                if (moving_on && around.seconds > 0.0 && limb.moved > 0.0) {
                    const DVec3 d = (limb.at - before) * (1.0 / around.seconds);
                    sw.velocity = {static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)};
                    if (!finite(sw.velocity)) sw.velocity = {};
                }
            };
            if (!wanted) {
                forget(physics, limb, true);
                continue;
            }
            if (has >= room) {
                // (No room: `most` lowered, or nearer giants have taken it.)
                forget(physics, limb, true);
                ++m_stats.left_out;
                continue;
            }
            // Sent where the bone is: turned on from how it lay by the least turn (a bone hanging
            // straight down is not spun about itself), and put there at once, standing, when that is
            // further than a limb moves in a frame (she was put elsewhere, her pose snapped).
            // (From where its own +y lies now, so nothing is lost or gathers from frame to frame. Far:
            // 4 m or its width more than three times what it moved the frame before, whatever the
            // frame rate: a fast limb keeps its speed, and pushes.)
            const auto send = [&]() {
                limb.turn = is_hull ? hull_turn : normalize(least_turn(rotate(limb.turn, Vec3{0.0f, 1.0f, 0.0f}), way) * limb.turn);
                const DVec3 step = middle - limb.at;
                const double moved = std::sqrt(dot(step, step));
                if (moved > std::max(4.0, 2.0 * static_cast<double>(radius)) + 3.0 * limb.moved) {
                    world.set_transform(limb.body, middle, limb.turn);
                    world.set_velocity(limb.body, {}, {});
                    limb.moved = 0.0;
                } else {
                    world.move_kinematic(limb.body, middle, limb.turn);
                    limb.moved = moved;
                }
                limb.at = middle;
            };
            const bool resized = have && std::fabs(scale - limb.made_scale) > k_limb_change * limb.made_scale;
            if (have && !resized) {
                send();
                ++has;
                swept();
                continue;
            }
            if (made_now >= k_limbs_a_frame || (have && again_now >= k_limbs_again_a_frame) || (!have && full)) {
                // (Next frame: what it has keeps following meanwhile.)
                if (have) {
                    ++m_stats.waiting;
                    send();
                    ++has;
                    swept();
                } else if (full) {
                    ++m_stats.left_out;
                } else {
                    ++m_stats.waiting;
                }
                continue;
            }
            sim::BodyDesc desc;
            sim::PreparedShape shape;
            if (is_hull && even && shapes != nullptr) {
                // Its joint's shape (made once a file, within the frame's time for them), scaled as drawn.
                if (shapes->state[i] == 0) {
                    const double spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
                    if (shaped && spent > k_hull_shapes_ms) {
                        // (Next frame: what it has keeps following meanwhile; its capsules stand in.)
                        ++m_stats.waiting;
                        if (have) {
                            send();
                            ++has;
                            swept();
                        } else {
                            m_covered[i] = 0;
                        }
                        continue;
                    }
                    sim::BodyDesc unit;
                    unit.motion = sim::Motion::kinematic;
                    unit.parts.push_back({sim::ConvexShape{hull->points, k_hull_rounding * her.extent[i]}, {}, {}});
                    shapes->unit[i] = world.prepare(unit);
                    shapes->state[i] = shapes->unit[i].valid() ? 1 : 2;
                    shaped = true;
                }
                if (shapes->state[i] == 1) shape = world.scaled(shapes->unit[i], hull_scale);
            } else if (is_hull) {
                // Its points as drawn, in the body's frame (the joint's turn): exact for a giant scaled
                // unevenly or mirrored, as the hull of the points carried is the carried hull.
                const Mat4& m = model[joint];
                const Quat back = conjugate(hull_turn);
                sim::ConvexShape points;
                points.points.reserve(hull->points.size());
                for (const Vec3& p : hull->points) {
                    const DVec3 d = place(root, apply(m, p)) - middle;
                    points.points.push_back(rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)}));
                }
                sim::BodyDesc drawn;
                drawn.motion = sim::Motion::kinematic;
                drawn.parts.push_back({std::move(points), {}, {}});
                shape = world.prepare(drawn);
            } else {
                desc.parts.push_back({sim::CapsuleShape{half, radius}, {}, {}});
            }
            desc.motion = sim::Motion::kinematic;
            desc.friction = 0.9f;
            desc.user = id;
            // Made again at its new size where the old one is, then sent on like any other (what
            // stands on it goes on with it); a first one where its bone is.
            if (!have) {
                limb.turn = is_hull ? hull_turn : along_y(way);
                limb.at = middle;
                limb.moved = 0.0;
            }
            desc.position = limb.at;
            desc.rotation = limb.turn;
            // A hull the physics cannot make (points nearly in a plane) is not a full world: its capsules
            // stand in from the next frame on, and the hull is not tried again for her.
            if (is_hull && !shape.valid()) {
                limb.refused = true;
                m_covered[i] = 0;
                if (have) forget(physics, limb, true);
                continue;
            }
            const sim::BodyId made = is_hull ? world.add_many(std::span<const sim::BodyDesc>(&desc, 1), std::span<const sim::PreparedShape>(&shape, 1)).front()
                                             : world.add(desc);
            if (made == sim::k_no_body) {
                full = true;
                if (have) {
                    send(); // (it keeps the one it has)
                    ++has;
                    swept();
                    ++m_stats.waiting;
                } else {
                    ++m_stats.left_out;
                }
                continue;
            }
            const sim::BodyId replaced = limb.body;
            if (have) {
                forget(physics, limb, true);
                ++again_now;
            }
            limb.body = made;
            limb.made_scale = scale;
            m_owner[limb.body] = id;
            physics.set_stand_in(limb.body, id);
            world.set_striker(limb.body, strike_mass, replaced);
            world.set_part_of(limb.body, id); // (walking as a character, her own limbs do not hold her)
            if (have) send();
            ++made_now;
            ++m_stats.made;
            ++has;
            swept();
        }
        room -= std::min(room, has);
        m_stats.bodies += has;
        if (has > 0) ++m_stats.giants;
    }
}

} // namespace giant::editor
