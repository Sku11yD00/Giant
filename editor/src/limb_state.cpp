#include "limb_state.h"

#include "growth_state.h"
#include "hand_state.h"
#include "pose_math.h"
#include "walker_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

using pose::apply;
using pose::place;
using pose::stretch;

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

// The turn that lays +y along `d` (a unit vector).
Quat along_y(const Vec3& d) {
    if (d.y > 0.9999f) return {};
    if (d.y < -0.9999f) return quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 3.14159265f);
    const Vec3 axis = normalize_or_zero(cross(Vec3{0.0f, 1.0f, 0.0f}, d));
    return quat_from_axis_angle(axis, std::acos(std::clamp(d.y, -1.0f, 1.0f)));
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
    m_settings.most = std::min(settings.most, 4096u);
}

void LimbState::drop(sim::PhysicsWorld& world, Giant& giant) {
    for (Limb& limb : giant.limbs) {
        if (limb.body == sim::k_no_body) continue;
        if (world.contains(limb.body)) world.remove(limb.body);
        m_owner.erase(limb.body);
        limb.body = sim::k_no_body;
    }
}

void LimbState::clear(PhysicsState& physics) {
    for (auto& [id, giant] : m_giants) drop(physics.world(), giant);
    m_giants.clear();
    m_owner.clear();
    const u64 made = m_stats.made;
    m_stats = {};
    m_stats.made = made;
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

void LimbState::update(const Around& around) {
    sim::PhysicsWorld& world = around.physics.world();
    if (!m_settings.on || !around.physics.simulating() || around.scene.identity() != m_scene) {
        m_scene = around.scene.identity();
        if (!m_giants.empty()) clear(around.physics);
        if (!m_settings.on || !around.physics.simulating()) return;
    }
    // The giants now, the nearest to the focus first.
    for (auto& [id, giant] : m_giants) giant.seen = false;
    m_order.clear();
    for (const auto& [id, serial] : around.animation.skinned()) {
        const world::Entity* e = around.scene.find(id);
        if (e == nullptr || !e->visible || e->body != world::BodyKind::none) continue;
        const MeshLibrary::Mesh* mesh = around.meshes.find_normalized(e->mesh);
        if (mesh == nullptr || mesh->skinned == nullptr || mesh->skinned->capsules.empty()) continue;
        const AnimationState::Animated* a = around.animation.find(id);
        if (a != nullptr && a->held_pose) continue; // (a ragdoll: its bones have bodies of their own)
        const float size = around.growth != nullptr ? around.growth->size(id) : 1.0f;
        const Vec3 s = e->transform.scale * (size > 0.0f ? size : 1.0f);
        const float scale = std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
        Giant* giant = nullptr;
        if (const auto it = m_giants.find(id); it != m_giants.end()) giant = &it->second;
        float thickest = 0.0f;
        if (giant != nullptr && giant->skinned == mesh->skinned) {
            thickest = giant->thickest;
        } else {
            const MeshLibrary::Skinned& sk = *mesh->skinned;
            for (const anim::BoneCapsule& b : sk.capsules) {
                if (b.joint < sk.rest_model.size()) thickest = std::max(thickest, b.radius * stretch(sk.rest_model[b.joint]));
            }
        }
        if (!std::isfinite(thickest * scale) || thickest * scale < m_settings.from_radius) continue;
        if (giant == nullptr) giant = &m_giants[id];
        if (giant->skinned != mesh->skinned) {
            drop(world, *giant);
            giant->skinned = mesh->skinned;
            giant->thickest = thickest;
            const MeshLibrary::Skinned& sk = *mesh->skinned;
            giant->limbs.assign(sk.capsules.size(), {});
            for (usize i = 0; i < sk.capsules.size(); ++i) {
                const anim::BoneCapsule& b = sk.capsules[i];
                Limb& limb = giant->limbs[i];
                limb.a = b.a;
                limb.b = b.b;
                if (!(length(b.b - b.a) > 1e-6f)) continue; // (a ball: a head, a chest)
                // To the joint it turns about, and to the nearest child's that has a bone of its own,
                // where the fitted ends stop within a radius and a half of them.
                const float near_enough = 1.5f * b.radius;
                const bool a_first = length(b.a) <= length(b.b);
                Vec3& inner = a_first ? limb.a : limb.b;
                Vec3& outer = a_first ? limb.b : limb.a;
                if (length(inner) <= near_enough) inner = {};
                float best = near_enough;
                for (const anim::BoneCapsule& other : sk.capsules) {
                    if (other.joint >= sk.skeleton.size() || other.joint >= sk.skeleton.rest.size() ||
                        sk.skeleton.parents[other.joint] != static_cast<i32>(b.joint)) {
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
        giant->seen = true;
        const DVec3 d = e->transform.position - around.focus;
        m_order.emplace_back(dot(d, d), id);
    }
    for (auto it = m_giants.begin(); it != m_giants.end();) {
        if (!it->second.seen) {
            drop(world, it->second);
            it = m_giants.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(m_order.begin(), m_order.end());
    const u64 made_before = m_stats.made;
    m_stats = {};
    m_stats.made = made_before;
    u32 made_now = 0;
    u32 room = m_settings.most;
    for (const auto& [distance, id] : m_order) {
        Giant& giant = m_giants[id];
        const MeshLibrary::Skinned& sk = *giant.skinned;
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
        const bool posed = a != nullptr && a->posed && a->skinned == giant.skinned && a->model.size() == sk.skeleton.size();
        const std::vector<Mat4>& model = posed ? a->model : sk.rest_model;
        // The hand it has out, and that hand's fingers: its palm stands for them.
        u32 hand = anim::k_no_reach_joint;
        if (around.hands != nullptr) {
            if (const HandState::Hand* h = around.hands->find(id)) hand = h->joints.hand[h->side];
        }
        u32 has = 0;
        for (usize i = 0; i < sk.capsules.size() && i < giant.limbs.size(); ++i) {
            const anim::BoneCapsule& b = sk.capsules[i];
            Limb& limb = giant.limbs[i];
            bool wanted = b.joint < model.size() && finite(root.position);
            float radius = 0.0f;
            DVec3 middle{};
            Vec3 way{0.0f, 1.0f, 0.0f};
            float half = 0.0f;
            if (wanted) {
                const Mat4& m = model[b.joint];
                radius = b.radius * stretch(m) * scale;
                const DVec3 pa = place(root, apply(m, limb.a));
                const DVec3 pb = place(root, apply(m, limb.b));
                const DVec3 ab = pb - pa;
                const double length = std::sqrt(dot(ab, ab));
                wanted = finite(pa) && finite(pb) && std::isfinite(radius) && radius >= m_settings.least_radius &&
                         radius <= 10000.0f && length < 1e6 && !(hand != anim::k_no_reach_joint && under(sk.skeleton, b.joint, hand));
                middle = (pa + pb) * 0.5;
                half = static_cast<float>(length * 0.5);
                if (length > 1e-6) {
                    way = {static_cast<float>(ab.x / length), static_cast<float>(ab.y / length), static_cast<float>(ab.z / length)};
                }
            }
            const bool have = limb.body != sim::k_no_body && world.contains(limb.body);
            if (!have && limb.body != sim::k_no_body) {
                m_owner.erase(limb.body); // (the world dropped it: simulation begun again)
                limb.body = sim::k_no_body;
            }
            if (!wanted) {
                if (have) {
                    world.remove(limb.body);
                    m_owner.erase(limb.body);
                    limb.body = sim::k_no_body;
                }
                continue;
            }
            const Quat turn = along_y(way);
            const bool resized = have && std::fabs(scale - limb.made_scale) > k_limb_change * limb.made_scale;
            if (have && !resized) {
                world.move_kinematic(limb.body, middle, turn);
                ++has;
                continue;
            }
            if (!have && room <= has) {
                ++m_stats.left_out;
                continue;
            }
            if (made_now >= k_limbs_a_frame) {
                // (Next frame: what it has keeps following meanwhile.)
                ++m_stats.waiting;
                if (have) {
                    world.move_kinematic(limb.body, middle, turn);
                    ++has;
                }
                continue;
            }
            if (have) {
                world.remove(limb.body);
                m_owner.erase(limb.body);
                limb.body = sim::k_no_body;
            }
            sim::BodyDesc desc;
            desc.parts.push_back({sim::CapsuleShape{half, radius}, {}, {}});
            desc.motion = sim::Motion::kinematic;
            desc.position = middle;
            desc.rotation = turn;
            desc.friction = 0.9f;
            desc.user = id;
            limb.body = world.add(desc);
            if (limb.body == sim::k_no_body) {
                ++m_stats.left_out; // (the world is full)
                continue;
            }
            limb.made_scale = scale;
            m_owner[limb.body] = id;
            ++made_now;
            ++m_stats.made;
            ++has;
        }
        room -= std::min(room, has);
        m_stats.bodies += has;
        if (has > 0) ++m_stats.giants;
    }
}

} // namespace giant::editor
