// PhysicsWorld on Jolt: layers, the job system bridge and the conversions.
#include "giant/sim/physics.h"

#include "hull_distance.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/world/water.h"

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/ConvexSupport.h>
#include <Jolt/Geometry/GJKClosestPoint.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/InternalEdgeRemovingCollector.h>
#include <Jolt/Physics/Collision/ManifoldBetweenTwoFaces.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <mutex>

namespace giant::sim {

namespace {

// --- Process-wide Jolt set-up (types, factory), counted by worlds ------------

std::mutex g_jolt_mutex;
int g_jolt_users = 0;

void jolt_trace(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    log_info("physics", text);
}

#if defined(JPH_ENABLE_ASSERTS)
// A check of Jolt's that failed, said as our own are: by itself it only stops there, without a word.
bool jolt_assert(const char* expression, const char* message, const char* file, JPH::uint line) {
    giant::detail::assert_failed(expression, message != nullptr ? message : "in Jolt", file, static_cast<int>(line));
    return true;
}
#endif

void jolt_acquire() {
    const std::lock_guard lock(g_jolt_mutex);
    if (g_jolt_users++ == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = jolt_trace;
#if defined(JPH_ENABLE_ASSERTS)
        JPH::AssertFailed = jolt_assert;
#endif
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
}

void jolt_release() {
    const std::lock_guard lock(g_jolt_mutex);
    if (--g_jolt_users == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

// --- Layers: what never moves, and what does ----------------------------------

namespace layers {
constexpr JPH::ObjectLayer fixed = 0;
constexpr JPH::ObjectLayer moving = 1;
constexpr JPH::uint count = 2;
} // namespace layers

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return layers::count; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(layer));
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer.GetValue() == layers::fixed ? "fixed" : "moving";
    }
#endif
};

class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer object, JPH::BroadPhaseLayer broad) const override {
        // Fixed things only meet moving ones.
        return object == layers::moving || broad.GetValue() == layers::moving;
    }
};

class ObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a == layers::moving || b == layers::moving;
    }
};

// --- Jolt's jobs on our job system --------------------------------------------

u32 awake(const JPH::PhysicsSystem& system) {
    return system.GetNumActiveBodies(JPH::EBodyType::RigidBody) + system.GetNumActiveBodies(JPH::EBodyType::SoftBody);
}

class JoltJobs final : public JPH::JobSystemWithBarrier {
public:
    explicit JoltJobs(giant::JobSystem& jobs) : JPH::JobSystemWithBarrier(JPH::cMaxPhysicsBarriers), m_jobs(jobs) {
        m_free.Init(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsJobs);
        m_held.reserve(JPH::cMaxPhysicsJobs);
    }
    ~JoltJobs() override { m_jobs.wait(m_group); }
    giant::JobSystem& jobs() const { return m_jobs; }
    JoltJobs(const JoltJobs&) = delete;
    JoltJobs& operator=(const JoltJobs&) = delete;

    // Runs (or waits for) what is still queued: a job a barrier's waiting
    // thread ran itself stays queued, holding its slot, until a worker gets
    // to it. Called after each step, so busy workers can never let those
    // pile up across steps and run the free list out.
    void drain() { m_jobs.wait(m_group); }

    // The next step begins on the calling thread alone: its jobs are not handed out but run by the barrier as
    // it waits for them.
    void begin_alone(const JPH::PhysicsSystem& system, u32 at_most) {
        m_system = &system;
        m_at_most = at_most;
        m_alone.store(true, std::memory_order_relaxed);
    }
    // A body was woken during a step. With more than `at_most` awake (what a blow wakes, a whole heap, is met
    // and solved in that same step) it is shared out after all: the jobs to come, and those held so far, as
    // Jolt counts them as at work and makes no others in their place.
    void woke() {
        // (Alone, only the calling thread is here; shared out, the workers are, and find it so.)
        if (!m_alone.load(std::memory_order_relaxed) || awake(*m_system) <= m_at_most) return;
        m_alone.store(false, std::memory_order_relaxed);
        for (Job* const held : m_held) {
            submit(held);
            held->Release();
        }
        m_held.clear();
    }
    // Whether the step stayed on the calling thread. The next is shared out unless begun alone.
    bool end_alone() {
        for (Job* const held : m_held) held->Release();
        m_held.clear();
        return m_alone.exchange(false, std::memory_order_relaxed);
    }

    int GetMaxConcurrency() const override { return static_cast<int>(m_jobs.worker_count()) + 1; }

    JPH::JobHandle CreateJob(const char* name, JPH::ColorArg color, const JobFunction& fn,
                             JPH::uint32 dependencies) override {
        JPH::uint32 index = m_free.ConstructObject(name, color, this, fn, dependencies);
        // Jolt asks for at most cMaxPhysicsJobs at once; more is a bug.
        GIANT_ASSERT(index != Free::cInvalidObjectIndex, "physics: out of jobs");
        Job* job = &m_free.Get(index);
        JPH::JobHandle handle(job); // a reference: the job may finish at once
        if (dependencies == 0) QueueJob(job);
        return handle;
    }

protected:
    void QueueJob(Job* job) override {
        if (!m_alone.load(std::memory_order_relaxed)) {
            submit(job);
            return;
        }
        job->AddRef(); // (its barrier has it too, and runs it once all it waits for is done)
        m_held.push_back(job);
    }
    void submit(Job* job) {
        job->AddRef();
        m_jobs.submit(m_group, [job] {
            job->Execute(); // a job already run (by a barrier's waiting thread) runs nothing
            job->Release();
        });
    }
    void QueueJobs(Job** jobs, JPH::uint count) override {
        for (JPH::uint i = 0; i < count; ++i) QueueJob(jobs[i]);
    }
    void FreeJob(Job* job) override { m_free.DestructObject(job); }

private:
    using Free = JPH::FixedSizeFreeList<Job>;
    giant::JobSystem& m_jobs;
    WaitGroup m_group;
    Free m_free;
    const JPH::PhysicsSystem* m_system = nullptr; // while a step runs alone
    u32 m_at_most = 0;
    std::vector<Job*> m_held; // so far this step, while it is alone
    std::atomic<bool> m_alone{false};
};

// --- Conversions --------------------------------------------------------------

JPH::Vec3 to_jolt(const Vec3& v) { return {v.x, v.y, v.z}; }
JPH::RVec3 to_jolt(const DVec3& v) { return {v.x, v.y, v.z}; }
JPH::Quat to_jolt(const Quat& q) { return JPH::Quat(q.x, q.y, q.z, q.w).Normalized(); }
Vec3 from_jolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
DVec3 from_jolt_r(JPH::RVec3Arg v) {
    return {static_cast<double>(v.GetX()), static_cast<double>(v.GetY()), static_cast<double>(v.GetZ())};
}
Quat from_jolt(JPH::QuatArg q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }

BodyId to_id(JPH::BodyID id) {
    // Jolt's invalid id is all ones: +1 wraps it to 0, k_no_body.
    return id.IsInvalid() ? k_no_body : id.GetIndexAndSequenceNumber() + 1u;
}
JPH::BodyID from_id(BodyId id) { return id == k_no_body ? JPH::BodyID() : JPH::BodyID(id - 1u); }

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w) &&
           q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w > 1e-12f;
}

// Smallest size a shape may have (metres): Jolt needs some volume.
constexpr float k_min_size = 1e-3f;

// Triangles as Jolt's mesh: points in one place are one (else every seam in how it is drawn would be an
// edge to catch on), and those solid from both sides twice over, the second time turned round with points
// of their own (an edge four triangles share would count as a sharp one). Null: none with any area.
JPH::RefConst<JPH::Shape> make_triangles(const TriangleShape& shape) {
    if (shape.corners.size() < 3 || shape.points.empty() || shape.points.size() > 0x3fffffffu) return nullptr;
    // (Sorted, not hashed: the same body from the same triangles on every machine.)
    std::vector<u32> order(shape.points.size());
    for (u32 i = 0; i < static_cast<u32>(order.size()); ++i) order[i] = i;
    const auto key = [&](u32 i) {
        const Vec3& p = shape.points[i];
        return std::make_tuple(p.x, p.y, p.z);
    };
    for (const Vec3& p : shape.points) {
        if (!finite(p)) return nullptr;
    }
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return key(a) < key(b); });
    std::vector<u32> one(order.size());
    JPH::VertexList points;
    points.reserve(shape.points.size());
    for (usize k = 0; k < order.size(); ++k) {
        const Vec3& p = shape.points[order[k]];
        if (k == 0 || key(order[k]) != key(order[k - 1])) points.push_back(JPH::Float3(p.x, p.y, p.z));
        one[order[k]] = static_cast<u32>(points.size() - 1);
    }
    JPH::IndexedTriangleList triangles;
    triangles.reserve(shape.corners.size() / 3);
    std::vector<u64> edges; // its ends, the lower first (30 bits each), and which way: a closed mesh has every one both ways
    if (!shape.both_sides) edges.reserve(shape.corners.size());
    for (usize t = 0; t + 2 < shape.corners.size(); t += 3) {
        u32 c[3];
        for (u32 k = 0; k < 3; ++k) {
            if (shape.corners[t + k] >= one.size()) return nullptr;
            c[k] = one[shape.corners[t + k]];
        }
        if (c[0] == c[1] || c[1] == c[2] || c[2] == c[0]) continue;
        triangles.push_back(JPH::IndexedTriangle(c[0], c[1], c[2]));
        if (shape.both_sides) continue;
        for (u32 k = 0; k < 3; ++k) {
            const u32 from = c[k], to = c[(k + 1) % 3];
            edges.push_back(u64{std::min(from, to)} << 31 | u64{std::max(from, to)} << 1 | u64{from > to});
        }
    }
    if (triangles.empty()) return nullptr;
    bool both = shape.both_sides.value_or(false);
    if (!shape.both_sides) {
        // (Sorted once, each beside its other way, not a search for each: checked iterators walk the whole
        // list for every search, many minutes for a ball of 65,000 triangles.)
        std::sort(edges.begin(), edges.end());
        for (usize k = 0; k < edges.size() && !both;) {
            const u64 edge = edges[k] >> 1;
            u64 ways = 0; // bit 0: from its lower end, bit 1: from its higher
            for (; k < edges.size() && edges[k] >> 1 == edge; ++k) ways |= u64{1} << (edges[k] & 1);
            both = ways != 3;
        }
    }
    if (both) {
        const u32 behind = static_cast<u32>(points.size());
        const usize front = triangles.size();
        points.reserve(usize{behind} * 2);
        for (u32 k = 0; k < behind; ++k) points.push_back(JPH::Float3(points[k]));
        triangles.reserve(front * 2);
        for (usize k = 0; k < front; ++k) {
            const JPH::IndexedTriangle t = triangles[k];
            triangles.push_back(JPH::IndexedTriangle(t.mIdx[0] + behind, t.mIdx[2] + behind, t.mIdx[1] + behind));
        }
    }
    // (The settings leave out what has no area and what is there twice.)
    const JPH::MeshShapeSettings settings(std::move(points), std::move(triangles));
    const JPH::ShapeSettings::ShapeResult made = settings.Create();
    return made.HasError() ? nullptr : made.Get();
}

JPH::RefConst<JPH::Shape> make_shape(const Shape& shape, bool moving) {
    if (const auto* triangles = std::get_if<TriangleShape>(&shape)) return moving ? nullptr : make_triangles(*triangles);
    JPH::ShapeSettings::ShapeResult result;
    if (const auto* box = std::get_if<BoxShape>(&shape)) {
        if (!finite(box->half_extents) || box->half_extents.x < 0.0f || box->half_extents.y < 0.0f ||
            box->half_extents.z < 0.0f) {
            return nullptr;
        }
        const Vec3 h{std::max(box->half_extents.x, k_min_size), std::max(box->half_extents.y, k_min_size),
                     std::max(box->half_extents.z, k_min_size)};
        // Convex radius at most a tenth of the smallest side, so thin slabs stay thin.
        const float radius = std::min(JPH::cDefaultConvexRadius, 0.1f * std::min({h.x, h.y, h.z}));
        result = JPH::BoxShapeSettings(to_jolt(h), radius).Create();
    } else if (const auto* sphere = std::get_if<SphereShape>(&shape)) {
        if (!std::isfinite(sphere->radius) || sphere->radius < 0.0f) return nullptr;
        result = JPH::SphereShapeSettings(std::max(sphere->radius, k_min_size)).Create();
    } else if (const auto* capsule = std::get_if<CapsuleShape>(&shape)) {
        if (!std::isfinite(capsule->half_height) || !std::isfinite(capsule->radius) ||
            capsule->radius < 0.0f || capsule->half_height < 0.0f) {
            return nullptr;
        }
        const float radius = std::max(capsule->radius, k_min_size);
        if (capsule->half_height < k_min_size) {
            result = JPH::SphereShapeSettings(radius).Create();
        } else {
            result = JPH::CapsuleShapeSettings(capsule->half_height, radius).Create();
        }
    } else if (const auto* convex = std::get_if<ConvexShape>(&shape)) {
        if (convex->points.size() < 4) return nullptr;
        JPH::Array<JPH::Vec3> points;
        points.reserve(convex->points.size());
        for (const Vec3& p : convex->points) {
            if (!finite(p)) return nullptr;
            points.push_back(to_jolt(p));
        }
        result = convex->rounding >= 0.0f && std::isfinite(convex->rounding)
                     ? JPH::ConvexHullShapeSettings(points, convex->rounding).Create()
                     : JPH::ConvexHullShapeSettings(points).Create();
        if (result.HasError()) {
            // Too thin or small for a hull (a sliver, a kit placed tiny): its box, no thinner than
            // the smallest one. (Left out, the parts after it would be counted wrong.)
            Vec3 low = convex->points.front(), high = low;
            for (const Vec3& p : convex->points) {
                low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
            }
            const JPH::RefConst<JPH::Shape> bounds = make_shape(BoxShape{(high - low) * 0.5f}, moving);
            if (bounds == nullptr) return nullptr;
            result = JPH::RotatedTranslatedShapeSettings(to_jolt((low + high) * 0.5f), JPH::Quat::sIdentity(), bounds).Create();
        }
    } else if (const auto* height = std::get_if<HeightShape>(&shape)) {
        // Fixed only: Jolt does not move height fields.
        if (moving || height->samples < 2 || !std::isfinite(height->spacing) || height->spacing < k_min_size ||
            height->heights.size() != static_cast<usize>(height->samples) * height->samples) {
            return nullptr;
        }
        // Jolt wants a sample count that its blocks (2 samples) divide: an odd
        // count gets one more row and column, without collision.
        const u32 n = height->samples + (height->samples % 2u);
        std::vector<float> samples(static_cast<usize>(n) * n, JPH::HeightFieldShapeConstants::cNoCollisionValue);
        bool any = false;
        for (u32 j = 0; j < height->samples; ++j) {
            for (u32 i = 0; i < height->samples; ++i) {
                const float h = height->heights[static_cast<usize>(j) * height->samples + i];
                if (std::isfinite(h)) {
                    samples[static_cast<usize>(j) * n + i] = h;
                    any = true;
                } else if (!std::isnan(h)) {
                    return nullptr; // an infinity is a mistake, not a hole
                }
            }
        }
        if (!any) return nullptr;
        JPH::HeightFieldShapeSettings settings(samples.data(), JPH::Vec3::sZero(),
                                               JPH::Vec3(height->spacing, 1.0f, height->spacing), n);
        settings.mBitsPerSample = 16; // millimetres over a few hundred metres of relief
        settings.mBlockSize = 2;
        result = settings.Create();
    }
    if (result.HasError()) return nullptr;
    return result.Get();
}

// Which part of a body's shape a contact is on (a compound's part, else 0).
u32 part_of(const JPH::Body& body, const JPH::SubShapeID& id) {
    const JPH::Shape* shape = body.GetShape();
    if (shape->GetType() != JPH::EShapeType::Compound) return 0;
    JPH::SubShapeID rest;
    return static_cast<const JPH::CompoundShape*>(shape)->GetSubShapeIndexFromID(id, rest);
}

// Collects hard new contacts during a step (on any of the threads it runs on).
class HitListener final : public JPH::ContactListener {
public:
    float min_impulse = 50.0f;
    // Under this height dynamic bodies pass through each other (PhysicsWorld::fall_floor; set between steps).
    float fallen_under = -std::numeric_limits<float>::infinity();

    JPH::ValidateResult OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg,
                                          const JPH::CollideShapeResult&) override {
        const bool fallen = a.IsDynamic() && b.IsDynamic() && static_cast<float>(a.GetPosition().GetY()) < fallen_under &&
                            static_cast<float>(b.GetPosition().GetY()) < fallen_under;
        return fallen ? JPH::ValidateResult::RejectAllContactsForThisBodyPair
                      : JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings&) override {
        if (manifold.mRelativeContactPointsOn1.empty()) return;
        if (!a.IsDynamic() && !b.IsDynamic()) return;
        // Two bones of one ragdoll folding onto each other: no hit to report.
        const JPH::CollisionGroup& ga = a.GetCollisionGroup();
        const JPH::CollisionGroup& gb = b.GetCollisionGroup();
        if (ga.GetGroupFilter() != nullptr && ga.GetGroupFilter() == gb.GetGroupFilter()) return;
        const JPH::RVec3 point = manifold.GetWorldSpaceContactPointOn1(0);
        // What it takes to stop each body at the point, along the normal:
        // its mass and, as it turns, its inertia (a long log struck at its
        // tip is stopped far more easily than its mass says).
        const auto inverse = [&](const JPH::Body& body) {
            if (!body.IsDynamic()) return 0.0f;
            const JPH::Vec3 r(point - body.GetCenterOfMassPosition());
            const JPH::Vec3 rn = r.Cross(manifold.mWorldSpaceNormal);
            return body.GetMotionProperties()->GetInverseMass() + rn.Dot(body.GetInverseInertia() * rn);
        };
        const float inverse_a = inverse(a);
        const float inverse_b = inverse(b);
        if (!(inverse_a + inverse_b > 0.0f)) return;
        // Closing speed along the normal (a's point toward b's).
        const float closing = (a.GetPointVelocity(point) - b.GetPointVelocity(point)).Dot(manifold.mWorldSpaceNormal);
        const float impulse = closing / (inverse_a + inverse_b);
        if (!(impulse >= min_impulse)) return;
        ContactHit hit;
        hit.a = to_id(a.GetID());
        hit.b = to_id(b.GetID());
        hit.part_a = part_of(a, manifold.mSubShapeID1);
        hit.part_b = part_of(b, manifold.mSubShapeID2);
        hit.impulse = impulse;
        hit.point = from_jolt_r(point);
        hit.normal = from_jolt(manifold.mWorldSpaceNormal);
        if (a.IsDynamic()) {
            hit.velocity_a = from_jolt(a.GetLinearVelocity());
            hit.turning_a = from_jolt(a.GetAngularVelocity());
        }
        if (b.IsDynamic()) {
            hit.velocity_b = from_jolt(b.GetLinearVelocity());
            hit.turning_b = from_jolt(b.GetAngularVelocity());
        }
        add(hit);
    }

    void add(const ContactHit& hit) {
        const std::lock_guard lock(m_mutex);
        m_hits.push_back(hit);
    }

    // The hits since the last take, in a fixed order (workers find them in any).
    void take(std::vector<ContactHit>& out) {
        const std::lock_guard lock(m_mutex);
        out.insert(out.end(), m_hits.begin(), m_hits.end());
        m_hits.clear();
    }

private:
    std::mutex m_mutex;
    std::vector<ContactHit> m_hits;
};

} // namespace

// --- Shapes made ahead --------------------------------------------------------

// A body's shape as Jolt holds it.
struct PreparedShapeData {
    JPH::RefConst<JPH::Shape> shape;
};

namespace {

bool valid_desc(const BodyDesc& d) {
    return finite(d.position) && finite(d.rotation) && finite(d.linear_velocity) && finite(d.angular_velocity) &&
           std::isfinite(d.mass) && d.mass >= 0.0f && std::isfinite(d.friction) && std::isfinite(d.restitution);
}

bool placed(const Part& p) { return p.offset != Vec3{} || !(p.rotation == Quat{}); }

JPH::RefConst<JPH::Shape> part_shape(const Part& p, bool moving) {
    return p.ready.valid() ? p.ready.data()->shape : make_shape(p.shape, moving);
}

// The body's parts as one shape: a part alone, a part moved or turned, or a
// compound of what parts could be made. Null when none could.
JPH::RefConst<JPH::Shape> body_shape(const BodyDesc& d) {
    if (d.parts.empty()) return nullptr;
    const bool moving = d.motion != Motion::fixed;
    if (d.parts.size() == 1 && !placed(d.parts[0])) return part_shape(d.parts[0], moving);
    if (d.parts.size() == 1) {
        JPH::RefConst<JPH::Shape> inner = part_shape(d.parts[0], moving);
        if (inner == nullptr || !finite(d.parts[0].offset) || !finite(d.parts[0].rotation)) return nullptr;
        JPH::ShapeSettings::ShapeResult r =
            JPH::RotatedTranslatedShapeSettings(to_jolt(d.parts[0].offset), to_jolt(d.parts[0].rotation), inner)
                .Create();
        return r.HasError() ? nullptr : r.Get();
    }
    JPH::StaticCompoundShapeSettings compound;
    u32 made = 0;
    for (const Part& p : d.parts) {
        JPH::RefConst<JPH::Shape> inner = part_shape(p, moving);
        if (inner == nullptr || !finite(p.offset) || !finite(p.rotation)) continue; // left out, not the whole body
        compound.AddShape(to_jolt(p.offset), to_jolt(p.rotation), inner);
        ++made;
    }
    if (made == 0) return nullptr;
    JPH::ShapeSettings::ShapeResult r = compound.Create();
    return r.HasError() ? nullptr : r.Get();
}

// Counts this world among Jolt's users for as long as it lives (first in
// Impl: set up before, and torn down after, everything else).
struct JoltUser {
    JoltUser() { jolt_acquire(); }
    ~JoltUser() { jolt_release(); }
    JoltUser(const JoltUser&) = delete;
    JoltUser& operator=(const JoltUser&) = delete;
};

bool valid_character(const CharacterDesc& d) {
    return finite(d.position) && std::isfinite(d.height) && std::isfinite(d.radius) &&
           std::isfinite(d.max_slope_degrees) && std::isfinite(d.step_height) && std::isfinite(d.mass) &&
           std::isfinite(d.strength) && d.radius >= 0.05f && d.height >= 2.0f * d.radius + 0.01f &&
           d.height <= 100.0f && d.max_slope_degrees >= 0.0f && d.max_slope_degrees <= 89.0f &&
           d.step_height >= 0.0f && d.step_height <= 0.5f * d.height && d.mass > 0.0f && d.strength >= 0.0f &&
           std::isfinite(d.swim_depth) && d.swim_depth > 0.0f &&
           std::isfinite(d.swim_speed) && d.swim_speed >= 0.0f && d.swim_speed <= 100.0f;
}

// Fastest a character is told to go, jump or fall (metres a second): far
// past running, within what Jolt keeps exact.
constexpr float k_max_character_speed = 100.0f;

bool valid_input(const CharacterInput& in) {
    return finite(in.velocity) && std::fabs(in.velocity.x) <= k_max_character_speed &&
           std::fabs(in.velocity.y) <= k_max_character_speed && std::fabs(in.velocity.z) <= k_max_character_speed &&
           std::isfinite(in.acceleration) && in.acceleration >= 0.0f &&
           std::isfinite(in.air_acceleration) && in.air_acceleration >= 0.0f;
}

// A capsule standing on the origin (the character's feet).
JPH::RefConst<JPH::Shape> standing_capsule(float height, float radius) {
    const float half = 0.5f * height;
    JPH::ShapeSettings::ShapeResult capsule = JPH::CapsuleShapeSettings(half - radius, radius).Create();
    if (capsule.HasError()) return nullptr;
    JPH::ShapeSettings::ShapeResult r =
        JPH::RotatedTranslatedShapeSettings(JPH::Vec3(0.0f, half, 0.0f), JPH::Quat::sIdentity(), capsule.Get())
            .Create();
    return r.HasError() ? nullptr : r.Get();
}

// `from` moved toward `to` by at most `step`.
JPH::Vec3 approach(JPH::Vec3Arg from, JPH::Vec3Arg to, float step) {
    const JPH::Vec3 d = to - from;
    const float length = d.Length();
    return length <= step || length < 1e-6f ? JPH::Vec3(to) : from + d * (step / length);
}

// How long a jump asked for in the air waits for the ground (seconds).
constexpr float k_jump_wait = 0.2f;

// Water (set_water): its density (kg per cubic metre), how it drags a
// body (Jolt's factors: through it, and turning in it, then a share of its
// speed against the water lost each second, by how much of it is under), and a swimmer's
// way through it: speeding up or slowing (m/s^2, across; up and down, and
// more the faster, so a fall into deep water stops within metres), floating up with no
// input (m/s), how hard it is held at the surface (per second), and how
// much shallower than swim_depth it stops swimming (no flicker at a shelf).
constexpr float k_water_density = 1000.0f;
constexpr float k_water_drag = 0.5f;
constexpr float k_water_turn_drag = 0.05f;
constexpr float k_water_damping = 3.0f; // per second, half or more under
// A space under something fixed with a floor this near (m) is a room the
// water does not reach (Impl::roofed).
constexpr float k_water_room_height = 6.0f;
constexpr float k_swim_acceleration = 4.0f;
constexpr float k_swim_vertical_acceleration = 15.0f;
constexpr float k_swim_drag = 0.5f; // per metre: a person's drag over their weight
constexpr float k_swim_float_up = 0.6f;
constexpr float k_parting_speed = 0.5f; // metres a second two who went past each other drift apart, in each other still
constexpr float k_swim_hold = 3.0f;
constexpr float k_swim_leave = 0.3f;
// Swimming out onto an edge (swim_out): one this much over its feet (m, or
// its step height if more) and up to this much over the surface
// (and shallow enough there to stand: under the surface by less than where
// it stops swimming).
constexpr float k_swim_out_least = 0.25f;
constexpr float k_swim_out_over = 0.4f;
// Wading: slowed from this depth (m) on, to k_wade_slowest of its speed at swim_depth.
constexpr float k_wade_from = 0.3f;
constexpr float k_wade_slowest = 0.5f;

float approach(float from, float to, float step) {
    return from < to ? std::min(from + step, to) : std::max(from - step, to);
}

// How deep a character swims: its swim_depth, at most three quarters of
// its height (a small one swims in shallower water).
float swim_depth(const CharacterDesc& d) { return std::min(d.swim_depth, 0.75f * d.height); }

} // namespace

// --- The world ----------------------------------------------------------------

// So many steps in a row the calling thread ran alone took longer than PhysicsSettings::alone_ms: few things
// are awake, but costly ones, so the next steps are shared out among the workers, then it is tried alone
// again. (A single long one is a world's first, or a thread put aside for a moment by the system.)
constexpr u32 k_long_alone = 3;
constexpr u32 k_shared_steps = 120;
constexpr JPH::uint k_tether_rounds = 20; // solver rounds where one pulls (heavy things hung from light ones)
constexpr float k_tether_swing_loss = 0.25f; // a second
constexpr float k_tether_turn_loss = 1.0f;
constexpr float k_tether_still = 0.05f; // m/s
constexpr float k_tether_rest = 1.5f;   // seconds slower than that before it may sleep
constexpr float k_tether_stir = 0.5f;  // m/s, and seconds slower than that: what still wobbles then is soon stilled
constexpr float k_tether_quiet = 20.0f;
constexpr float k_tether_slip = 0.01f;  // metres past its tether what sleeps is woken at
constexpr float k_tether_haul = 2.0f;   // m/s one past its length is brought in at, at most: near it
constexpr float k_tether_haul_far = 5.0f; // and far off, slower and slower as it nears
constexpr float k_tether_haul_slow = 8.0f; // m/s its ends go at past each other, for that
constexpr float k_tether_strain = 0.3f; // seconds past its length and no nearer to it before one gives way
constexpr float k_tether_gave = 5.0f;   // seconds after that what it holds is still slowed as then
constexpr float k_tether_gave_loss = 6.0f; // this much a second
constexpr float k_tether_give = 0.2f;   // m/s it is brought in at then
constexpr float k_tether_give_least = 0.02f; // and, if it stays so, in the end
constexpr u32 k_tether_tries = 4;
constexpr float k_tether_give_pull = 1.5f; // m/s a step it can change what it holds by then
constexpr float k_tether_haul_pull = 20.0f; // and before, past its length
constexpr float k_tether_leap = 150.0f; // m/s: an end in the world that went faster was put there
// What a tether holds up is at most this many times as heavy as what it is tied to between (made heavier for it).
constexpr float k_tether_jump = 3.0f;   // m/s: one that went that much faster than in the call before, too
constexpr float k_tether_goes = 0.3f;  // seconds its speed is reckoned over, for that
constexpr float k_tether_fitful = 0.5f;
constexpr float k_tether_idle = 0.1f;  // and standing still this long, it stands
constexpr float k_tether_ratio = 50.0f;
constexpr double k_far_off = 1.0e8;   // metres: no place farther out
constexpr float k_far_local = 1.0e5f; // metres: none on a body

// (The padding Jolt's aligned vectors bring is meant: C4324.)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
// A tether (set_tethers) among Jolt's constraints, solved with the contacts. Jolt's own distance constraint
// can't have its end in the world moved, and lets a slack one stretch for a step before it holds.
class TetherConstraint final : public JPH::TwoBodyConstraint {
  public:
    JPH_OVERRIDE_NEW_DELETE

    // (The first end in the world: one = Body::sFixedToWorld, its place in m_at. Else both on bodies.)
    TetherConstraint(JPH::Body& one, JPH::Body& two, const JPH::TwoBodyConstraintSettings& settings, float length)
        : TwoBodyConstraint(one, two, settings), m_length(length) {}

    // Of end k: metres from the body's position, turned with it; or in the world.
    void set_local(u32 k, JPH::Vec3 local) {
        const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
        m_local[k] = local - b.GetShape()->GetCenterOfMass();
    }
    void set_length(float length) { m_length = length; }
    // An end in the world, put there; or to go there over the next `call`'s steps.
    void put(u32 k, JPH::RVec3 at) {
        m_world[k] = true;
        m_at[k] = m_to[k] = at;
        m_speed[k] = JPH::Vec3::sZero();
    }
    void send(u32 k, JPH::RVec3 to) { m_to[k] = to; }
    // A call of `seconds` begins.
    void call(float seconds) {
        for (u32 k = 0; k < 2; ++k) {
            if (!m_world[k]) continue;
            const JPH::Vec3 went = JPH::Vec3(m_to[k] - m_at[k]) / seconds;
            m_speed[k] = went;
            // (Put there at once, by an edit or an undo: what hangs on it is not flung after it. What goes there goes
            // on much as in the last call, of one step or two, or as it has on the whole: moved every few frames, or
            // after a hitch, it is where it was put and goes on at that.)
            const auto as = [&](const JPH::Vec3& before) {
                const float jump = std::max(k_tether_jump, 1.25f * before.Length());
                return (went - before).LengthSq() <= jump * jump;
            };
            if (went.LengthSq() > k_tether_leap * k_tether_leap) {
                put(k, m_to[k]);
                m_went[k] = m_goes[k] = JPH::Vec3::sZero();
                continue;
            }
            const bool moved = went.LengthSq() > 1.0e-4f;
            const auto stands = [&] { // (what it did before is over: the next is a first one again)
                m_goes[k] = JPH::Vec3::sZero();
                m_fitful[k] = 0.0f;
                m_moves[k] = 0;
            };
            if (moved && m_idle[k] > k_tether_idle) stands();
            m_idle[k] = moved ? 0.0f : m_idle[k] + seconds;
            const bool jumps = !as(m_went[k]) && !as(m_goes[k]);
            if (m_fitful[k] <= 0.0f) {
                m_moves[k] = 0;
                m_went_on[k] = m_goes[k];
            }
            m_fitful[k] = jumps ? k_tether_fitful : m_fitful[k] - seconds;
            if (jumps) { // (farther past its length for that, it is not stuck)
                m_gives_way = false;
                m_strained = m_hard = m_over_then = 0.0f;
            }
            m_moves[k] += moved ? 1u : 0u;
            if (m_idle[k] > k_tether_idle) {
                stands();
            } else if (moved && (went - m_went[k]).LengthSq() <= std::max(1.0f, 0.0625f * went.LengthSq())) {
                m_goes[k] = went; // (twice alike: it goes at that)
                m_fitful[k] = 0.0f;
            }
            if (m_fitful[k] > 0.0f) {
                // (Moved once or twice, an edit and its undo, it is no faster for that.)
                m_speed[k] = m_moves[k] > 2 ? m_goes[k] : m_went_on[k];
                m_at[k] = m_to[k] - m_speed[k] * seconds;
            }
            m_went[k] = went;
            m_goes[k] += std::min(seconds / k_tether_goes, 1.0f) * (went - m_goes[k]);
        }
    }
    bool holds(const JPH::BodyID& body) const { return mBody1->GetID() == body || mBody2->GetID() == body; }
    // How it pulled in the last step (kg m/s), and how far from its body's middle it holds end k.
    float pull() const { return m_pull; }
    bool gives_way() const { return m_gives_way; }
    // How fast an end goes that is on no dynamic body, if one is.
    std::optional<JPH::Vec3> held_at() const {
        for (u32 k = 0; k < 2; ++k) {
            if (m_world[k] || !(k == 0 ? mBody1 : mBody2)->IsDynamic()) return own_speed(k);
        }
        return std::nullopt;
    }
    // Given way, and coming on as it is let: nothing in its way.
    bool comes_on() const { return m_gives_way && m_comes; }
    // What holds up all that is tied together (kg m/s a step): some times that, it may always pull.
    void may_pull(float hold) { m_hold = hold; }
    float arm(u32 k) const { return m_world[k] ? 0.0f : m_local[k].Length(); }
    // How far apart its ends will be, end k where it is sent.
    float apart(u32 k) const { return JPH::Vec3(m_to[k] - place(1 - k)).Length(); }

    JPH::EConstraintSubType GetSubType() const override { return JPH::EConstraintSubType::User1; }
    void NotifyShapeChanged(const JPH::BodyID& body, JPH::Vec3Arg moved) override {
        if (mBody1->GetID() == body) m_local[0] -= moved;
        if (mBody2->GetID() == body) m_local[1] -= moved;
    }
    void ResetWarmStart() override { m_pull = 0.0f; }
    // Before a step, on the thread that steps: its ends in the world go on, what swings on it slows (the air, and
    // the rope's own stiffness), and whether it gives way is found. (Not in the step's setting up: Jolt adds its
    // fall to every speed at the same time, on another thread.) `ties[k]`: how many tethers hold body k.
    // As if it had never given way: what it could not have may be there to be had now (what else pulled at its
    // ends let go, or something stirred them).
    void anew() {
        m_gives_way = false;
        m_waited = m_tries = m_free = m_frees = 0;
        m_strained = m_hard = m_over_then = 0.0f;
    }
    // `alone`: no other pulls at what it holds.
    // `held[k]`: what body k hangs from, straight or by others, goes at this (null: it hangs from nothing).
    void before_step(float dt, const u32 (&ties)[2], bool alone, const JPH::Vec3* const (&held)[2]) {
        for (u32 k = 0; k < 2; ++k) {
            if (m_world[k]) m_at[k] += m_speed[k] * dt;
        }
        // (Asleep, it pulls nothing. What wakes it may have cleared its way.)
        const auto awake = [](const JPH::Body& b) { return b.IsDynamic() && b.IsActive(); };
        if (!awake(*mBody1) && !awake(*mBody2)) {
            m_slept = true;
            return;
        }
        if (m_slept) anew();
        m_slept = false;
        const float over = measure() - m_length;
        // Two that pull against each other can't both be had, nor can one whose load is stuck fast: past its
        // length and getting no nearer to it, one gives way. (Pulling on and on, it would fling what is between
        // them off sideways, where both would be had.)
        if (over < k_tether_near) {
            m_strained = m_hard = 0.0f;
            m_gives_way = false;
            m_over_then = 0.0f;
            m_within += dt;
            if (m_within > k_tether_gave) m_tries = m_frees = 0; // (not for swinging through)
        } else {
            m_within = 0.0f;
            m_strained += dt;
            m_hard = std::max(m_hard, m_pull);
            if (m_strained >= k_tether_strain) {
                const float nearer = m_over_then - over;
                if (m_gives_way) {
                    // (Less and less while it stays so: then they rest. Freed, it comes on.)
                    if (nearer >= 0.5f * m_give * m_strained && m_tries < k_tether_tries) {
                        m_gives_way = false;
                        ++m_tries;
                    }
                    // (Coming on all along at the pace it is let, nothing holds it any more: it pulls in earnest again,
                    // after longer each time.)
                    m_comes = m_over_last - over > 0.5f * m_give * m_strained;
                    m_free = alone && m_comes ? m_free + 1 : 0;
                    m_give = std::max(0.8f * m_give, k_tether_give_least);
                    if (m_gives_way && m_tries >= k_tether_tries && m_free >= 3 + m_frees) {
                        m_gives_way = false;
                        m_frees += 2;
                    }
                    // (A few times it pulls in earnest again: what was in the way may be gone, or give in.)
                    if (m_gives_way && ++m_waited > 2 * m_tries + 1 && m_tries < k_tether_tries) {
                        m_gives_way = false;
                        ++m_tries;
                    }
                } else {
                    // (One wound in, or whose end goes away from it, is as far past it too, and pulls no harder
                    // than what it holds weighs, or a little more.)
                    m_gives_way = m_over_then > 0.0f && (m_hard > 3.0f * m_hold || over > 0.5f) &&
                                  nearer < std::min(0.1f * m_over_then, 0.3f * k_tether_haul * m_strained);
                    m_give = k_tether_give;
                    m_waited = m_free = 0;
                }
                // (The nearest it has been: what swings about comes nearer and goes off again. It is forgotten slowly.)
                m_over_then = m_over_then <= 0.0f || nearer > 0.0f ? over : m_over_then - 0.05f * nearer;
                m_over_last = over;
                m_strained = 0.0f;
                m_hard = 0.0f;
            } else if (m_over_then <= 0.0f) {
                m_over_then = over;
            }
        }
        // (Brought in fast only what goes slowly: what is swung about is not to be swung faster.)
        m_hauls = JPH::Vec3(end_speed(1) - end_speed(0)).LengthSq() < k_tether_haul_slow * k_tether_haul_slow ? k_tether_haul_far : k_tether_haul;
        // (And what goes fast is caught up with sooner, in proportion: after a hitch it is metres ahead.)
        m_hauls += 0.5f * std::max(own_speed(0).Length(), own_speed(1).Length());
        m_gave = m_gives_way ? k_tether_gave : std::max(m_gave - dt, 0.0f);
        // (To try again; and hung from an end that creeps, not to stop and start.)
        const bool creeps = m_pull > 0.0f && std::max(m_speed[0].LengthSq(), m_speed[1].LengthSq()) > 1.0e-6f;
        if ((m_gives_way && m_tries < k_tether_tries) || creeps) stay_awake();
        if (m_pull <= 0.0f) return;
        const float loss = std::min((m_gave > 0.0f || m_quiet >= k_tether_quiet ? k_tether_gave_loss : k_tether_swing_loss) * dt, 1.0f);
        // What is lost of `past`, how fast an end goes past the other: across the rope. (Two that hold a thing
        // between them: along them too, or it would sway to and fro between the two.)
        const auto lost = [&](JPH::Vec3 past, u32 on) {
            if (m_gave <= 0.0f) past -= past.Dot(m_along) * m_along;
            return loss / static_cast<float>(std::max(on, 1u)) * past;
        };
        const bool both = held[0] == nullptr && held[1] == nullptr && mBody1->IsDynamic() && mBody2->IsDynamic();
        const auto against = [&](u32 k) { // what body k's speed is measured against: the other end's own, or what it hangs from
            if (!(k == 0 ? mBody2 : mBody1)->IsDynamic()) return own_speed(1 - k);
            const JPH::Vec3* const goes = held[k] != nullptr ? held[k] : held[1 - k];
            return goes != nullptr ? *goes : JPH::Vec3::sZero();
        };
        bool swings = false, stirs = false;
        for (u32 k = 0; k < 2; ++k) {
            JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
            if (!b.IsDynamic() || !b.IsActive()) continue;
            JPH::MotionProperties& m = *b.GetMotionProperties();
            JPH::Vec3 past = b.GetLinearVelocity() - against(k);
            if (m_gave <= 0.0f) past -= past.Dot(m_along) * m_along;
            swings = swings || past.LengthSq() > k_tether_still * k_tether_still;
            if (!both) {
                stirs = stirs || past.LengthSq() > k_tether_stir * k_tether_stir;
                m.SetLinearVelocity(b.GetLinearVelocity() - lost(past, ties[k]));
            }
            m.SetAngularVelocity(b.GetAngularVelocity() * (1.0f - std::min(k_tether_turn_loss * dt, 1.0f) / static_cast<float>(std::max(ties[k], 1u))));
        }
        if (both) { // (as much to the one as from the other: a lamp hung on a cart does not brake the cart)
            const JPH::Vec3 past = mBody1->GetLinearVelocity() - mBody2->GetLinearVelocity();
            stirs = past.LengthSq() > k_tether_stir * k_tether_stir;
            const JPH::Vec3 off = lost(past, std::max(ties[0], ties[1]));
            JPH::MotionProperties& one = *mBody1->GetMotionProperties();
            JPH::MotionProperties& two = *mBody2->GetMotionProperties();
            const float of_one = one.GetInverseMass() / (one.GetInverseMass() + two.GetInverseMass());
            if (mBody1->IsActive()) one.SetLinearVelocity(mBody1->GetLinearVelocity() - of_one * off);
            if (mBody2->IsActive()) two.SetLinearVelocity(mBody2->GetLinearVelocity() + (1.0f - of_one) * off);
        }
        // Slow at the end of a swing is not at rest: asleep there, it would hang askew.
        m_still = swings ? 0.0f : m_still + dt;
        m_quiet = stirs ? 0.0f : m_quiet + dt;
        if (m_still >= k_tether_rest) return;
        stay_awake();
    }
    // (Reads no speeds, for that reason.)
    void SetupVelocityConstraint(float dt) override {
        const float apart = measure();
        m_holds = apart > 1.0e-4f;
        if (!m_holds) {
            m_pull = 0.0f;
            return;
        }
        // How fast its ends may part: up to its length by the step's end; past it, they come together (the last
        // two centimetres are left to SolvePositionConstraint, which gives no speed).
        const float room = (m_length - apart) / dt;
        const float past = 0.1f * (room + 0.02f / dt);
        m_most = room >= 0.0f ? room : std::clamp(past, m_gives_way ? -m_give : -std::clamp(1.5f * (apart - m_length), k_tether_haul, m_hauls), 0.0f);
        m_hardest = m_gives_way ? k_tether_give_pull : apart > m_length + k_tether_near ? k_tether_haul_pull : 0.0f;
        weigh();
    }
    void WarmStartVelocityConstraint(float ratio) override {
        m_pull *= m_gives_way ? 0.9f * ratio : ratio;
        if (m_holds && m_pull > 0.0f) tug(m_pull);
    }
    bool SolveVelocityConstraint(float) override {
        if (!m_holds) return false;
        const float parting = speed_of(1) - speed_of(0);
        float more = std::max((parting - m_most) * m_mass, -m_pull);
        // (Past its length, no harder than brings it in: two that can't both be had would pull harder and harder.)
        if (m_hardest > 0.0f) more = std::min(more, std::max(std::max(m_hardest * m_mass, (m_gives_way ? 6.0f : 10.0f) * m_hold) - m_pull, 0.0f));
        if (more == 0.0f) return false;
        m_pull += more;
        tug(more);
        return true;
    }
    bool SolvePositionConstraint(float, float share) override {
        const float over = measure() - m_length;
        // (Far past it: brought in at a pace, by its speed, not put there.)
        if (over <= 0.0f || over > k_tether_put || m_gives_way) return false;
        weigh();
        const float by = share * over * m_mass;
        for (u32 k = 0; k < 2; ++k) {
            JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
            if (!b.IsDynamic()) continue;
            const float way = k == 0 ? by : -by;
            b.AddPositionStep((way * b.GetMotionProperties()->GetInverseMass()) * m_along);
            b.AddRotationStep(way * m_turned[k]);
        }
        return true;
    }
#ifdef JPH_DEBUG_RENDERER
    void DrawConstraint(JPH::DebugRenderer*) const override {}
#endif
    JPH::Ref<JPH::ConstraintSettings> GetConstraintSettings() const override { return nullptr; }
    JPH::Mat44 GetConstraintToBody1Matrix() const override { return JPH::Mat44::sTranslation(m_local[0]); }
    JPH::Mat44 GetConstraintToBody2Matrix() const override { return JPH::Mat44::sTranslation(m_local[1]); }

  private:
    void stay_awake() {
        for (JPH::Body* b : {mBody1, mBody2}) {
            if (b->IsDynamic() && b->IsActive()) b->ResetSleepTimer();
        }
    }
    static constexpr float k_tether_put = 0.25f;  // metres
    static constexpr float k_tether_near = 0.02f; // metres
    JPH::RVec3 place(u32 k) const {
        if (m_world[k]) return m_at[k];
        const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
        return b.GetCenterOfMassPosition() + b.GetRotation() * m_local[k];
    }
    float measure() {
        const JPH::RVec3 one = place(0), two = place(1);
        const JPH::Vec3 between(two - one);
        const float apart = between.Length();
        if (apart > 1.0e-4f) m_along = between / apart;
        m_arm[0] = m_world[0] ? JPH::Vec3::sZero() : JPH::Vec3(one - mBody1->GetCenterOfMassPosition());
        m_arm[1] = m_world[1] ? JPH::Vec3::sZero() : JPH::Vec3(two - mBody2->GetCenterOfMassPosition());
        return apart;
    }
    // What a pull along it does to each body, and how much pull a metre a second of parting takes.
    void weigh() {
        float gives = 0.0f;
        for (u32 k = 0; k < 2; ++k) {
            const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
            m_turned[k] = JPH::Vec3::sZero();
            if (!b.IsDynamic()) continue;
            const JPH::MotionProperties& m = *b.GetMotionProperties();
            const JPH::Vec3 turn = m_arm[k].Cross(m_along);
            m_turned[k] = m.MultiplyWorldSpaceInverseInertiaByVector(b.GetRotation(), turn);
            gives += m.GetInverseMass() + turn.Dot(m_turned[k]);
        }
        m_mass = gives > 0.0f ? 1.0f / gives : 0.0f;
    }
    // How fast an end goes that no tether pulls (one in the world, or on what is not dynamic).
    JPH::Vec3 own_speed(u32 k) const {
        if (m_world[k]) return m_speed[k];
        const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
        return b.IsKinematic() ? b.GetPointVelocityCOM(m_arm[k]) : JPH::Vec3::sZero();
    }
    JPH::Vec3 end_speed(u32 k) const {
        const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
        return b.IsDynamic() ? b.GetPointVelocityCOM(m_arm[k]) : own_speed(k);
    }
    float speed_of(u32 k) const {
        if (m_world[k]) return m_speed[k].Dot(m_along);
        const JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
        return b.IsStatic() ? 0.0f : b.GetPointVelocityCOM(m_arm[k]).Dot(m_along);
    }
    void tug(float by) {
        for (u32 k = 0; k < 2; ++k) {
            JPH::Body& b = k == 0 ? *mBody1 : *mBody2;
            if (!b.IsDynamic()) continue;
            const float way = k == 0 ? by : -by;
            JPH::MotionProperties& m = *b.GetMotionProperties();
            m.AddLinearVelocityStep((way * m.GetInverseMass()) * m_along);
            m.AddAngularVelocityStep(way * m_turned[k]);
        }
    }

    JPH::RVec3 m_at[2] = {JPH::RVec3::sZero(), JPH::RVec3::sZero()};
    JPH::Vec3 m_local[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()};
    JPH::Vec3 m_arm[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()};
    JPH::Vec3 m_turned[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()}; // the spin a pull of 1 gives each
    JPH::Vec3 m_along = JPH::Vec3::sAxisY(); // from the first end to the second
    float m_mass = 0.0f;
    float m_most = 0.0f; // m/s they may part at
    float m_hardest = 0.0f; // m/s a step it can change what it holds by (0: any)
    bool m_gives_way = false;
    bool m_comes = false;
    bool m_slept = false; // when last looked at
    float m_within = 0.0f; // seconds within its length
    u32 m_waited = 0; // looks since it gave way
    u32 m_tries = 0; // times it pulled in earnest again since it was last within its length
    u32 m_free = 0;  // looks on end it came on as it was let
    u32 m_frees = 0; // looks more of that it takes, from the last time
    float m_over_last = 0.0f; // metres past it at the last look
    float m_gave = 0.0f; // seconds yet that it counts as having given way a moment ago
    float m_hold = 0.0f; // kg m/s: what holds up all that is tied together
    float m_hauls = k_tether_haul; // m/s it is brought in at, at most
    float m_give = k_tether_give; // m/s it is brought in at then
    float m_hard = 0.0f;      // the hardest it pulled since then
    float m_strained = 0.0f;  // seconds past its length since that was last looked at
    float m_over_then = 0.0f; // metres past it then
    float m_pull = 0.0f; // this step's (kg m/s): the next one starts from it
    float m_still = 0.0f; // seconds it has hardly swung
    float m_quiet = 0.0f; // and only wobbled
    JPH::RVec3 m_to[2] = {JPH::RVec3::sZero(), JPH::RVec3::sZero()};  // where an end in the world goes
    JPH::Vec3 m_speed[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()}; // and how fast
    JPH::Vec3 m_went[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()};  // how fast it was sent in the last call, put there or not
    float m_fitful[2] = {0.0f, 0.0f}; // seconds yet that it is taken to go as it has on the whole
    float m_idle[2] = {0.0f, 0.0f};   // seconds it has stood still
    u32 m_moves[2] = {0, 0};          // how many calls moved it since that began
    JPH::Vec3 m_went_on[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()}; // m_goes before
    JPH::Vec3 m_goes[2] = {JPH::Vec3::sZero(), JPH::Vec3::sZero()};  // and over the last few
    float m_length;
    bool m_world[2] = {false, false};
    bool m_holds = false;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace {
// The round radius of what rolls and is thin for its length (a trunk, a log, a pole: a capsule, wherever
// it sits in its body); 0 for any other shape.
float capsule_radius(const JPH::Shape* shape) {
    while (shape->GetSubType() == JPH::EShapeSubType::RotatedTranslated || shape->GetSubType() == JPH::EShapeSubType::OffsetCenterOfMass) {
        shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
    }
    return shape->GetSubType() == JPH::EShapeSubType::Capsule ? static_cast<const JPH::CapsuleShape*>(shape)->GetRadius() : 0.0f;
}

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // (padded for its vector, as Jolt's own are)
#endif
// A height field's hits on a capsule, passed on so that the ground only ever pushes up. Jolt pushes a
// shape out by the shortest way: a trunk that came down across a crest with its middle line under the
// surface was pushed further down one step and up the next, and hopped there for good (a dozen of the
// 1,300 trees of one stomp, each keeping its shadows drawn anew).
class GroundPushesUp final : public JPH::CollideShapeCollector {
public:
    // `under`: how far the capsule's middle is under the surface (less than 0: over it; nothing: no ground there).
    GroundPushesUp(JPH::CollideShapeCollector& to, JPH::Vec3Arg up, float radius, std::optional<float> under)
        : JPH::CollideShapeCollector(to), m_to(to), m_up(up), m_radius(radius), m_under(under) {}
    void AddHit(const JPH::CollideShapeResult& hit) override {
        pass_on(hit);
        UpdateEarlyOutFraction(m_to.GetEarlyOutFraction());
    }

private:
    void pass_on(const JPH::CollideShapeResult& hit) {
        const JPH::CollideShapeResult::Face& ground = hit.mShape2Face;
        const float length = hit.mPenetrationAxis.Length();
        if (ground.size() < 3 || !(length > 0.0f)) {
            m_to.AddHit(hit);
            return;
        }
        JPH::Vec3 out = (ground[1] - ground[0]).Cross(ground[2] - ground[0]).NormalizedOr(m_up);
        if (out.Dot(m_up) < 0.0f) out = -out;
        // How far the capsule's middle (which the hit is told from) is under this triangle's plane: past
        // 0 is what Jolt leaves out as the ground's back. A long trunk's may be under the plane of a slope
        // its end is in and well over the ground all the same.
        const float behind = out.Dot(ground[0]);
        const float under = std::min(m_under.value_or(behind), behind);
        // The axis is the way the ground would go: out of itself where the capsule is to go further in.
        // (Not where it is pushed aside: off the rim of a hole.)
        const JPH::Vec3 axis = hit.mPenetrationAxis / length;
        const bool further_in = axis.Dot(out) > 0.5f;
        // From under the ground, only what is still in it is held, to come out on top; what just brushes
        // it or has its middle well below is in a cellar or a tunnel: as ever, the ground is no ceiling.
        const bool below = under > 0.0f && (!further_in || under > 2.0f * m_radius || hit.mPenetrationDepth < 0.5f * m_radius);
        if (below && behind > 0.0f) return;
        if (below || !further_in) {
            m_to.AddHit(hit);
            return;
        }
        // From the capsule's other side: what is left of its thickness, and at least half of it, as its
        // middle line is at the surface or under it.
        const float across = 2.0f * m_radius;
        JPH::CollideShapeResult up = hit;
        up.mPenetrationAxis = -axis;
        up.mPenetrationDepth = std::max(across - hit.mPenetrationDepth, m_radius);
        up.mContactPointOn1 = hit.mContactPointOn1 - across * axis;
        for (JPH::Vec3& corner : up.mShape1Face) corner -= across * axis;
        m_to.AddHit(up);
    }

    JPH::CollideShapeCollector& m_to;
    JPH::Vec3 m_up;
    float m_radius;
    std::optional<float> m_under;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// How two bodies are found touching: as Jolt does it, but for what rolls and is a capsule on a height
// field (above; a ragdoll's bones are not: see mEnhancedInternalEdgeRemoval).
void touch(const JPH::Body& a, const JPH::Body& b, JPH::Mat44Arg at_a, JPH::Mat44Arg at_b, JPH::CollideShapeSettings& how,
           JPH::CollideShapeCollector& to, const JPH::ShapeFilter& filter) {
    const bool over_ground = a.GetEnhancedInternalEdgeRemoval() && b.GetShape()->GetSubType() == JPH::EShapeSubType::HeightField;
    const float radius = over_ground ? capsule_radius(a.GetShape()) : 0.0f;
    if (!(radius > 0.0f)) {
        JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, at_a, at_b, how, to, filter);
        return;
    }
    how.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces; // (what has its middle just under it)
    how.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
    JPH::InternalEdgeRemovingCollector seams(to, how.mInternalEdgeRemovalVertexToleranceSq);
    std::optional<float> under;
    const JPH::Vec3 middle = at_b.InversedRotationTranslation() * at_a.GetTranslation();
    JPH::Vec3 surface;
    JPH::SubShapeID part;
    if (static_cast<const JPH::HeightFieldShape*>(b.GetShape())->ProjectOntoSurface(middle, surface, part)) {
        under = surface.GetY() - middle.GetY();
    }
    GroundPushesUp up(seams, at_b.GetAxisY(), radius, under);
    JPH::CollisionDispatch::sCollideShapeVsShape(a.GetShape(), b.GetShape(), JPH::Vec3::sOne(), JPH::Vec3::sOne(), at_a, at_b,
                                                 JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(), how, up, filter);
    seams.Flush();
}
} // namespace

struct PhysicsWorld::Impl {
    explicit Impl(JobSystem& job_system, const PhysicsSettings& s)
        : settings(s), jobs(job_system),
#if defined(JPH_DISABLE_TEMP_ALLOCATOR)
          temp(),
#else
          temp(16u << 20),
#endif
          system() {
        system.Init(s.max_bodies, 0, s.max_body_pairs, s.max_contacts, broad_layers, object_vs_broad, pairs);
        system.SetBodyActivationListener(&woken);
        middle_kept.resize(s.max_bodies, 0); // (characters' and ragdolls' bodies too)
        system.SetGravity(to_jolt(s.gravity));
        hits.min_impulse = s.min_hit_impulse;
        system.SetContactListener(&hits);
        system.SetSimCollideBodyVsBody(&touch);
    }
    ~Impl() {
        // Characters (their bodies with them), then the bodies, before the
        // system that owns them (then Jolt's types, last).
        characters.clear();
        for (auto& [id, r] : ragdolls) {
            for (const JPH::Ref<JPH::SwingTwistConstraint>& joint : r.joints) {
                if (joint != nullptr) system.RemoveConstraint(joint);
            }
        }
        ragdolls.clear();
        for (auto& [id, h] : hinges) {
            if (h.joint != nullptr) system.RemoveConstraint(h.joint);
        }
        hinges.clear();
        JPH::BodyIDVector all;
        system.GetBodies(all);
        if (!all.empty()) {
            bodies_interface().RemoveBodies(all.data(), static_cast<int>(all.size()));
            bodies_interface().DestroyBodies(all.data(), static_cast<int>(all.size()));
        }
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    JoltUser user;
    PhysicsSettings settings;
    BroadPhaseLayers broad_layers;
    ObjectVsBroadPhase object_vs_broad;
    ObjectPairs pairs;
    JoltJobs jobs;
#if defined(JPH_DISABLE_TEMP_ALLOCATOR)
    JPH::TempAllocatorMalloc temp;
#else
    JPH::TempAllocatorImplWithMallocFallback temp; // a big step outgrows it: the heap, not a crash
#endif
    HitListener hits; // before the system: outlives its use
    JPH::PhysicsSystem system;
    double carried = 0.0; // time not yet stepped
    u64 steps = 0;
    u64 alone_steps = 0;
    u32 shared_steps = 0; // steps still to be shared out whatever is awake: some were long alone
    u32 long_alone = 0;   // how many in a row were
    void alone_took(std::chrono::steady_clock::duration took) {
        ++alone_steps;
        long_alone = settings.alone_ms > 0.0 && std::chrono::duration<double, std::milli>(took).count() > settings.alone_ms ? long_alone + 1 : 0;
        if (long_alone < k_long_alone) return;
        long_alone = 0;
        shared_steps = k_shared_steps;
    }
    // Whether the step about to run begins as the calling thread's alone. (What it works out is the same either way.)
    bool step_alone() {
        if (shared_steps > 0) {
            --shared_steps;
            return false;
        }
        return settings.alone_up_to > 0 && awake(system) <= settings.alone_up_to;
    }
    u32 dropped = 0;
    double last_step_ms = 0.0;
    double per_step_ms = 0.0; // the time a step, smoothed over the calls that stepped (step_budget_ms's)
    u32 budget_cap = 0;       // steps a call the budget allows now (0: not known yet)
    u32 budget_room = 0;      // calls in a row that had room for more than budget_cap
    u32 bodies = 0;

    // A part a striker is in, and the way it went in.
    struct Touch {
        BodyId body = k_no_body;
        u32 part = 0;
        JPH::Vec3 into = JPH::Vec3::sZero();
        JPH::RVec3 point = JPH::RVec3::sZero(); // on the part, the middle of where it presses
        float depth = 0.0f;                     // metres it is in
        bool pushed = false;                    // moved on in, in the last step
    };
    // Kinematic bodies that strike the fixed bodies they move into (PhysicsWorld::set_striker),
    // by body id, each with the parts it touched after the last step. (Padded: Jolt's vectors are
    // aligned to their registers, C4324.)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    struct Striker {
        float mass = 0.0f;
        float thick = 0.0f; // half its least side, metres
        std::vector<Touch> touching;
        JPH::RVec3 met_at = JPH::RVec3::sZero(); // where it was when last met
        u32 unmet = 0;                           // steps since, still
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    std::map<BodyId, Striker> strikers; // (in id order: hits found the same way every run)
    std::vector<Touch> striker_now; // scratch
    std::unordered_map<u32, u64> part_of_user; // set_part_of, by body

    struct Character;
    // What a character moves among: everything but what is a part of itself, and those it slips through.
    struct NotItsOwn final : JPH::BodyFilter {
        const Impl& impl;
        u64 user;
        const Character* self; // (null: slips through nobody)
        NotItsOwn(const Impl& i, u64 u, const Character* me = nullptr) : impl(i), user(u), self(me) {}
        bool ShouldCollide(const JPH::BodyID& id) const override {
            if (impl.slipping > 0 && self != nullptr && impl.slip_past(*self, id)) return false;
            if (user == 0 || impl.part_of_user.empty()) return true;
            const auto it = impl.part_of_user.find(to_id(id));
            return it == impl.part_of_user.end() || it->second != user;
        }
    };

    // ... nor anybody (what is there to stand on or under).
    struct NoPeople final : JPH::BodyFilter {
        const Impl& impl;
        const NotItsOwn& others;
        NoPeople(const Impl& i, const NotItsOwn& o) : impl(i), others(o) {}
        bool ShouldCollide(const JPH::BodyID& id) const override { return !impl.is_character_body(id) && others.ShouldCollide(id); }
    };

    // Whether anything is met. (Jolt's AnyHitCollisionCollector may be told once only, and where the edges between faces
    // are left out, as a CharacterVirtual does, a hull between a post and a lintel is told of both, asked to stop or not.)
    struct Anything final : JPH::CollideShapeCollector {
        bool met = false;
        void AddHit(const JPH::CollideShapeResult&) override {
            met = true;
            ForceEarlyOut();
        }
    };

    // Whether somebody is overlapped by more than `most`.
    struct IntoPeople final : JPH::CollideShapeCollector {
        const Impl& impl;
        float most;
        bool met = false;
        IntoPeople(const Impl& i, float m) : impl(i), most(m) {}
        void AddHit(const JPH::CollideShapeResult& r) override {
            if (!impl.is_character_body(r.mBodyID2) || !(r.mPenetrationDepth > most)) return;
            met = true;
            ForceEarlyOut();
        }
    };

    // What a striker overlaps, no more than so many (which: as the shapes' trees give them, the
    // same every run).
    struct SomeHits final : JPH::CollideShapeCollector {
        std::vector<JPH::CollideShapeResult>* hits = nullptr;
        usize most = 0;
        void AddHit(const JPH::CollideShapeResult& r) override {
            hits->push_back(r);
            if (hits->size() >= most) ForceEarlyOut();
        }
    };
    // The hardest contact of each part a striker meets.
    struct Met {
        BodyId body = k_no_body;
        u32 part = 0;
        float closing = 0.0f;
        float depth = 0.0f;
        const Touch* before = nullptr; // what it was already in
        const JPH::CollideShapeResult* hit = nullptr;
        JPH::RVec3 point = JPH::RVec3::sZero();
        JPH::Vec3 into = JPH::Vec3::sZero();
    };
    std::vector<JPH::CollideShapeResult> striker_hits; // scratch
    std::vector<Met> striker_met;                      // scratch
    BodyId striker_last = k_no_body; // the last one served (the next step begins after it)

    // After a step: each striker met against the fixed bodies it overlaps, what it moves into
    // reported as hits (ContactHit::striker).
    void strike_fixed(float seconds, std::vector<ContactHit>& out) {
        if (strikers.empty()) return;
        JPH::BodyInterface& bi = bodies_interface();
        std::erase_if(strikers, [&](const auto& s) {
            const JPH::BodyID id = from_id(s.first); // (gone, or made something else)
            return id.IsInvalid() || !bi.IsAdded(id) || bi.GetMotionType(id) != JPH::EMotionType::Kinematic;
        });
        if (strikers.empty()) return;
        for (auto& [id, s] : strikers) {
            for (Touch& t : s.touching) t.pushed = false;
        }
        usize left = PhysicsWorld::k_most_strikes;
        usize looks = PhysicsWorld::k_most_met_step;
        const usize share = std::max<usize>(left / strikers.size(), 4);
        auto it = strikers.upper_bound(striker_last);
        for (usize k = 0; k < strikers.size() && left > 0 && looks > 0; ++k, ++it) {
            if (it == strikers.end()) it = strikers.begin();
            striker_last = it->first;
            strike_with(it->first, it->second, seconds, std::min(share, left), looks, left, out);
        }
    }
    // Moving in no slower than this counts as squeezing (m/s: a slow hand is still a strong one).
    static constexpr float k_least_squeeze_speed = 0.02f;
    static constexpr float k_squeezed_in = 0.1f;
    static constexpr u32 k_still_steps = 8;
    // The middle of where a striker presses (its deepest point may be any corner of a flat contact:
    // two palms over against each other would seem apart). The hit found with its faces.
    static JPH::RVec3 pressed_at(JPH::RVec3Arg base, const JPH::CollideShapeResult& r) {
        JPH::ContactPoints on_striker, on_part;
        JPH::ManifoldBetweenTwoFaces(r.mContactPointOn1, r.mContactPointOn2, r.mPenetrationAxis, 0.02f, r.mShape1Face, r.mShape2Face,
                                     on_striker, on_part JPH_IF_DEBUG_RENDERER(, base));
        if (on_part.empty()) return base + r.mContactPointOn2;
        JPH::Vec3 sum = JPH::Vec3::sZero();
        for (const JPH::Vec3 p : on_part) sum += p;
        return base + sum / static_cast<float>(on_part.size());
    }
    // Two strikers in one body: a squeeze if from opposite sides, one behind the other, deep enough.
    static void squeezed(BodyId body, BodyId by_a, const Striker& a, u32 part_a, float depth_a, JPH::Vec3Arg into_a, JPH::RVec3Arg point_a,
                         BodyId by_b, const Striker& b, u32 part_b, float depth_b, JPH::Vec3Arg into_b, JPH::RVec3Arg point_b,
                         std::vector<Squeeze>& out) {
        if (into_a.Dot(into_b) > -0.7f) return;
        const JPH::Vec3 over(point_b - point_a);
        const float along = over.Dot(into_a);
        if (along < -0.02f) return; // (behind it: two hands pushing the walls of a passage apart)
        const float across = std::max(along, 0.0f);
        if (depth_a + depth_b < k_squeezed_in * across) return;
        // (Over against each other: not a hand low on one side and one high on the other.)
        const float aside = std::sqrt(std::max(0.0f, over.LengthSq() - along * along));
        if (aside > std::max(0.5f * across, a.thick + b.thick)) return;
        Squeeze q;
        q.a = by_a;
        q.b = by_b;
        q.body = body;
        q.part_a = part_a;
        q.part_b = part_b;
        q.force = PhysicsWorld::k_grip * 9.81f * std::min(a.mass, b.mass);
        q.across = across;
        q.normal = from_jolt(into_a);
        if (std::isfinite(q.force) && q.force > 0.0f && std::isfinite(across)) out.push_back(q);
    }
    // After strike_fixed: what two strikers are in from opposite sides, one behind the other.
    void squeeze_fixed(std::vector<Squeeze>& out) {
        struct Hold {
            BodyId body;
            BodyId by;
            const Striker* striker;
            const Touch* touch;
        };
        std::vector<Hold> holds;
        bool any = false;
        for (const auto& [id, s] : strikers) {
            for (const Touch& t : s.touching) {
                holds.push_back({t.body, id, &s, &t});
                any = any || t.pushed;
            }
        }
        if (!any || holds.size() < 2) return;
        std::stable_sort(holds.begin(), holds.end(), [](const Hold& x, const Hold& y) { return x.body < y.body; });
        usize looks = PhysicsWorld::k_most_met_step;
        // (Each that moved in with the rest on its body: a giant standing among walls costs nothing.)
        for (usize begin = 0, end = 0; begin < holds.size(); begin = end) {
            for (end = begin; end < holds.size() && holds[end].body == holds[begin].body; ++end) {}
            for (usize i = begin; i < end; ++i) {
                if (!holds[i].touch->pushed) continue;
                for (usize j = begin; j < end; ++j) {
                    if (holds[j].by == holds[i].by || (j < i && holds[j].touch->pushed)) continue;
                    if (looks == 0 || out.size() >= PhysicsWorld::k_most_strikes) return;
                    --looks;
                    const Hold& a = holds[i];
                    const Hold& b = holds[j];
                    squeezed(a.body, a.by, *a.striker, a.touch->part, a.touch->depth, a.touch->into, a.touch->point, b.by, *b.striker,
                             b.touch->part, b.touch->depth, b.touch->into, b.touch->point, out);
                }
            }
        }
    }
    static constexpr usize k_most_near = 256; // loose bodies looked at round a striker
    // The same of loose things (a beam in her hand): what two strikers are in from opposite sides
    // while they close on each other. Found anew each step, as it moves with them.
    void squeeze_loose(std::vector<Squeeze>& out) {
        if (strikers.size() < 2 || system.GetNumActiveBodies(JPH::EBodyType::RigidBody) <= strikers.size()) return;
        struct Near {
            JPH::BodyID body;
            BodyId by;
            const Striker* striker;
        };
        std::vector<Near> near;
        std::vector<JPH::BodyID> found;
        struct Some final : JPH::CollideShapeBodyCollector {
            std::vector<JPH::BodyID>* found = nullptr;
            void AddHit(const JPH::BodyID& id) override {
                found->push_back(id);
                if (found->size() >= k_most_near) ForceEarlyOut();
            }
        };
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock(); // (between steps)
        for (const auto& [id, s] : strikers) {
            const JPH::Body* limb = look.TryGetBody(from_id(id));
            if (limb == nullptr) continue;
            found.clear();
            Some some;
            some.found = &found;
            system.GetBroadPhaseQuery().CollideAABox(limb->GetWorldSpaceBounds(), some,
                                                     JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::moving)),
                                                     JPH::SpecifiedObjectLayerFilter(layers::moving));
            for (const JPH::BodyID b : found) {
                const JPH::Body* body = look.TryGetBody(b);
                if (body != nullptr && body->IsDynamic() && !body->IsSensor()) near.push_back({b, id, &s});
            }
        }
        std::sort(near.begin(), near.end(), [](const Near& x, const Near& y) { return std::tie(x.body, x.by) < std::tie(y.body, y.by); });
        struct Grip {
            BodyId by;
            const Striker* striker;
            u32 part;
            float depth;
            JPH::Vec3 into;
            JPH::Vec3 speed; // of the striker, where it presses
            JPH::RVec3 point;
        };
        std::vector<Grip> grips;
        JPH::CollideShapeSettings collide;
        collide.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
        collide.mCollectFacesMode = JPH::ECollectFacesMode::CollectFaces;
        usize looks = PhysicsWorld::k_most_met_step;
        for (usize begin = 0, end = 0; begin < near.size(); begin = end) {
            for (end = begin; end < near.size() && near[end].body == near[begin].body; ++end) {}
            if (end - begin < 2) continue;
            const JPH::Body& body = *look.TryGetBody(near[begin].body);
            const JPH::TransformedShape held = body.GetTransformedShape();
            grips.clear();
            for (usize i = begin; i < end; ++i) {
                if (looks == 0) return;
                --looks;
                const JPH::Body& limb = *look.TryGetBody(from_id(near[i].by));
                JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> deepest;
                const JPH::RVec3 base = limb.GetCenterOfMassPosition();
                held.CollideShape(limb.GetShape(), JPH::Vec3::sOne(), limb.GetCenterOfMassTransform(), collide, base, deepest);
                if (!deepest.HadHit()) continue;
                const JPH::CollideShapeResult& r = deepest.mHit;
                const float axis = r.mPenetrationAxis.Length();
                if (!(axis > 1e-6f) || !(r.mPenetrationDepth > 0.0f)) continue;
                const JPH::RVec3 point = pressed_at(base, r);
                grips.push_back({near[i].by, near[i].striker, part_of(body, r.mSubShapeID2), r.mPenetrationDepth, r.mPenetrationAxis / axis,
                                 limb.GetPointVelocity(point), point});
            }
            for (usize i = 0; i < grips.size(); ++i) {
                for (usize j = i + 1; j < grips.size(); ++j) {
                    const Grip& a = grips[i];
                    const Grip& b = grips[j];
                    if ((a.speed - b.speed).Dot(a.into) < k_least_squeeze_speed) continue; // (held, not squeezed)
                    if (out.size() >= PhysicsWorld::k_most_strikes) return;
                    squeezed(to_id(near[begin].body), a.by, *a.striker, a.part, a.depth, a.into, a.point, b.by, *b.striker, b.part, b.depth,
                             b.into, b.point, out);
                }
            }
        }
    }
    void strike_with(BodyId striker, Striker& s, float seconds, usize most, usize& looks, usize& left, std::vector<ContactHit>& out) {
        JPH::RefConst<JPH::Shape> shape;
        JPH::RMat44 at;
        JPH::Vec3 v, w;
        JPH::RVec3 centre;
        {
            const JPH::BodyLockRead lock(system.GetBodyLockInterface(), from_id(striker));
            if (!lock.Succeeded()) return;
            const JPH::Body& body = lock.GetBody();
            shape = body.GetShape();
            at = body.GetCenterOfMassTransform();
            v = body.GetLinearVelocity();
            w = body.GetAngularVelocity();
            centre = body.GetCenterOfMassPosition();
        }
        // No point of it moves fast enough for a blow (standing, breathing): nothing to look for;
        // what it rests against stays touched.
        const float reach = shape->GetLocalBounds().GetExtent().Length();
        s.thick = shape->GetLocalBounds().GetExtent().ReduceMin();
        // (One in something is met again however still: that may be gone, made anew by a break, or
        // it may have been taken out of it, and another limb may press from its other side.)
        const float least = strikers.size() > 1 ? k_least_squeeze_speed : PhysicsWorld::k_least_strike_speed;
        if (!(v.Length() + w.Length() * reach >= least)) {
            // (Every so many steps, each at another: a giant stands still in a street for minutes.)
            if (s.touching.empty()) return;
            if (JPH::Vec3(centre - s.met_at).Length() < 0.02f && ++s.unmet < k_still_steps) return;
        }
        s.unmet = 0;
        s.met_at = centre;
        JPH::CollideShapeSettings collide;
        collide.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
        const bool may_squeeze = strikers.size() > 1;
        if (may_squeeze) collide.mCollectFacesMode = JPH::ECollectFacesMode::CollectFaces;
        striker_hits.clear();
        SomeHits some;
        some.hits = &striker_hits;
        some.most = std::min(PhysicsWorld::k_most_met, looks);
        struct Struck final : JPH::BodyFilter {
            bool ShouldCollideLocked(const JPH::Body& body) const override {
                return body.IsStatic() && !body.GetShape()->MustBeStatic(); // (not the ground, nor a cliff's triangles)
            }
        } filter;
        const JPH::RVec3 base = at.GetTranslation();
        system.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), at, collide, base, some,
                                                  JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::fixed)),
                                                  JPH::SpecifiedObjectLayerFilter(layers::fixed), filter);
        looks -= std::min(looks, striker_hits.size());
        striker_met.clear();
        const auto less = [](const auto& x, const auto& y) { return std::tie(x.body, x.part) < std::tie(y.body, y.part); };
        for (const JPH::CollideShapeResult& r : striker_hits) {
            Met m;
            {
                const JPH::BodyLockRead lock(system.GetBodyLockInterface(), r.mBodyID2);
                if (!lock.Succeeded()) continue;
                m.part = part_of(lock.GetBody(), r.mSubShapeID2);
            }
            m.body = to_id(r.mBodyID2);
            m.hit = &r;
            m.point = base + r.mContactPointOn2;
            const float axis = r.mPenetrationAxis.Length();
            if (!(axis > 1e-6f)) continue;
            m.into = r.mPenetrationAxis / axis; // the striker toward what it meets
            Touch key;
            key.body = m.body;
            key.part = m.part;
            const auto before = std::lower_bound(s.touching.begin(), s.touching.end(), key, less);
            if (before != s.touching.end() && before->body == m.body && before->part == m.part) {
                // Pushing on goes the way it went in: past the middle of a thin wall the shortest
                // way apart is out of the far side, and it would seem to be leaving.
                m.before = &*before;
                m.into = before->into;
            }
            m.depth = r.mPenetrationDepth;
            m.closing = (v + w.Cross(JPH::Vec3(m.point - centre))).Dot(m.into);
            if (std::isfinite(m.closing)) striker_met.push_back(m);
        }
        // Each part once, by its hardest contact; then the hardest parts first.
        std::sort(striker_met.begin(), striker_met.end(), [](const Met& x, const Met& y) {
            return std::tie(x.body, x.part, y.closing) < std::tie(y.body, y.part, x.closing);
        });
        striker_met.erase(std::unique(striker_met.begin(), striker_met.end(),
                                      [](const Met& x, const Met& y) { return x.body == y.body && x.part == y.part; }),
                          striker_met.end());
        std::sort(striker_met.begin(), striker_met.end(), [](const Met& x, const Met& y) {
            return std::tie(y.closing, x.body, x.part) < std::tie(x.closing, y.body, y.part);
        });
        striker_now.clear();
        for (const Met& m : striker_met) {
            const bool slow = m.closing < PhysicsWorld::k_least_strike_speed;
            const bool pressed = m.before != nullptr;
            // (One left out for now, new to it, is not touched yet: its first blow is still to come.)
            if (slow || pressed || most > 0) {
                striker_now.push_back({m.body, m.part, m.into, may_squeeze ? pressed_at(base, *m.hit) : m.point, m.depth,
                                       m.closing >= k_least_squeeze_speed});
            }
            if (slow || most == 0) continue;
            ContactHit hit;
            hit.a = striker;
            hit.b = m.body;
            hit.part_b = m.part;
            hit.impulse = s.mass * m.closing *
                          (pressed ? static_cast<float>(static_cast<double>(seconds) / PhysicsWorld::k_press_seconds) : 1.0f);
            hit.point = from_jolt_r(m.point);
            hit.normal = from_jolt(m.into);
            hit.striker = true;
            hit.pressed = pressed;
            if (!std::isfinite(hit.impulse) || !(hit.impulse > 0.0f)) continue;
            out.push_back(hit);
            --most;
            --left;
        }
        std::sort(striker_now.begin(), striker_now.end(), less);
        s.touching.swap(striker_now);
    }

    // Where bodies awake as the last fixed step began were then (drawn between
    // there and where it left them: PhysicsWorld::drawn), by Jolt's body index;
    // an entry counts only for its own body (`id`, sequence and all) and step.
    struct Before {
        BodyId id = k_no_body;
        u64 step = 0; // `steps` once that step had run
        // (Plain types, not Jolt's SIMD ones: no alignment padding.)
        DVec3 position{};
        Quat rotation{};
        // A kinematic body moved where it was sent by the step() call that ran to `steps`
        // == sent_step (there now, as its animation draws it; not left as keep_before writes).
        BodyId sent_id = k_no_body;
        u64 sent_step = 0;
    };
    std::vector<Before> drawn_from;

    JPH::BodyIDVector awake_before; // (keep_before_step's, grown once)

    struct Tied {
        Tether tether;
        JPH::Ref<TetherConstraint> line; // none: one of its bodies is not there, or neither can be pulled
    };
    std::vector<Tied> tethers; // as given (set_tethers)
    // A light thing with something heavy hung from it swings to and fro and round faster than a step can follow,
    // and would be flung; and pulls between things a thousand times heavier than what they meet at are found
    // too slowly to hold. So what is tethered has the mass, and is as heavy to turn, as its tethers' pull asks
    // for: nothing more for one hanging by itself, a fiftieth of what hangs from it. (What it weighs is its own.)
    static constexpr u32 k_most_links = 64;
    struct Steadied {
        JPH::BodyID body;
        u32 ties = 0;
        float mass = 0.0f, more_mass = 0.0f, wants_mass = 0.0f;
        JPH::Vec3 inertia = JPH::Vec3::sZero(); // its own, about its main axes
        float more_inertia = 0.0f, wants_inertia = 0.0f;
        u32 group = 0;           // the place in the list of one for all that are tied together
        float group_mass = 0.0f; // of them all (that one's)
        // By how many tethers it hangs from something that is no dynamic body (k_most_links: from nothing), and
        // how fast that goes; and for the next step.
        u32 links = k_most_links, links_next = k_most_links;
        JPH::Vec3 hold_speed = JPH::Vec3::sZero(), hold_next = JPH::Vec3::sZero();
        u32 pulled_by = 0, pulled_by_next = 0; // how many tethers pulled at it in the last step, and in this
    };
    std::vector<Steadied> steadied; // by body
    bool steadied_new = false;      // others than when they were grouped, or tied otherwise
    void group_steadied() {
        steadied_new = false;
        for (u32 i = 0; i < steadied.size(); ++i) {
            steadied[i].group = i;
            steadied[i].group_mass = 0.0f;
        }
        const auto of = [&](u32 i) {
            while (steadied[i].group != i) i = steadied[i].group = steadied[steadied[i].group].group;
            return i;
        };
        for (const Tied& t : tethers) {
            if (t.line == nullptr || t.tether.ends[0].body == k_no_body || t.tether.ends[1].body == k_no_body) continue;
            u32 at[2];
            bool both = true;
            for (u32 k = 0; k < 2; ++k) {
                const auto s = steadied_at(from_id(t.tether.ends[k].body));
                both = both && s != steadied.end() && s->body == from_id(t.tether.ends[k].body);
                at[k] = static_cast<u32>(s - steadied.begin());
            }
            if (both) steadied[of(at[0])].group = of(at[1]);
        }
        for (u32 i = 0; i < steadied.size(); ++i) steadied[steadied[i].group = of(i)].group_mass += steadied[i].mass;
    }
    std::vector<Steadied>::iterator steadied_at(JPH::BodyID id) {
        return std::lower_bound(steadied.begin(), steadied.end(), id,
                                [](const Steadied& a, const JPH::BodyID& b) { return a.body < b; });
    }
    // (Growing heavier it keeps its momentum, growing lighter its speed: never faster.)
    void weigh_steadied(Steadied& s, float more_mass, float more_inertia) {
        if (more_mass == s.more_mass && more_inertia == s.more_inertia) return;
        JPH::Body* b = system.GetBodyLockInterfaceNoLock().TryGetBody(s.body);
        if (b == nullptr || !b->IsDynamic()) return;
        JPH::MotionProperties& m = *b->GetMotionProperties();
        const JPH::Vec3 before = s.inertia + JPH::Vec3::sReplicate(s.more_inertia);
        const JPH::Vec3 after = s.inertia + JPH::Vec3::sReplicate(more_inertia);
        if (more_mass > s.more_mass) m.SetLinearVelocity(m.GetLinearVelocity() * ((s.mass + s.more_mass) / (s.mass + more_mass)));
        if (more_inertia > s.more_inertia) {
            const JPH::Quat axes = b->GetRotation() * m.GetInertiaRotation();
            m.SetAngularVelocity(axes * (axes.InverseRotate(m.GetAngularVelocity()) * before / after));
        }
        m.SetInverseMass(1.0f / (s.mass + more_mass));
        m.SetInverseInertia(after.Reciprocal(), m.GetInertiaRotation());
        s.more_mass = more_mass;
        s.more_inertia = more_inertia;
    }
    // Before a step, by how they pulled in the last.
    void steady(float dt) {
        if (tethers.empty()) return;
        if (steadied_new) group_steadied();
        const float weight = std::max(system.GetGravity().Length(), 1.0f);
        for (const Tied& t : tethers) {
            if (t.line == nullptr) continue;
            Steadied* held[2] = {nullptr, nullptr};
            u32 ties[2] = {1, 1};
            for (u32 k = 0; k < 2; ++k) {
                const BodyId id = t.tether.ends[k].body;
                if (id == k_no_body) continue;
                const auto s = steadied_at(from_id(id));
                if (s == steadied.end() || s->body != from_id(id)) continue;
                held[k] = &*s;
                ties[k] = s->ties;
            }
            const u32 counted = t.line->comes_on() ? 0 : 1; // (itself)
            const bool alone = (held[0] == nullptr || held[0]->pulled_by <= counted) && (held[1] == nullptr || held[1]->pulled_by <= counted);
            const JPH::Vec3* const goes[2] = {held[0] != nullptr && held[0]->links < k_most_links ? &held[0]->hold_speed : nullptr,
                                              held[1] != nullptr && held[1]->links < k_most_links ? &held[1]->hold_speed : nullptr};
            // What it hangs from is passed on along those that pull, a link a step: the fewest links win.
            if (t.line->pull() > 0.0f) {
                const std::optional<JPH::Vec3> end = t.line->held_at();
                for (u32 k = 0; k < 2; ++k) {
                    if (held[k] == nullptr) continue;
                    const u32 links = end ? 1 : held[1 - k] != nullptr ? held[1 - k]->links + 1 : k_most_links;
                    if (links >= k_most_links || links >= held[k]->links_next) continue;
                    held[k]->links_next = links;
                    held[k]->hold_next = end ? *end : held[1 - k]->hold_speed;
                }
            }
            t.line->before_step(dt, ties, alone, goes);
            for (Steadied* s : held) {
                if (s != nullptr && t.line->pull() > 0.0f && !t.line->comes_on()) ++s->pulled_by_next;
            }
            // (One that gives way makes nothing heavier: that would have it pull harder yet. Nor does any for more
            // than would hold all that is tied together at ten times its weight: a jerk, or two that can't both
            // be had.)
            const Steadied* one = held[0] != nullptr ? held[0] : held[1];
            if (one == nullptr) continue;
            const float all = weight * dt * steadied[one->group].group_mass; // what holds all of it up
            t.line->may_pull(all);
            if (t.line->gives_way()) continue;
            const float pulled = std::min(t.line->pull(), 10.0f * all);
            const float length = std::max(t.tether.length, 0.05f);
            const float pull = 4.0f * pulled * dt;
            for (u32 k = 0; k < 2; ++k) {
                if (held[k] == nullptr) continue;
                const float arm = t.line->arm(k);
                held[k]->wants_mass += std::max(pull / length, pulled / (dt * weight * k_tether_ratio));
                held[k]->wants_inertia += pull * arm * (1.0f + arm / length);
            }
        }
        for (Steadied& s : steadied) {
            const float mass = std::max(s.wants_mass - 0.1f * s.mass, 0.0f);
            const float inertia = std::max(s.wants_inertia - 0.1f * s.inertia.ReduceMin(), 0.0f);
            s.wants_mass = s.wants_inertia = 0.0f;
            s.pulled_by = std::exchange(s.pulled_by_next, 0u);
            s.links = std::exchange(s.links_next, k_most_links);
            s.hold_speed = s.hold_next;
            // (At once up, slowly down; soon, with nothing pulling at it: as heavy without its weight, it would sink
            // like a balloon.)
            const float keep = s.pulled_by == 0 ? 0.5f : 0.99f;
            const auto to = [keep](float now, float wanted) {
                const float down = keep * now;
                return std::max(wanted, down < 1.0e-4f ? 0.0f : down);
            };
            weigh_steadied(s, to(s.more_mass, mass), to(s.more_inertia, inertia));
            if (s.more_mass <= 0.0f) continue;
            JPH::Body* b = system.GetBodyLockInterfaceNoLock().TryGetBody(s.body);
            if (b == nullptr || !b->IsActive() || !b->IsDynamic()) continue;
            b->AddForce(-s.more_mass * b->GetMotionProperties()->GetGravityFactor() * system.GetGravity());
        }
    }
    // What a body weighs by itself, without what its tethers have it weigh.
    float own_mass(const JPH::Body& b) {
        const auto s = steadied.empty() ? steadied.end() : steadied_at(b.GetID());
        if (s != steadied.end() && s->body == b.GetID()) return s->mass;
        return 1.0f / b.GetMotionProperties()->GetInverseMass();
    }
    void steady_from_now(const JPH::Body& b) {
        steadied_new = true;
        if (!b.IsDynamic()) return;
        const auto at = steadied_at(b.GetID());
        if (at != steadied.end() && at->body == b.GetID()) {
            ++at->ties;
            return;
        }
        const JPH::MotionProperties& m = *b.GetMotionProperties();
        const JPH::Vec3 turns = m.GetInverseInertiaDiagonal();
        if (!(m.GetInverseMass() > 0.0f) || !(turns.ReduceMin() > 0.0f)) return;
        Steadied s;
        s.body = b.GetID();
        s.ties = 1;
        s.mass = 1.0f / m.GetInverseMass();
        s.inertia = turns.Reciprocal();
        steadied.insert(at, s);
    }
    void steady_no_more(JPH::BodyID id) {
        steadied_new = true;
        const auto at = steadied_at(id);
        if (at == steadied.end() || at->body != id || --at->ties > 0) return;
        weigh_steadied(*at, 0.0f, 0.0f);
        steadied.erase(at);
    }
    std::vector<Tied> tethers_next;                        // (scratch)
    std::vector<std::pair<std::pair<u64, u32>, u32>> tethers_by; // (scratch: those of before, by their bodies)
    std::vector<BodyId> tethers_let_go; // (scratch: what those gone held)
    void wake_ends(const Tied& t) {
        for (const Tether::End& e : t.tether.ends) {
            if (e.body != k_no_body) bodies_interface().ActivateBody(from_id(e.body));
        }
    }
    void untie(Tied& t, bool wake) {
        if (t.line == nullptr) return;
        if (wake) wake_ends(t);
        for (const Tether::End& e : t.tether.ends) {
            if (e.body != k_no_body) steady_no_more(from_id(e.body));
        }
        system.RemoveConstraint(t.line);
        t.line = nullptr;
    }
    void tie(Tied& t) {
        JPH::Body* held[2] = {&JPH::Body::sFixedToWorld, &JPH::Body::sFixedToWorld};
        bool pulls = false;
        for (u32 k = 0; k < 2; ++k) {
            const BodyId id = t.tether.ends[k].body;
            if (id == k_no_body) continue;
            held[k] = system.GetBodyLockInterfaceNoLock().TryGetBody(from_id(id));
            if (held[k] == nullptr || !held[k]->IsInBroadPhase() || is_character_body(from_id(id)) || ragdoll_bones.contains(id)) return;
            pulls = pulls || held[k]->IsDynamic();
        }
        if (!pulls || held[0] == held[1]) return;
        JPH::DistanceConstraintSettings base; // (what a constraint's base asks for)
        base.mNumVelocityStepsOverride = k_tether_rounds;
        t.line = new TetherConstraint(*held[0], *held[1], base, t.tether.length);
        for (u32 k = 0; k < 2; ++k) {
            const Tether::End& e = t.tether.ends[k];
            if (e.body == k_no_body) {
                t.line->put(k, to_jolt(e.at));
            } else {
                t.line->set_local(k, to_jolt(e.local));
            }
        }
        system.AddConstraint(t.line);
        for (u32 k = 0; k < 2; ++k) {
            if (t.tether.ends[k].body != k_no_body) steady_from_now(*held[k]);
        }
        wake_ends(t);
    }

    // Whether what a shape holds weighs next to nothing for its size (sheets with no thickness): `sheet` is then
    // what one of its size does, a kilogram a square metre. (No weight at all would be thrown without end.)
    static bool weighs_nothing(const JPH::Shape& shape, JPH::MassProperties& sheet) {
        const JPH::Vec3 size = JPH::Vec3::sMax(shape.GetLocalBounds().GetSize(), JPH::Vec3::sReplicate(0.01f));
        const float area = std::max({size.GetX() * size.GetY(), size.GetY() * size.GetZ(), size.GetZ() * size.GetX()});
        if (shape.GetMassProperties().mMass >= 0.05f * area) return false;
        sheet.SetMassAndInertiaOfSolidBox(size, 1000.0f);
        sheet.ScaleToMass(area);
        return true;
    }

    // Whether a body of this shape rolls: some of it a ball, a drum or a pebble of many faces.
    static bool rolls(const JPH::Shape& shape) {
        switch (shape.GetSubType()) {
        case JPH::EShapeSubType::Sphere:
        case JPH::EShapeSubType::Capsule:
        case JPH::EShapeSubType::TaperedCapsule:
        case JPH::EShapeSubType::Cylinder:
        case JPH::EShapeSubType::TaperedCylinder: return true;
        case JPH::EShapeSubType::ConvexHull: return static_cast<const JPH::ConvexHullShape&>(shape).GetNumFaces() >= 16;
        case JPH::EShapeSubType::Scaled:
        case JPH::EShapeSubType::RotatedTranslated:
        case JPH::EShapeSubType::OffsetCenterOfMass: return rolls(*static_cast<const JPH::DecoratedShape&>(shape).GetInnerShape());
        case JPH::EShapeSubType::StaticCompound:
        case JPH::EShapeSubType::MutableCompound: {
            const auto& parts = static_cast<const JPH::CompoundShape&>(shape).GetSubShapes();
            return parts.size() <= 16 && std::any_of(parts.begin(), parts.end(), [](const auto& part) { return rolls(*part.mShape); });
        }
        default: return false;
        }
    }

    // Room for a body made (grown as bodies are made, by doubling: never in a step).
    void room_for(JPH::BodyID b) {
        const usize i = b.GetIndex();
        if (i < drawn_from.size()) return;
        drawn_from.resize(std::max<usize>(i + 1, std::min<usize>(2 * drawn_from.size(), settings.max_bodies)));
        lying.resize(drawn_from.size());
    }
    void keep_before(JPH::BodyID b, u64 step, JPH::RVec3Arg position, JPH::QuatArg rotation) {
        const usize i = b.GetIndex();
        if (i >= drawn_from.size()) return;
        Before& e = drawn_from[i];
        e.id = to_id(b);
        e.step = step;
        e.position = from_jolt_r(position);
        e.rotation = from_jolt(rotation);
    }
    // Put somewhere between steps (a teleport): drawn there at once, until a step moves it on.
    void snap(JPH::BodyID id) {
        if (const JPH::Body* b = system.GetBodyLockInterfaceNoLock().TryGetBody(id)) {
            keep_before(id, steps, b->GetPosition(), b->GetRotation());
        }
    }
    // Before the last fixed step of a call (numbered `step`): where each body awake now is.
    void keep_before_step(u64 step) {
        JPH::BodyIDVector& active = awake_before;
        active.clear();
        system.GetActiveBodies(JPH::EBodyType::RigidBody, active);
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        for (const JPH::BodyID id : active) {
            const JPH::Body* b = look.TryGetBody(id);
            if (b == nullptr) continue;
            keep_before(id, step, b->GetPosition(), b->GetRotation());
        }
    }
    // Where the middles of the awake dynamic bodies were before a step. A step finds what a body touches
    // where it is, not on its way: a brick at 10 m/s would go through a floor 20 cm thick. (Jolt's own sweep,
    // LinearCast, is not for all of them: it costs a big collapse most of its step again, lets lifts and
    // hands go through what is on them, and is no help to one that is touching a wall already.)
    // (The engine's own vectors, as Before's: Jolt's are aligned, and MSVC stops at a struct padded for them.)
    struct Middle {
        JPH::BodyID id;
        DVec3 at;
        Quat turn;
        Vec3 speed;
        bool alone = true; // (a ragdoll's bone is not: held by the others, put back alone it would be torn off)
    };
    std::vector<Middle> middles; // (scratch)
    JPH::BodyIDVector middles_of;
    std::vector<u32> middle_kept; // by body index: 0, or one more than its place in middles (k_no_middle: none there)
    static constexpr u32 k_no_middle = std::numeric_limits<u32>::max();
    static constexpr float k_most_lift = 0.05f; // m a step
    void keep_middles() {
        for (const JPH::BodyID id : middles_of) middle_kept[id.GetIndex()] = 0; // (the step before's)
        for (const Middle& m : middles) middle_kept[m.id.GetIndex()] = 0;
        middles.clear();
        middles_of.clear();
        movers.clear();
        system.GetActiveBodies(JPH::EBodyType::RigidBody, middles_of);
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        for (const JPH::BodyID id : middles_of) {
            middle_kept[id.GetIndex()] = k_no_middle;
            const JPH::Body* b = look.TryGetBody(id);
            if (b == nullptr) continue;
            if (b->IsDynamic()) keep_middle(*b, b->GetCenterOfMassPosition());
            if (b->IsKinematic() && !is_character_body(id)) movers.push_back({id, from_jolt_r(b->GetCenterOfMassPosition()), from_jolt(b->GetRotation())});
        }
    }
    void keep_middle(const JPH::Body& b, JPH::RVec3Arg at) {
        middles.push_back({b.GetID(), from_jolt_r(at), from_jolt(b.GetRotation()), from_jolt(b.GetLinearVelocity()), b.GetCollisionGroup().GetGroupFilter() == nullptr});
        middle_kept[b.GetID().GetIndex()] = static_cast<u32>(middles.size());
    }
    // Those the step woke (struck where they lay) moved in it too: from where they lay.
    void keep_middles_woken() {
        std::sort(woken.found.begin(), woken.found.end(), [](const Middle& x, const Middle& y) { return x.id < y.id; });
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        for (const Middle& w : woken.found) {
            const JPH::Body* b = look.TryGetBody(w.id);
            if (b == nullptr || !b->IsDynamic() || middle_kept[w.id.GetIndex()] != 0) continue;
            middles.push_back(w);
            middle_kept[w.id.GetIndex()] = static_cast<u32>(middles.size());
        }
    }
    // Hears of each body woken, on any of the step's threads, before the step moves it.
    struct Woken final : JPH::BodyActivationListener {
        Woken(const JPH::PhysicsSystem& s, JoltJobs& j) : system(s), jobs(j) {}
        void OnBodyActivated(const JPH::BodyID& id, JPH::uint64) override {
            if (!listening) return;
            jobs.woke();
            const JPH::Body* b = system.GetBodyLockInterfaceNoLock().TryGetBody(id);
            if (b == nullptr) return;
            const std::lock_guard lock(mutex);
            found.push_back({id, from_jolt_r(b->GetCenterOfMassPosition()), from_jolt(b->GetRotation()), from_jolt(b->GetLinearVelocity()),
                             b->GetCollisionGroup().GetGroupFilter() == nullptr});
        }
        void OnBodyDeactivated(const JPH::BodyID&, JPH::uint64) override {}
        const JPH::PhysicsSystem& system;
        JoltJobs& jobs;
        std::mutex mutex;
        std::vector<Middle> found; // (scratch: a step's)
        bool listening = false;    // (while a step runs)
    };
    Woken woken{system, jobs};
    // What moves as it is told (a giant's hand, a foot, a lift), where it was as the step began.
    struct Mover {
        JPH::BodyID id;
        DVec3 at;
        Quat turn;
    };
    std::vector<Mover> movers; // (scratch)
    struct Around final : JPH::CollideShapeBodyCollector {
        void AddHit(const JPH::BodyID& id) override { ids.push_back(id); }
        std::vector<JPH::BodyID> ids;
    };
    Around around_mover; // (scratch)
    static constexpr float k_fast_mover = 0.03f; // m a step: slower ones' contacts hold
    void find_around(const JPH::AABox& box) {
        around_mover.ids.clear();
        around_mover.Reset();
        system.GetBroadPhaseQuery().CollideAABox(box, around_mover, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::moving)),
                                                 JPH::SpecifiedObjectLayerFilter(layers::moving));
        std::sort(around_mover.ids.begin(), around_mover.ids.end()); // (the same order every run)
    }
    // Before the step: a ragdoll's bones lying on a fast mover, going with it, are not swept in it. Swept
    // against where the mover has already come to they would be stopped short of it at every step, and be
    // brought along stiff.
    void let_ride() {
        riding.clear();
        if (ragdolls.empty()) return;
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        const float dt = static_cast<float>(PhysicsWorld::k_step_seconds);
        for (const Mover& m : movers) {
            const JPH::Body* mover = look.TryGetBody(m.id);
            if (mover == nullptr) continue;
            const JPH::AABox local = mover->GetShape()->GetLocalBounds();
            const float reach = JPH::Vec3::sMax(local.mMin.Abs(), local.mMax.Abs()).Length();
            if (!(dt * (mover->GetLinearVelocity().Length() + mover->GetAngularVelocity().Length() * reach) > k_fast_mover)) continue;
            JPH::AABox box = mover->GetWorldSpaceBounds();
            box.ExpandBy(JPH::Vec3::sReplicate(0.1f));
            find_around(box);
            for (const JPH::BodyID id : around_mover.ids) {
                const JPH::Body* b = look.TryGetBody(id);
                if (b == nullptr || !b->IsDynamic() || b->GetCollisionGroup().GetGroupFilter() == nullptr) continue;
                if (b->GetMotionProperties()->GetMotionQuality() != JPH::EMotionQuality::LinearCast) continue;
                const JPH::Vec3 past = dt * (b->GetLinearVelocity() - mover->GetPointVelocity(b->GetCenterOfMassPosition()));
                if (past.Length() > b->GetShape()->GetInnerRadius()) continue;
                system.GetBodyInterfaceNoLock().SetMotionQuality(id, JPH::EMotionQuality::Discrete);
                riding.push_back(id);
            }
        }
    }
    std::vector<JPH::BodyID> riding; // (scratch)
    // After it: swept again. (Walls: see stop_dolls.)
    void end_ride() {
        for (const JPH::BodyID id : riding) system.GetBodyInterfaceNoLock().SetMotionQuality(id, JPH::EMotionQuality::LinearCast);
    }
    // After the step: what a fast mover's surface went past (a foot at 40 m/s is 67 cm on each step) is
    // brought out in front of it and goes as fast as it does there, asleep before or not.
    void take_along() {
        // (In one order every run: two may go past the same thing.)
        std::sort(movers.begin(), movers.end(), [](const Mover& x, const Mover& y) { return x.id < y.id; });
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        taken_dolls.clear();
        fast_movers.clear();
        for (const Mover& m : movers) {
            const JPH::Body* mover = look.TryGetBody(m.id);
            if (mover == nullptr) continue;
            const JPH::Shape& shape = *mover->GetShape();
            const JPH::Quat turn = to_jolt(m.turn);
            const JPH::RMat44 was = JPH::RMat44::sRotationTranslation(turn, to_jolt(m.at));
            const JPH::RMat44 is = mover->GetCenterOfMassTransform();
            const JPH::Quat turned = mover->GetRotation() * turn.Conjugated();
            const JPH::AABox local = shape.GetLocalBounds();
            const float reach = JPH::Vec3::sMax(local.mMin.Abs(), local.mMax.Abs()).Length();
            const float farthest = JPH::Vec3(is.GetTranslation() - was.GetTranslation()).Length() + 2.0f * turned.GetXYZ().Length() * reach;
            if (!(farthest > k_fast_mover)) continue;
            fast_movers.push_back(m.id);
            JPH::AABox swept = shape.GetWorldSpaceBounds(was, JPH::Vec3::sOne());
            swept.Encapsulate(mover->GetWorldSpaceBounds());
            find_around(swept);
            if (around_mover.ids.empty()) continue;
            const JPH::RMat44 from_was = was.InversedRotationTranslation();
            const JPH::RMat44 from_is = is.InversedRotationTranslation();
            const Sweep sweep{*mover, is, from_was, from_is};
            struck_dolls.clear();
            for (const JPH::BodyID id : around_mover.ids) {
                const JPH::Body* b = look.TryGetBody(id);
                if (b == nullptr || !b->IsDynamic()) continue;
                if (b->GetCollisionGroup().GetGroupFilter() == nullptr) {
                    const std::optional<Passed> passed = passed_by(sweep, *b, b->GetCenterOfMassPosition());
                    if (!passed) continue;
                    if (middle_kept[id.GetIndex()] == 0) keep_middle(*b, b->GetCenterOfMassPosition()); // (asleep: looked at for walls with the others)
                    strike(*mover, *b, *passed);
                    const JPH::Vec3 by = to_jolt(passed->by);
                    put_middle(*b, b->GetCenterOfMassPosition() + JPH::RVec3(short_of(*mover, *b, b->GetCenterOfMassPosition(), by, layers::moving) * by), b->GetRotation());
                } else if (const auto bone = ragdoll_bones.find(to_id(id)); bone != ragdoll_bones.end()) {
                    const RagdollId doll = bone->second.ragdoll;
                    if (std::find(struck_dolls.begin(), struck_dolls.end(), doll) != struck_dolls.end()) continue;
                    if (bone_passed(sweep, *b, false)) struck_dolls.push_back(doll);
                }
            }
            for (const RagdollId doll : struck_dolls) take_doll(sweep, doll);
        }
    }
    std::vector<JPH::BodyID> fast_movers; // (scratch: by id)
    bool any_kinematic = false; // there ever was one
    std::vector<RagdollId> struck_dolls; // (scratch)
    std::vector<RagdollId> taken_dolls;  // (scratch: brought along by a mover already in this step)
    // One mover's step: where it is, and into its own space from where it was and is.
    struct Sweep {
        const JPH::Body& mover;
        const JPH::RMat44& is;
        const JPH::RMat44& from_was; // (held by the caller: a struct of Jolt's own would be padded, see KinematicMove)
        const JPH::RMat44& from_is;
    };
    // A body's middle a mover's surface went past in the step.
    struct Passed {
        Vec3 by;     // how far to bring it, to be in front of it again
        Vec3 normal; // the surface's there
        DVec3 at;
        JPH::SubShapeID part;
    };
    std::optional<Passed> passed_by(const Sweep& s, const JPH::Body& b, JPH::RVec3Arg now) {
        const Middle* kept = middle_of(b.GetID());
        const JPH::RVec3 before = kept != nullptr ? to_jolt(kept->at) : now;
        // Its middle's way as the mover sees it.
        const JPH::Vec3 a(s.from_was * before);
        const JPH::Vec3 way = JPH::Vec3(s.from_is * now) - a;
        JPH::RayCastResult hit;
        if (!s.mover.GetShape()->CastRay(JPH::RayCast(a, way), JPH::SubShapeIDCreator(), hit) || !(hit.mFraction > 0.0f)) return std::nullopt;
        const JPH::Vec3 met = a + hit.mFraction * way;
        const JPH::Vec3 out = s.mover.GetShape()->GetSurfaceNormal(hit.mSubShapeID2, met);
        const float into = -way.Dot(out);
        if (!(into > 0.0f) || !middle_inside(*b.GetShape())) return std::nullopt;
        // (Straight out of the surface: what it slid along it since stays.)
        const JPH::Vec3 to = a + way + back_out(into, hit.mFraction * into, b.GetShape()->GetInnerRadius()) * out;
        return Passed{from_jolt(JPH::Vec3(s.is * to - now)), from_jolt(s.is.Multiply3x3(out)), from_jolt_r(s.is * met), hit.mSubShapeID2};
    }
    // A ragdoll's bone: as it went, or as it was going (one its contact threw ahead of the rest was gone
    // past too). How far from where it lay (where it is, once brought along in the step).
    std::optional<Passed> bone_passed(const Sweep& s, const JPH::Body& b, bool taken) {
        const JPH::RVec3 is_at = b.GetCenterOfMassPosition();
        std::optional<Passed> most = passed_by(s, b, is_at);
        if (taken) return most;
        const JPH::RVec3 lay = lay_at(b);
        if (most) most->by = most->by + from_jolt(JPH::Vec3(is_at - lay));
        if (const Middle* kept = middle_of(b.GetID()); kept != nullptr) {
            const JPH::Vec3 own = static_cast<float>(PhysicsWorld::k_step_seconds) * to_jolt(kept->speed);
            std::optional<Passed> going = passed_by(s, b, lay + own);
            if (going) going->by = going->by + from_jolt(own);
            if (going && (!most || length(going->by) > length(most->by))) most = going;
        }
        return most;
    }
    const Middle* middle_of(JPH::BodyID id) const {
        const u32 kept = middle_kept[id.GetIndex()];
        return kept != 0 && kept != k_no_middle ? &middles[kept - 1] : nullptr;
    }
    JPH::RVec3 lay_at(const JPH::Body& b) const {
        const Middle* kept = middle_of(b.GetID());
        return kept != nullptr ? to_jolt(kept->at) : b.GetCenterOfMassPosition();
    }
    JPH::Quat turn_of(const JPH::Body& b) const { // (as it lay)
        const Middle* kept = middle_of(b.GetID());
        return kept != nullptr ? to_jolt(kept->turn) : b.GetRotation();
    }
    void put_middle(const JPH::Body& b, JPH::RVec3Arg middle, JPH::QuatArg turn) {
        system.GetBodyInterfaceNoLock().SetPositionAndRotation(b.GetID(), middle - JPH::RVec3(turn * b.GetShape()->GetCenterOfMass()), turn,
                                                               JPH::EActivation::Activate);
    }
    // How much of the way `by` a body's middle can go from there: to a wall (`layer` fixed), or to another
    // mover than this one (moving: a palm under the hand that presses it).
    float short_of(const JPH::Body& mover, const JPH::Body& b, JPH::RVec3Arg from, JPH::Vec3Arg by, JPH::ObjectLayer layer) {
        struct Told final : JPH::BodyFilter {
            Told(const Impl& w, JPH::BodyID b) : impl(w), but(b) {}
            bool ShouldCollide(const JPH::BodyID& id) const override { return id != but && !impl.is_character_body(id); }
            bool ShouldCollideLocked(const JPH::Body& other) const override { return !other.IsDynamic(); }
            const Impl& impl;
            JPH::BodyID but;
        };
        const Told told(*this, mover.GetID());
        const float length = by.Length();
        JPH::RayCastResult hit;
        if (!(length > 1e-4f) || !system.GetNarrowPhaseQueryNoLock().CastRay(JPH::RRayCast(from, by), hit,
                                                                             JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(layer))),
                                                                             JPH::SpecifiedObjectLayerFilter(layer), told)) {
            return 1.0f;
        }
        if (!(hit.mFraction > 0.0f)) return 1.0f;
        return std::max(0.0f, hit.mFraction - b.GetShape()->GetInnerRadius() / length);
    }
    // Struck by it: no slower than its surface is there, and a hit as any contact's.
    void strike(const JPH::Body& mover, const JPH::Body& b, const Passed& p) {
        const JPH::Vec3 normal = to_jolt(p.normal);
        const float closing = (mover.GetPointVelocity(to_jolt(p.at)) - b.GetLinearVelocity()).Dot(normal);
        if (!(closing > 0.0f)) return;
        system.GetBodyInterfaceNoLock().SetLinearVelocity(b.GetID(), b.GetLinearVelocity() + closing * normal);
        const float impulse = closing / b.GetMotionProperties()->GetInverseMass();
        if (!(impulse >= hits.min_impulse)) return;
        ContactHit struck; // (which part of the body is not known: 0)
        struck.a = to_id(mover.GetID());
        struck.b = to_id(b.GetID());
        struck.part_a = part_of(mover, p.part);
        struck.impulse = impulse;
        struck.point = p.at;
        struck.normal = p.normal;
        hits.add(struck);
    }
    // A ragdoll goes whole, as it lay before the step: one bone alone, or some a step ahead of the rest,
    // would tear at its joints. Not through a wall, nor another mover.
    void take_doll(const Sweep& s, RagdollId id_of) {
        const std::vector<JPH::BodyID>& bones = ragdolls.at(id_of).jolt_ids;
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        const bool taken = std::find(taken_dolls.begin(), taken_dolls.end(), id_of) != taken_dolls.end();
        std::optional<Passed> most;
        for (const JPH::BodyID id : bones) {
            const JPH::Body* b = look.TryGetBody(id);
            if (b == nullptr || !b->IsDynamic()) return;
            const std::optional<Passed> passed = bone_passed(s, *b, taken);
            if (passed && (!most || length(passed->by) > length(most->by))) most = passed;
        }
        if (!most || length(most->by) < 1e-4f) return;
        const JPH::Vec3 by = to_jolt(most->by);
        const auto from = [&](const JPH::Body& b) { return taken ? b.GetCenterOfMassPosition() : lay_at(b); };
        float share = 1.0f;
        for (const JPH::BodyID id : bones) {
            const JPH::Body* b = look.TryGetBody(id);
            share = std::min({share, short_of(s.mover, *b, from(*b), by, layers::fixed), short_of(s.mover, *b, from(*b), by, layers::moving)});
        }
        // (Nowhere to go, between it and a wall: left as its contacts have it. Put back where it lay, struck, it
        // would do the same step for ever, faster each time.)
        if (share < 0.02f) return;
        for (const JPH::BodyID id : bones) {
            const JPH::Body* b = look.TryGetBody(id);
            strike(s.mover, *b, *most);
            put_middle(*b, from(*b) + JPH::RVec3(share * by), taken ? b->GetRotation() : turn_of(*b));
        }
        if (!taken) taken_dolls.push_back(id_of);
    }
    // What a body going fast may go through as it does through a wall: a palm or a lift that is still or slow.
    // (The fast ones took it along just now.)
    struct Slow final : JPH::BodyFilter {
        explicit Slow(const Impl& w) : impl(w) {}
        bool ShouldCollide(const JPH::BodyID& id) const override {
            return !impl.is_character_body(id) && !std::binary_search(impl.fast_movers.begin(), impl.fast_movers.end(), id);
        }
        bool ShouldCollideLocked(const JPH::Body& other) const override { return !other.IsDynamic(); }
        const Impl& impl;
    };
    // After the step: one whose middle went through something fixed is put back on its way to where it met
    // it, as fast as it was going: the next step finds it there and it strikes, bounces and breaks as any.
    void stop_gone_through() {
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        const JPH::SpecifiedBroadPhaseLayerFilter broad{JPH::BroadPhaseLayer(layers::fixed)};
        const JPH::SpecifiedObjectLayerFilter object{layers::fixed};
        const Slow slow(*this);
        for (const Middle& w : middles) {
            const JPH::Body* b = w.alone ? look.TryGetBody(w.id) : nullptr; // (a ragdoll's bones: see stop_dolls)
            if (b == nullptr) continue;
            const JPH::RVec3 was = to_jolt(w.at);
            const JPH::Vec3 moved(b->GetCenterOfMassPosition() - was);
            const float moved_sq = moved.LengthSq();
            if (moved_sq < 1e-8f) continue; // (a tenth of a millimetre: more, and one creeps in unseen)
            const float thin = b->GetShape()->GetInnerRadius();
            JPH::RayCastResult hit;
            bool met_one = system.GetNarrowPhaseQueryNoLock().CastRay(JPH::RRayCast(was, moved), hit, broad, object);
            if (any_kinematic && moved_sq > thin * thin) { // (slower, its contacts hold)
                JPH::RayCastResult palm;
                if (system.GetNarrowPhaseQueryNoLock().CastRay(JPH::RRayCast(was, moved), palm, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::moving)),
                                                               JPH::SpecifiedObjectLayerFilter(layers::moving), slow) &&
                    palm.mFraction > 0.0f && (!met_one || palm.mFraction < hit.mFraction)) {
                    hit = palm;
                    met_one = true;
                }
            }
            // (Begun inside something it is on its way out.)
            if (!met_one || !(hit.mFraction > 0.0f)) continue;
            const JPH::Body* wall = look.TryGetBody(hit.mBodyID);
            if (wall == nullptr) continue;
            const JPH::RVec3 met = was + hit.mFraction * moved;
            const JPH::Vec3 out = wall->GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, met);
            const float into = -moved.Dot(out);
            if (!(into > 0.0f)) continue; // (up out of the ground it was under)
            // One whose middle is in the air (a hoop, a table) may have it pass what it does not touch: it is
            // swept, see create.
            if (!middle_inside(*b->GetShape())) continue;
            JPH::BodyInterface& put = system.GetBodyInterfaceNoLock();
            const float deep = hit.mFraction * into; // (how far out its middle was)
            // (One put back here just before is right at the edge of this: it is not to be put there again.)
            if (deep > thin + 2e-3f) {
                const float share = hit.mFraction - thin / into; // (its middle a little clear of it)
                put.SetPosition(w.id, b->GetPosition() - (1.0f - share) * moved, JPH::EActivation::DontActivate);
                continue;
            }
            // It was half in already, and what it touches there did not hold it (sunk in the ground, its
            // contacts may push sideways only; over a kerb, up only). Put back as fast as it was it would
            // do the same step for ever: it goes no farther in, and is brought out a little each step.
            const JPH::Vec3 speed = b->GetLinearVelocity();
            const float inward = ((wall->IsStatic() ? JPH::Vec3::sZero() : wall->GetPointVelocity(met)) - speed).Dot(out);
            if (inward > 0.0f) put.SetLinearVelocity(w.id, speed + inward * out);
            // Straight out from where it is, so what it slid along the surface stays (back where it met it, one
            // a foot sweeps along would be behind the foot); else where it met it; else where it was: the first
            // with no other wall on the way.
            const JPH::RVec3 off = met + JPH::RVec3(1e-3f * out);
            const JPH::RVec3 up = met + JPH::RVec3(std::min(thin, deep + k_most_lift) * out);
            const auto open = [&](JPH::RVec3Arg to) {
                JPH::RayCastResult other;
                return !system.GetNarrowPhaseQueryNoLock().CastRay(JPH::RRayCast(off, JPH::Vec3(to - off)), other, broad, object);
            };
            JPH::RVec3 to = b->GetCenterOfMassPosition() + JPH::RVec3(back_out(into, deep, thin) * out);
            if (!open(to)) to = open(up) ? up : was;
            put.SetPosition(w.id, b->GetPosition() + (to - b->GetCenterOfMassPosition()), JPH::EActivation::DontActivate);
        }
    }
    // A ragdoll's bones are swept (see create), but one a mover left touching a wall is not stopped by that,
    // nor one that rode a mover: the doll is brought out whole, straight out of the wall, and the bones
    // that struck it lose their speed into it.
    void stop_dolls() {
        through_dolls.clear();
        for (const Middle& w : middles) {
            if (w.alone) continue;
            const auto bone = ragdoll_bones.find(to_id(w.id));
            if (bone == ragdoll_bones.end() || std::find(through_dolls.begin(), through_dolls.end(), bone->second.ragdoll) != through_dolls.end()) continue;
            if (into_fixed(w.id)) through_dolls.push_back(bone->second.ragdoll);
        }
        for (const RagdollId doll : through_dolls) {
            const std::vector<JPH::BodyID>& bones = ragdolls.at(doll).jolt_ids;
            bool clear = false;
            for (int round = 0; round < 4 && !clear; ++round) { // (into a corner: out of one wall, then the other)
                Vec3 by{};
                clear = true;
                for (const JPH::BodyID id : bones) {
                    const std::optional<Vec3> out = into_fixed(id);
                    if (!out) continue;
                    clear = false;
                    if (length(*out) > length(by)) by = *out;
                    const JPH::Vec3 speed = system.GetBodyInterfaceNoLock().GetLinearVelocity(id);
                    const JPH::Vec3 normal = to_jolt(*out).Normalized();
                    if (speed.Dot(normal) < 0.0f) system.GetBodyInterfaceNoLock().SetLinearVelocity(id, speed - speed.Dot(normal) * normal);
                }
                if (!clear) move_doll(bones, by);
            }
            // (Still in one: a steep gully. Left there: put back where it lay it would hang there for ever.)
        }
    }
    std::vector<RagdollId> through_dolls; // (scratch)
    void move_doll(const std::vector<JPH::BodyID>& bones, const Vec3& by) {
        for (const JPH::BodyID id : bones) {
            const JPH::Body* b = system.GetBodyLockInterfaceNoLock().TryGetBody(id);
            if (b != nullptr && b->IsDynamic()) put_middle(*b, b->GetCenterOfMassPosition() + JPH::RVec3(to_jolt(by)), b->GetRotation());
        }
    }
    // Whether a bone's middle went through something fixed since the step began: how far to bring it, straight
    // out, to be clear of it.
    std::optional<Vec3> into_fixed(JPH::BodyID id) const {
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        const JPH::Body* b = look.TryGetBody(id);
        if (b == nullptr || !b->IsDynamic()) return std::nullopt;
        const JPH::RVec3 lay = lay_at(*b);
        const JPH::Vec3 moved(b->GetCenterOfMassPosition() - lay);
        JPH::RayCastResult hit;
        if (moved.LengthSq() < 1e-8f ||
            !system.GetNarrowPhaseQueryNoLock().CastRay(JPH::RRayCast(lay, moved), hit, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::fixed)),
                                                        JPH::SpecifiedObjectLayerFilter(layers::fixed)) ||
            !(hit.mFraction > 0.0f)) {
            return std::nullopt;
        }
        const JPH::Body* wall = look.TryGetBody(hit.mBodyID);
        if (wall == nullptr || !middle_inside(*b->GetShape())) return std::nullopt;
        const JPH::Vec3 out = wall->GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, lay + hit.mFraction * moved);
        const float into = -moved.Dot(out);
        if (!(into > 0.0f)) return std::nullopt; // (up out of the ground it was under)
        return from_jolt(back_out(into, hit.mFraction * into, b->GetShape()->GetInnerRadius()) * out);
    }
    // How far out of a surface to bring a middle that went `into` it, begun `deep` out of it. (One half in
    // already is brought out a little each step, see stop_gone_through.)
    static float back_out(float into, float deep, float thin) {
        return into - deep + (deep > thin + 2e-3f ? thin : std::min(thin, deep + k_most_lift));
    }
    static bool middle_inside(const JPH::Shape& shape) {
        if (shape.GetType() == JPH::EShapeType::Convex) return true;
        JPH::AnyHitCollisionCollector<JPH::CollidePointCollector> any;
        shape.CollidePoint(JPH::Vec3::sZero(), JPH::SubShapeIDCreator(), any);
        return any.HadHit();
    }
    // After that step: those it woke (still as it began, so not kept) taken back along their
    // speed, where they would have been a step ago.
    void keep_woken(u64 step, const JPH::BodyIDVector& active) {
        const JPH::BodyLockInterfaceNoLock& look = system.GetBodyLockInterfaceNoLock();
        const float dt = static_cast<float>(PhysicsWorld::k_step_seconds);
        for (const JPH::BodyID id : active) {
            const usize i = id.GetIndex();
            if (i < drawn_from.size() && drawn_from[i].id == to_id(id) && drawn_from[i].step == step) continue;
            const JPH::Body* b = look.TryGetBody(id);
            if (b == nullptr || b->IsStatic()) continue;
            const JPH::Quat turn = b->GetRotation();
            const JPH::Vec3 w = b->GetAngularVelocity();
            const float angle = w.Length() * dt;
            const JPH::Quat was_turn =
                angle > 1e-7f && std::isfinite(angle) ? (JPH::Quat::sRotation(w / (angle / dt), -angle) * turn).Normalized() : turn;
            // (Jolt's speed is its centre of mass's: the body's origin is that far from it, turned as it was.)
            const JPH::RVec3 centre = b->GetCenterOfMassPosition() - JPH::RVec3(b->GetLinearVelocity() * dt);
            const JPH::RVec3 was = centre - JPH::RVec3(was_turn * b->GetShape()->GetCenterOfMass());
            if (!std::isfinite(static_cast<double>(was.GetX())) || !std::isfinite(static_cast<double>(was.GetY())) ||
                !std::isfinite(static_cast<double>(was.GetZ())) || !was_turn.IsNormalized()) {
                continue;
            }
            keep_before(id, step, was, was_turn);
        }
    }

    struct Ragdoll {
        std::vector<BodyId> bodies;                              // per bone
        std::vector<JPH::BodyID> jolt_ids;                       // the same, as Jolt has them
        std::vector<JPH::Ref<JPH::SwingTwistConstraint>> joints; // per bone; none for the root
        std::vector<Quat> targets;                               // as last driven
        RagdollDrive drive;
        bool driven = false;
    };
    std::unordered_map<RagdollId, Ragdoll> ragdolls;
    RagdollId next_ragdoll = 1;
    std::unordered_map<BodyId, RagdollBoneOf> ragdoll_bones; // by bone body

    struct Hinge {
        JPH::Ref<JPH::HingeConstraint> joint; // none: it holds no more
        BodyId a = k_no_body;
        BodyId b = k_no_body;
        HingeDesc desc;
        HingeState now;
    };
    std::map<HingeId, Hinge> hinges; // (in order: the same steps every run)
    HingeId next_hinge = 1;
    std::unordered_map<BodyId, u32> hinged; // how many hold each body
    u32 holding = 0;
    void let_go(Hinge& h, HingeState::Is why) {
        if (h.joint == nullptr) return;
        system.RemoveConstraint(h.joint);
        h.joint = nullptr;
        h.now.is = why;
        --holding;
        for (const BodyId body : {h.a, h.b}) {
            const auto it = hinged.find(body);
            if (it != hinged.end() && --it->second == 0) hinged.erase(it);
            const JPH::BodyID b = from_id(body);
            if (bodies_interface().IsAdded(b) && bodies_interface().GetMotionType(b) == JPH::EMotionType::Dynamic) {
                bodies_interface().ActivateBody(b); // (it may hang asleep)
            }
        }
    }
    // After a step: how far each is bent and how hard it was pulled; what gives.
    void work_hinges(float seconds) {
        if (holding == 0) return;
        for (auto& [id, h] : hinges) {
            if (h.joint == nullptr || !h.joint->IsActive()) continue;
            const float bent = h.joint->GetCurrentAngle();
            // (Round the back from +pi to -pi: the short way.)
            float turned = std::fabs(bent - h.now.bent);
            if (turned > JPH::JPH_PI) turned = std::fabs(turned - 2.0f * JPH::JPH_PI);
            // (Trembling at rest bends nothing.)
            if (turned > 1.0e-4f) h.now.worn += turned;
            h.now.bent = bent;
            h.now.force = h.joint->GetTotalLambdaPosition().Length() / seconds;
            if (h.now.force > h.desc.holds || std::fabs(bent) > h.desc.most || h.now.worn > h.desc.wears || !std::isfinite(h.now.force)) {
                let_go(h, HingeState::Is::torn);
            }
        }
    }
    // Kinematic bodies sent somewhere (move_kinematic) for the next step, and those the last step
    // got there: stopped before another step runs, unless sent again (a frame of two steps would
    // carry one as far again; until then it keeps its speed, for what it carries and lets go).
    // Kinematic bodies sent somewhere (move_kinematic), to be moved there over the steps of the
    // next call that runs any; and those that call got there, which stand from the call after
    // unless sent again.
    // (The engine's own vectors, made Jolt's when moved: Jolt's are aligned, and a struct padded
    // for them is a warning MSVC stops at.)
    struct KinematicMove {
        JPH::BodyID body;
        DVec3 position;
        Quat rotation;
    };
    std::vector<KinematicMove> kinematic_moves;
    std::unordered_map<u32, u32> kinematic_sent; // a body's place in kinematic_moves (hundreds are sent a frame: a giant's limbs)
    std::vector<JPH::BodyID> kinematic_arrived;
    void wake(const Ragdoll& r) {
        system.GetBodyInterface().ActivateBodies(r.jolt_ids.data(), static_cast<int>(r.jolt_ids.size()));
    }

    struct Character {
        CharacterDesc desc;
        JPH::Ref<JPH::CharacterVirtual> body;
        CharacterInput input;
        float jump_speed = 0.0f;
        float jump_wait = 0.0f; // seconds a jump asked for still waits for the ground
        // Plain types, not Jolt's SIMD ones (no alignment padding).
        Vec3 velocity{}; // how it moved in the last step (Jolt keeps the speed asked for)
        float vertical = 0.0f; // the speed up it was given in the last step
        float ground_rise = 0.0f; // the speed up of what it stood on, as its last step began
        Vec3 along{}; // what it goes along with (see Deck), as its last step began: what it stood on, or hopped off
        DVec3 previous{}; // where it was before the last step
        bool held = false;
        // Climbing (CharacterInput::climb): on the wall with this normal (flat, unit).
        bool climbing = false;
        JPH::BodyID wall;
        Vec3 wall_normal{};
        float climb_wait = 0.0f; // seconds before it may take hold again (pushed off)
        float out_from_under = 0.0f; // seconds it still reaches further for a face (just out from under an underside)
        // Pulling itself up onto a ledge: from, to, and how far (0 to 1);
        // with a ledge body, from and to are in its frame (a moving ledge).
        bool mantling = false;
        JPH::BodyID mantle_on;
        JPH::RefConst<JPH::Shape> room; // (clear_at's shape, made once)
        DVec3 mantle_from{};
        DVec3 mantle_to{};
        float mantle_t = 0.0f;
        // Carried (carry_character): by this body, held at `carry_at` in its frame.
        JPH::BodyID carrier;
        DVec3 carry_at{};
        // As last drawn (character_drawn, game thread): on what, where, and the gap left when
        // that changed (getting on or off a ride), eased out over k_ride_ease.
        JPH::BodyID drawn_on;
        DVec3 drawn_at{};
        DVec3 drawn_gap{};
        double drawn_flip = 0.0;
        bool drawn = false;
        // In water (as of its last step).
        bool swimming = false;
        float water_depth = 0.0f;
        bool was_wet = false; // (in water the step before: going in again is a splash)
        float surface_fall = 0.0f; // how fast the surface over its feet fell in its last step (m/s; a sea's swell)
        // Made again at another size (reshape_character): for this long (s) being pushed out of
        // what it now reaches into is not taken for speed of its own (no faster over the ground
        // than `calm_speed`, or than it asks to go).
        float calm = 0.0f;
        float calm_speed = 0.0f;
        // Those it was told to go past (CharacterInput::past) and is still in: gone through until they are clear of
        // each other, not flung apart when it is told no more; and how it is drawn out of them meanwhile.
        std::array<CharacterId, 8> passing{};
        Vec3 parting{};
        std::vector<std::pair<BodyId, u32>> against; // the fixed bodies' parts it touched after its last step
    };
    std::map<CharacterId, Character> characters; // in id order: the same steps every run

    // A character's own body: moved with it, never by the body calls.
    // (Asked for every body a character's ray meets: looked up, not scanned for.)
    std::unordered_map<JPH::uint32, const Character*> character_bodies;
    u32 slipping = 0; // characters told to slip (none: nothing is looked up as they move)
    static bool may_slip(const Character& c) { return c.input.slips || c.input.past != k_no_character || c.passing[0] != k_no_character; }
    const Character* character_at(CharacterId id) const {
        const auto it = characters.find(id);
        return it == characters.end() ? nullptr : &it->second;
    }
    // Whether one of the two slips through the other (CharacterInput::slips, past).
    bool slip_past(const Character& me, const JPH::BodyID& id) const {
        const auto it = character_bodies.find(id.GetIndexAndSequenceNumber());
        if (it == character_bodies.end()) return false;
        const Character& other = *it->second;
        const bool mine = me.input.slips && (other.input.lets_slip || me.input.gets_out);
        const bool its = other.input.slips && (me.input.lets_slip || other.input.gets_out);
        const auto goes_past = [this](const Character& a, const Character& b) {
            if (a.input.past != k_no_character && character_at(a.input.past) == &b) return true;
            return std::any_of(a.passing.begin(), a.passing.end(), [&](CharacterId in) { return in != k_no_character && character_at(in) == &b; });
        };
        const bool one = goes_past(me, other) || goes_past(other, me);
        if (!mine && !its && !one) return false;
        return std::max(me.desc.radius, other.desc.radius) <= 2.0f * std::min(me.desc.radius, other.desc.radius);
    }
    // Where it wants to go over the ground: as told, and out of who it is still in.
    JPH::Vec3 asks(const Character& c) const {
        const Vec3 out = slipping > 0 ? c.parting : Vec3{};
        return {c.input.velocity.x + out.x, 0.0f, c.input.velocity.z + out.z};
    }
    // Before a step: who is still in whom (see Character::passing).
    void part_those_passing() {
        if (slipping == 0) return;
        for (auto& [id, c] : characters) c.parting = {};
        for (auto& [id, c] : characters) {
            const bool was = may_slip(c);
            if (c.input.past != k_no_character && c.input.past != id && std::find(c.passing.begin(), c.passing.end(), c.input.past) == c.passing.end()) {
                // (In more than so many at once: the first of them is let go.)
                if (c.passing.back() != k_no_character) std::copy(c.passing.begin() + 1, c.passing.end(), c.passing.begin());
                auto free = std::find(c.passing.begin(), c.passing.end(), k_no_character);
                *(free != c.passing.end() ? free : c.passing.end() - 1) = c.input.past;
            }
            usize kept = 0;
            for (const CharacterId other : c.passing) {
                const auto it = other != k_no_character ? characters.find(other) : characters.end();
                if (it == characters.end()) continue;
                Character& o = it->second;
                const JPH::Vec3 off(c.body->GetPosition() - o.body->GetPosition());
                const float apart = std::hypot(off.GetX(), off.GetZ()), touching = c.desc.radius + o.desc.radius + 2.0f * c.body->GetCharacterPadding();
                const bool clear = apart > touching || off.GetY() > o.desc.height || -off.GetY() > c.desc.height;
                if (clear && other != c.input.past) continue;
                c.passing[kept++] = other;
                if (clear || other == c.input.past || o.input.past == id) continue; // (on their way through each other still)
                // (Right in it: to one side, whichever.)
                const Vec3 away = apart > 1e-3f ? Vec3{off.GetX() / apart, 0.0f, off.GetZ() / apart} : Vec3{1.0f, 0.0f, 0.0f};
                c.parting = c.parting + away * k_parting_speed;
                o.parting = o.parting - away * k_parting_speed;
            }
            std::fill(c.passing.begin() + static_cast<std::ptrdiff_t>(kept), c.passing.end(), k_no_character);
            slipping += (may_slip(c) ? 1u : 0u) - (was ? 1u : 0u); // (unsigned: wraps back)
        }
        for (auto& [id, c] : characters) {
            const float l = length(c.parting);
            if (!(l > 0.0f)) continue;
            c.parting = c.parting * (std::min(l, k_parting_speed) / l);
            // (Not over an edge: the other one goes.)
            if (!c.body->IsSupported()) continue;
            const Vec3 on = c.parting * (0.6f * c.desc.radius / length(c.parting));
            const NotItsOwn others(*this, c.desc.user, &c);
            const NoPeople things(*this, others);
            const float over = c.desc.step_height + 0.1f;
            const JPH::RRayCast down{c.body->GetPosition() + JPH::Vec3(on.x, over, on.z), JPH::Vec3(0.0f, -2.0f * over, 0.0f)};
            JPH::RayCastResult there;
            if (!system.GetNarrowPhaseQuery().CastRay(down, there, system.GetDefaultBroadPhaseLayerFilter(layers::moving), system.GetDefaultLayerFilter(layers::moving), things)) c.parting = {};
        }
    }
    bool is_character_body(JPH::BodyID b) const { return character_bodies.contains(b.GetIndexAndSequenceNumber()); }
    // Who stands on something that moves (a boat's deck, a lift) takes its step as if that stood still and all else went
    // past it, and is carried along with it once all have stepped (`carried_along`). Stepped as the world sees it, what
    // it meets would be where it was a step ago and itself ahead of that by the deck's way, and how far it got be judged
    // with that way in it: no step is climbed on a deck faster than one walks.
    // One in the air goes on so with what they hopped off, and who stands on somebody goes with them.
    static bool aboard(const Character& c, JPH::BodyID deck) { return !deck.IsInvalid() && c.body->GetGroundBodyID() == deck; }
    // (Padded to what its vectors are aligned to: meant, C4324.)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    struct Deck final : JPH::CharacterContactListener {
        const Impl* impl = nullptr;
        JPH::BodyID id;
        JPH::RVec3 centre = JPH::RVec3::sZero(); // of what is stood on, and how it moves
        JPH::Vec3 linear = JPH::Vec3::sZero();
        JPH::Vec3 angular = JPH::Vec3::sZero();
        void OnAdjustBodyVelocity(const JPH::CharacterVirtual*, const JPH::Body& body, JPH::Vec3& v, JPH::Vec3& w) override {
            // (Others' own bodies are put where they are, with no speed: theirs is what carries them.)
            if (const auto it = impl->character_bodies.find(body.GetID().GetIndexAndSequenceNumber()); it != impl->character_bodies.end()) {
                v = aboard(*it->second, id) ? JPH::Vec3::sZero() : to_jolt(it->second->along) - linear - angular.Cross(JPH::Vec3(body.GetCenterOfMassPosition() - centre));
                w = JPH::Vec3::sZero(); // (round: how they turn is nothing to who meets them)
                return;
            }
            v -= linear + angular.Cross(JPH::Vec3(body.GetCenterOfMassPosition() - centre));
            w -= angular;
        }
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    Deck deck;
    struct Ride {
        Character* who = nullptr;
        JPH::BodyID on;
        Vec3 speed{};
    };
    std::vector<Ride> carried_along; // in this step
    // What may be in the way of one carried along: all that does not go with it (the deck itself, others aboard,
    // what is loaded on it).
    struct PassedBy final : JPH::BodyFilter {
        const Impl& impl;
        JPH::BodyID deck;
        JPH::Vec3 speed;
        const NotItsOwn& others;
        PassedBy(const Impl& i, JPH::BodyID on, JPH::Vec3Arg v, const NotItsOwn& o) : impl(i), deck(on), speed(v), others(o) {}
        bool ShouldCollide(const JPH::BodyID& id) const override {
            if (id == deck || !others.ShouldCollide(id)) return false;
            const auto it = impl.character_bodies.find(id.GetIndexAndSequenceNumber());
            if (it == impl.character_bodies.end()) return true;
            if (aboard(*it->second, deck)) return false;
            const JPH::Vec3 along = to_jolt(it->second->along);
            const float apart = along.LengthSq() > 0.0f ? k_passing : k_ashore;
            return (along - speed).LengthSq() > apart * apart;
        }
        bool ShouldCollideLocked(const JPH::Body& b) const override {
            return !b.IsSensor() && (b.IsStatic() || (b.GetLinearVelocity() - speed).LengthSq() > k_passing * k_passing || impl.is_character_body(b.GetID()));
        }
    };
    static constexpr float k_ashore = 0.1f;  // m/s; carried faster than that, one meets those who stand on still ground on the way
    static constexpr float k_carried = 1.0f; // m/s; slower, a light thing stood on is taken as the world sees it
    static constexpr float k_off = 8.0f;     // m/s; going so much otherwise, one in the air has left what it hopped off
    static constexpr float k_throws_up = 3.5f; // m/s; what goes up faster and stops lets go of who stands on it
    static constexpr float k_passing = 3.0f; // m/s; slower past each other, they meet in their own steps
    // What it goes along with in this step, at `ground` what it stands on; none: false (else `deck` is that).
    bool on_deck(Character& c, const JPH::Vec3& ground) {
        const JPH::CharacterVirtual& cv = *c.body;
        const JPH::Vec3 was = to_jolt(c.along);
        c.along = {};
        deck.impl = this;
        deck.id = {};
        deck.linear = deck.angular = JPH::Vec3::sZero();
        deck.centre = cv.GetPosition();
        if (cv.GetGroundBodyID().IsInvalid()) { // in the air: until it lands, or something stopped it
            const JPH::Vec3 over(c.velocity.x - was.GetX(), 0.0f, c.velocity.z - was.GetZ());
            if (over.LengthSq() > k_off * k_off) return false;
            deck.linear = JPH::Vec3(was.GetX(), 0.0f, was.GetZ());
        } else if (is_character_body(cv.GetGroundBodyID())) {
            deck.linear = ground;
        } else {
            if (!(ground.LengthSq() > 1e-6f)) return false;
            const JPH::BodyLockRead lock(system.GetBodyLockInterface(), cv.GetGroundBodyID());
            if (!lock.Succeeded()) { // (taken away from under it)
                deck.linear = JPH::Vec3(was.GetX(), 0.0f, was.GetZ());
                c.along = from_jolt(deck.linear);
                return deck.linear.LengthSq() > 1e-6f;
            }
            if (lock.GetBody().IsStatic()) return false;
            const JPH::Body& on = lock.GetBody();
            if (on.IsDynamic() && on.GetMotionProperties()->GetInverseMass() * cv.GetMass() > 1.0f) {
                // (What is lighter than who stands on it, a box, a plank, somebody lying there, trembles under the
                // weight: only the way it is carried itself counts.)
                deck.linear = JPH::Vec3(ground.GetX(), 0.0f, ground.GetZ());
                if (!(deck.linear.LengthSq() > k_carried * k_carried)) return false;
            } else {
                deck.id = on.GetID();
                deck.centre = on.GetCenterOfMassPosition();
                deck.linear = on.GetLinearVelocity();
                deck.angular = on.GetAngularVelocity();
            }
        }
        c.along = from_jolt(deck.id.IsInvalid() ? deck.linear : ground);
        return to_jolt(c.along).LengthSq() > 1e-6f;
    }
    void carry_along(float dt) {
        const auto broad = system.GetDefaultBroadPhaseLayerFilter(layers::moving);
        const auto layer = system.GetDefaultLayerFilter(layers::moving);
        for (const Ride& r : carried_along) {
            Character& c = *r.who;
            JPH::CharacterVirtual& cv = *c.body;
            const JPH::Vec3 speed = to_jolt(r.speed), by = speed * dt;
            const NotItsOwn others(*this, c.desc.user, &c);
            const PassedBy passed(*this, r.on, speed, others);
            struct Any final : JPH::CastShapeCollector {
                bool met = false;
                void AddHit(const JPH::ShapeCastResult&) override {
                    met = true;
                    ForceEarlyOut();
                }
            } way;
            const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(cv.GetShape(), JPH::Vec3::sOne(), cv.GetCenterOfMassTransform(), by + speed.NormalizedOr(JPH::Vec3::sZero()) * (2.0f * cv.GetCharacterPadding()));
            system.GetNarrowPhaseQuery().CastShape(cast, {}, cv.GetPosition(), way, broad, layer, passed);
            if (way.met) { // (a quay's wall, a tunnel's mouth: along it, or left behind by what it stood on)
                const JPH::RVec3 from = cv.GetPosition();
                const JPH::Vec3 asked = cv.GetLinearVelocity();
                cv.SetLinearVelocity(speed);
                cv.Update(dt, JPH::Vec3::sZero(), broad, layer, passed, {}, temp);
                const JPH::Vec3 went(cv.GetPosition() - from);
                c.velocity = from_jolt(to_jolt(c.velocity) - speed + went / dt);
                cv.SetLinearVelocity(asked);
                cv.RefreshContacts(broad, layer, others, {}, temp);
            } else {
                cv.SetPosition(cv.GetPosition() + by);
            }
            cv.UpdateGroundVelocity(); // (where it is now)
        }
        carried_along.clear();
    }
    void index_character(const Character& c) { character_bodies.insert_or_assign(c.body->GetInnerBodyID().GetIndexAndSequenceNumber(), &c); }
    CharacterId next_character = 1;

    // The water (set_water), cut into parts (a lake's shore, the sea, a
    // river's stretch), each with the ground it covers and its highest
    // surface, filed in a grid of k_water_cell squares (the sea, and a part
    // over k_water_cells_most squares, everywhere): a point finds the few
    // parts there, and a body over all of them none.
    struct WaterPart {
        u32 water = 0;
        u32 segment = 0;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        bool everywhere = false;
        float top = 0.0f;
    };
    static constexpr double k_water_cell = 128.0;
    static constexpr double k_water_cells_most = 65536.0;
    std::vector<world::Water> water;
    std::vector<WaterPart> water_parts;
    std::vector<u32> water_everywhere;                      // parts looked at anywhere
    std::unordered_map<u64, std::vector<u32>> water_grid;   // the rest, by square
    float water_top = -std::numeric_limits<float>::infinity(); // the highest surface of all (still)
    // The sea's swell (set_swell), its clock (moved on by each step), and
    // how high it lifts the seas at most (sea_lift: the highest sea's waves).
    world::Swell swell;
    double swell_seconds = 0.0;
    double tide = 0.0;       // set_tide
    double woken_tide = 0.0; // the tide when those in the sea were last woken
    std::vector<double> tidal; // by body: the level of the sea a river runs out into (tidal_river), else not a number
    bool any_tidal = false;
    std::vector<PhysicsWorld::BodyRipple> ripples; // set_water_ripples, by body
    float sea_lift = 0.0f;
    double woken_reach = 0.0; // the swell's reach when sleepers in the seas were last woken
    // The giant waves of the seas (Water::giants) at `seconds` on the swell's clock.
    struct Giant {
        u32 water = 0;
        world::GiantWaveNow now;
    };
    std::vector<Giant> giants; // those there now
    double giants_at = std::numeric_limits<double>::quiet_NaN(); // the clock they were worked out for
    bool any_giants = false;
    double giants_rise() const {
        double most = 0.0;
        for (const Giant& g : giants) most = std::max(most, static_cast<double>(g.now.height));
        return most;
    }
    void move_giants() {
        if (!any_giants || giants_at == swell_seconds) return;
        giants_at = swell_seconds;
        giants.clear();
        for (u32 i = 0; i < water.size(); ++i) {
            if (water[i].kind != world::WaterKind::sea || !water[i].visible) continue;
            for (const world::GiantWave& g : water[i].giants) {
                const world::GiantWaveNow now = world::giant_wave_now(g, swell_seconds);
                if (now.height > 0.0f) giants.push_back({i, now});
            }
        }
    }
    // What lies still where one comes is woken before it is there: four times a second, a strip from its crest to
    // where the water ahead of it starts to draw off, in pieces along it (none where it is not high; nor what lies
    // far under it).
    void wake_before_giants() {
        if (giants.empty() || floated % 15 != 0) return;
        for (const Giant& g : giants) {
            const double dx = static_cast<double>(g.now.dir_x), dz = static_cast<double>(g.now.dir_z);
            const double length = static_cast<double>(g.now.length), half = static_cast<double>(g.now.half_width);
            const double from = -static_cast<double>(world::k_giant_front) * length, to = 0.45 * length;
            const double pieces = std::clamp(std::ceil(4.0 * half / length), 1.0, 16.0), reach = half / pieces;
            for (double k = 0.0; k < pieces; k += 1.0) {
                const double along = -half + (2.0 * k + 1.0) * reach;
                const double cx = g.now.x - dz * along, cz = g.now.z + dx * along;
                const double tall = std::max({world::giant_wave_at(g.now, cx, cz).height, world::giant_wave_at(g.now, cx + dz * reach, cz - dx * reach).height,
                                              world::giant_wave_at(g.now, cx - dz * reach, cz + dx * reach).height});
                if (tall < 0.2) continue;
                const double mx = cx + dx * 0.5 * (from + to), mz = cz + dz * 0.5 * (from + to), deep = 0.5 * (to - from);
                const double rx = deep * std::fabs(dx) + reach * std::fabs(dz), rz = deep * std::fabs(dz) + reach * std::fabs(dx);
                const double still = static_cast<double>(water[g.water].level) + (std::isfinite(tidal[g.water]) ? tide : 0.0);
                wake_in(JPH::AABox(JPH::Vec3(static_cast<float>(mx - rx), static_cast<float>(still - 2.0 * tall - swell_reach() - 2.0), static_cast<float>(mz - rz)),
                                   JPH::Vec3(static_cast<float>(mx + rx), static_cast<float>(still + tall + swell_reach() + 1.0), static_cast<float>(mz + rz))));
            }
        }
    }
    // How far over its still level any sea may rise now.
    double tide_rise() const { return any_tidal ? std::max(tide, 0.0) : 0.0; }
    double swell_reach() const { return static_cast<double>(sea_lift) * static_cast<double>(world::swell_most(swell)); }

    // Water that moves (set_moving_water): its corners, copied.
    struct Moving {
        bool on = false;
        double x = 0.0, z = 0.0, base = 0.0, spacing = 0.0;
        u32 across = 0, down = 0;
        u32 water = 0;
        float top = 0.0f; // its highest surface (from base)
        std::vector<float> level, flow_x, flow_z;
        // Waking what its surface passes: each corner's level when the
        // bodies by it were last woken, and the box of the corners that
        // have moved from that since (woken together, a few times a second).
        std::vector<float> woken_level;
        bool stirred = false;
        u32 i0 = 0, j0 = 0, i1 = 0, j1 = 0;
        float low = 0.0f, high = 0.0f;
        double since = 0.0; // seconds since the last such waking
    } moving_water;
    static constexpr float k_moving_wake_change = 0.02f; // metres a corner's surface moves before it wakes what is there
    static constexpr double k_moving_wake_every = 0.25;
    static constexpr float k_moving_wake_reach = 1.0f; // metres over and under the surface's sweep
    bool in_moving(double x, double z) const {
        return moving_water.on && x >= moving_water.x && z >= moving_water.z && x <= moving_water.x + moving_water.spacing * (moving_water.across - 1) &&
               z <= moving_water.z + moving_water.spacing * (moving_water.down - 1);
    }
    // The moving water at a point in_moving: its surface and flow, between
    // the four corners round it.
    world::WaterHere moving_at(double x, double z) const {
        const double fx = std::clamp((x - moving_water.x) / moving_water.spacing, 0.0, static_cast<double>(moving_water.across - 1));
        const double fz = std::clamp((z - moving_water.z) / moving_water.spacing, 0.0, static_cast<double>(moving_water.down - 1));
        const u32 i = std::min(static_cast<u32>(fx), moving_water.across - 2);
        const u32 j = std::min(static_cast<u32>(fz), moving_water.down - 2);
        const float a = static_cast<float>(fx - i), b = static_cast<float>(fz - j);
        const usize c = static_cast<usize>(j) * moving_water.across + i;
        const auto mix = [&](const std::vector<float>& v) {
            const float near = v[c] + (v[c + 1] - v[c]) * a;
            const float far = v[c + moving_water.across] + (v[c + moving_water.across + 1] - v[c + moving_water.across]) * a;
            return near + (far - near) * b;
        };
        world::WaterHere here;
        here.water = &water[moving_water.water]; // (kept in range: set_moving, set_water)
        here.level = static_cast<float>(moving_water.base + static_cast<double>(mix(moving_water.level)));
        here.flow_x = mix(moving_water.flow_x);
        here.flow_z = mix(moving_water.flow_z);
        return here;
    }
    void wake_in_moving() {
        if (!moving_water.on) return;
        constexpr float far = 1.0e7f;
        wake_in(JPH::AABox(JPH::Vec3(static_cast<float>(moving_water.x), -far, static_cast<float>(moving_water.z)),
                           JPH::Vec3(static_cast<float>(moving_water.x + moving_water.spacing * (moving_water.across - 1)),
                                     // (up to where still water stood too: what floated on it falls)
                                     std::max(static_cast<float>(moving_water.base) + moving_water.top, water_top) + 1.0f,
                                     static_cast<float>(moving_water.z + moving_water.spacing * (moving_water.down - 1)))));
        moving_water.woken_level = moving_water.level;
        moving_water.stirred = false;
        moving_water.since = 0.0;
    }
    // Only what the surface has passed since it was last woken: a body
    // asleep on a dry bed the water reaches, one afloat where the level
    // moves. Under still water, or sunk well under it, they sleep on.
    void wake_stirred() {
        if (!moving_water.on || !moving_water.stirred) return;
        const Moving& m = moving_water;
        const float base = static_cast<float>(m.base);
        wake_in(JPH::AABox(JPH::Vec3(static_cast<float>(m.x + m.spacing * m.i0), base + m.low - k_moving_wake_reach,
                                     static_cast<float>(m.z + m.spacing * m.j0)),
                           JPH::Vec3(static_cast<float>(m.x + m.spacing * m.i1), base + m.high + k_moving_wake_reach,
                                     static_cast<float>(m.z + m.spacing * m.j1))));
        moving_water.stirred = false;
        moving_water.since = 0.0;
    }
    void set_moving(const PhysicsWorld::MovingWater* w) {
        const bool was = moving_water.on;
        const usize corners = w != nullptr ? static_cast<usize>(w->across) * w->down : 0;
        const bool usable = w != nullptr && w->across >= 2 && w->down >= 2 && w->across <= 4097 && w->down <= 4097 &&
                            std::isfinite(w->x) && std::isfinite(w->z) && std::isfinite(w->base) &&
                            std::isfinite(w->spacing) && w->spacing > 0.0f && w->level.size() == corners &&
                            w->flow_x.size() == corners && w->flow_z.size() == corners && w->water < water.size();
        if (!usable) {
            if (was) wake_in_moving(); // (gone: what rode it falls, or floats on the still water)
            moving_water.on = false;
            return;
        }
        // (Another rectangle: all of it anew.)
        const bool same = was && moving_water.x == w->x && moving_water.z == w->z && moving_water.base == w->base &&
                          moving_water.spacing == static_cast<double>(w->spacing) && moving_water.across == w->across &&
                          moving_water.down == w->down && moving_water.woken_level.size() == corners;
        if (was && !same) wake_in_moving();
        moving_water.x = w->x;
        moving_water.z = w->z;
        moving_water.base = w->base;
        moving_water.spacing = static_cast<double>(w->spacing);
        moving_water.across = w->across;
        moving_water.down = w->down;
        moving_water.water = w->water;
        moving_water.level.resize(corners);
        moving_water.flow_x.resize(corners);
        moving_water.flow_z.resize(corners);
        float top = -std::numeric_limits<float>::infinity();
        for (usize n = 0; n < corners; ++n) {
            // (A bad number: dry there, still.)
            const bool good = std::isfinite(w->level[n]) && std::isfinite(w->flow_x[n]) && std::isfinite(w->flow_z[n]);
            moving_water.level[n] = good ? w->level[n] : -1.0e6f;
            moving_water.flow_x[n] = good ? w->flow_x[n] : 0.0f;
            moving_water.flow_z[n] = good ? w->flow_z[n] : 0.0f;
            top = std::max(top, moving_water.level[n]);
            if (same && std::abs(moving_water.level[n] - moving_water.woken_level[n]) > k_moving_wake_change) {
                Moving& m = moving_water;
                const u32 i = static_cast<u32>(n % m.across), j = static_cast<u32>(n / m.across);
                const float low = std::min(m.level[n], m.woken_level[n]), high = std::max(m.level[n], m.woken_level[n]);
                // (The squares round the corner: its level reaches a spacing each way.)
                const u32 i0 = i > 0 ? i - 1 : 0, j0 = j > 0 ? j - 1 : 0;
                const u32 i1 = std::min(i + 1, m.across - 1), j1 = std::min(j + 1, m.down - 1);
                if (!m.stirred) {
                    m.stirred = true;
                    m.i0 = i0, m.j0 = j0, m.i1 = i1, m.j1 = j1;
                    m.low = low, m.high = high;
                } else {
                    m.i0 = std::min(m.i0, i0), m.j0 = std::min(m.j0, j0);
                    m.i1 = std::max(m.i1, i1), m.j1 = std::max(m.j1, j1);
                    m.low = std::min(m.low, low), m.high = std::max(m.high, high);
                }
                m.woken_level[n] = m.level[n];
            }
        }
        moving_water.top = top;
        moving_water.on = true;
        if (!same) wake_in_moving(); // (come, or moved: all in it)
    }

    static i64 water_square(double v) { return static_cast<i64>(std::floor(v / k_water_cell)); }
    static u64 water_key(i64 x, i64 z) {
        return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u64>(static_cast<u32>(z));
    }

    void set_water(std::span<const world::Water> w) {
        std::vector<world::Water> copy(w.begin(), w.end()); // (w may be this world's own)
        water = std::move(copy);
        moving_water.on = false; // (the water it was one of may be another now: given again by who gives it)
        water_parts.clear();
        water_everywhere.clear();
        water_grid.clear();
        water_top = -std::numeric_limits<float>::infinity();
        sea_lift = 0.0f;
        tidal.assign(water.size(), std::numeric_limits<double>::quiet_NaN());
        any_tidal = false;
        giants.clear();
        giants_at = std::numeric_limits<double>::quiet_NaN();
        any_giants = std::any_of(water.begin(), water.end(), [](const world::Water& body) { return !body.giants.empty(); });
        move_giants();
        for (const world::Water& sea : water) {
            if (sea.kind != world::WaterKind::sea || !sea.visible || !(sea.tide > 0.0f)) continue;
            for (usize i = 0; i < water.size(); ++i) {
                if (&water[i] == &sea || world::tidal_river(water[i], sea, water)) tidal[i] = static_cast<double>(sea.level);
            }
            any_tidal = true;
        }
        for (u32 i = 0; i < water.size(); ++i) {
            const world::Water& b = water[i];
            if (!b.visible) continue; // (not there)
            if (b.kind != world::WaterKind::river) note_lowest(static_cast<double>(b.level) - 0.5 * static_cast<double>(b.tide));
            if (b.kind == world::WaterKind::sea) sea_lift = std::max(sea_lift, world::swell_scale(b));
            if (b.kind == world::WaterKind::river) {
                for (u32 k = 0; k + 1 < b.path.size(); ++k) {
                    const world::RiverPoint& p = b.path[k];
                    const world::RiverPoint& q = b.path[k + 1];
                    const double half = 0.5 * std::max(p.width, q.width);
                    WaterPart part{i, k, std::min(p.x, q.x) - half, std::min(p.z, q.z) - half,
                                   std::max(p.x, q.x) + half, std::max(p.z, q.z) + half, false,
                                   std::max(p.level, q.level)};
                    water_parts.push_back(part);
                }
            } else {
                WaterPart part{i, 0, 0.0, 0.0, 0.0, 0.0, false, b.level};
                part.everywhere = !world::water_bounds(b, part.x0, part.z0, part.x1, part.z1);
                water_parts.push_back(part);
            }
        }
        for (u32 n = 0; n < water_parts.size(); ++n) {
            WaterPart& part = water_parts[n];
            if (!std::isfinite(part.top)) continue; // (unchecked data)
            // (Unchecked data: a part out past any world, or not a number, looked at everywhere.)
            constexpr double k_far = 1.0e12;
            if (!(std::fabs(part.x0) < k_far && std::fabs(part.x1) < k_far && std::fabs(part.z0) < k_far &&
                  std::fabs(part.z1) < k_far)) {
                part.everywhere = true;
            }
            water_top = std::max(water_top, part.top);
            if (!part.everywhere) {
                const double across = std::floor(part.x1 / k_water_cell) - std::floor(part.x0 / k_water_cell) + 1.0;
                const double down = std::floor(part.z1 / k_water_cell) - std::floor(part.z0 / k_water_cell) + 1.0;
                if (!(across * down <= k_water_cells_most)) part.everywhere = true;
            }
            if (part.everywhere) {
                water_everywhere.push_back(n);
                continue;
            }
            for (i64 z = water_square(part.z0); z <= water_square(part.z1); ++z) {
                for (i64 x = water_square(part.x0); x <= water_square(part.x1); ++x) water_grid[water_key(x, z)].push_back(n);
            }
        }
    }

    // The water at (x, z) as world::water_at has it (each body's nearest
    // stretch, then the highest surface), if its surface is over `bottom`.
    struct WaterFound {
        u32 water = 0;
        double nearness = 0.0;
        world::WaterHere here;
    };
    // What stands in running water (set_water_obstacles), each with the box round it where it does anything.
    struct Obstacle {
        world::WaterObstacle o;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    };
    std::vector<Obstacle> obstacles;
    std::vector<world::WaterObstacle> obstacles_given; // (as given: water_obstacles())
    // The water at a point parted by what stands in it there (not the sea's).
    void part_round(world::WaterHere& here, double x, double z) const {
        if (obstacles.empty() || here.water == nullptr || here.water->kind == world::WaterKind::sea) return;
        double fx = 0.0, fz = 0.0, h = 0.0;
        for (const Obstacle& ob : obstacles) {
            if (x < ob.x0 || x > ob.x1 || z < ob.z0 || z > ob.z1) continue;
            // (Other water, a pool under a fall: none.)
            const double share = world::obstacle_water(ob.o, x, z, here.level);
            if (!(share > 0.0)) continue;
            const world::ObstacleFlow f = world::obstacle_flow(ob.o, x, z, swell_seconds);
            fx += f.flow_x * share;
            fz += f.flow_z * share;
            h += f.height * share;
        }
        here.flow_x = static_cast<float>(here.flow_x + fx);
        here.flow_z = static_cast<float>(here.flow_z + fz);
        here.level = static_cast<float>(here.level + h);
    }
    mutable std::vector<WaterFound> water_found; // (water_over's scratch: the stepping thread's)
    mutable std::vector<WaterFound> water_asked; // (PhysicsWorld::water_at's: the caller's thread, between steps)
    std::optional<world::WaterHere> water_over(double x, double z, double bottom) const {
        return water_over(x, z, bottom, water_found);
    }
    std::optional<world::WaterHere> water_over(double x, double z, double bottom,
                                               std::vector<WaterFound>& found) const {
        if (!std::isfinite(x) || !std::isfinite(z)) return std::nullopt;
        // Water that moves: its own surface there in place of the lakes and
        // rivers (it was woken from them); a sea over it is the sea still.
        const bool moves = in_moving(x, z);
        if (moves && water_everywhere.empty()) {
            world::WaterHere here = moving_at(x, z);
            part_round(here, x, z);
            if (!(static_cast<double>(here.level) > bottom)) return std::nullopt;
            return here;
        }
        if (!moves && !(static_cast<double>(water_top) + swell_reach() + tide_rise() + giants_rise() > bottom)) {
            return std::nullopt;
        }
        found.clear();
        const auto offer = [&](u32 n) {
            const WaterPart& part = water_parts[n];
            if (!part.everywhere && (x < part.x0 || x > part.x1 || z < part.z0 || z > part.z1)) return;
            if (moves && water[part.water].kind != world::WaterKind::sea) return;
            double nearness = 0.0;
            std::optional<world::WaterHere> h = world::water_part_at(water[part.water], part.segment, x, z, nearness);
            if (!h) return;
            if (tide != 0.0 && std::isfinite(tidal[part.water])) {
                h->level = static_cast<float>(water[part.water].kind == world::WaterKind::sea
                                                  ? static_cast<double>(h->level) + tide
                                                  : world::tidal_level(static_cast<double>(h->level), tidal[part.water], tide));
            }
            if (water[part.water].kind == world::WaterKind::sea) {
                // Risen or fallen with the swell, leaning with it.
                const double scale = world::swell_scale(water[part.water]);
                if (scale > 0.0) {
                    const world::SwellHere sw = world::swell_at(swell, x, z, swell_seconds);
                    h->level = static_cast<float>(static_cast<double>(h->level) + scale * sw.height);
                    h->slope_x = static_cast<float>(scale * sw.slope_x);
                    h->slope_z = static_cast<float>(scale * sw.slope_z);
                }
                for (const Giant& g : giants) {
                    if (g.water != part.water) continue;
                    const world::GiantHere big = world::giant_wave_at(g.now, x, z);
                    const float dx = g.now.dir_x, dz = g.now.dir_z;
                    h->level += static_cast<float>(big.height);
                    h->slope_x += dx * static_cast<float>(big.slope);
                    h->slope_z += dz * static_cast<float>(big.slope);
                    h->flow_x += dx * static_cast<float>(big.flow);
                    h->flow_z += dz * static_cast<float>(big.flow);
                }
            }
            for (WaterFound& f : found) {
                if (f.water != part.water) continue;
                if (nearness < f.nearness) f = {part.water, nearness, *h}; // (a nearer stretch of the same river)
                return;
            }
            found.push_back({part.water, nearness, *h});
        };
        for (const u32 n : water_everywhere) offer(n);
        const auto square = water_grid.find(water_key(water_square(x), water_square(z)));
        if (square != water_grid.end()) {
            for (const u32 n : square->second) offer(n);
        }
        std::optional<world::WaterHere> best;
        if (moves) best = moving_at(x, z);
        for (const WaterFound& f : found) {
            if (!best || f.here.level > best->level) best = f.here;
        }
        if (best) part_round(*best, x, z);
        if (!best || !(static_cast<double>(best->level) > bottom)) return std::nullopt;
        return best;
    }

    // Whether `from` (top of a body or a head, under the surface) is in a
    // room the water does not reach: something fixed over it before the
    // surface (a ceiling) and something fixed under it (a floor) at most
    // k_water_room_height apart, `low` metres under `from` being its own
    // bottom. A tunnel or a basement under a lake is dry; the open water
    // under a pontoon, an overhang, a pier or a hull's bottom (no floor
    // near, the bed itself no floor: the terrain's heightfield) is not.
    bool roofed(const JPH::RVec3& from, double level, float low) const {
        const double up = level - static_cast<double>(from.GetY());
        if (!(up > 0.0)) return false;
        const JPH::SpecifiedBroadPhaseLayerFilter broad{JPH::BroadPhaseLayer(layers::fixed)};
        const JPH::SpecifiedObjectLayerFilter object{layers::fixed};
        JPH::RayCastResult ceiling;
        const float reach = std::min(static_cast<float>(up), k_water_room_height);
        if (!system.GetNarrowPhaseQuery().CastRay(JPH::RRayCast(from, JPH::Vec3(0.0f, reach, 0.0f)), ceiling, broad, object)) {
            return false;
        }
        const float over = ceiling.mFraction * reach;
        const float under = k_water_room_height - over;
        if (!(under > low)) return false;
        JPH::RayCastResult floor;
        if (!system.GetNarrowPhaseQuery().CastRay(JPH::RRayCast(from, JPH::Vec3(0.0f, -under, 0.0f)), floor, broad, object)) {
            return false;
        }
        // (Between steps, nothing moving bodies: no lock needed to look.)
        const JPH::RefConst<JPH::Shape> shape = system.GetBodyInterfaceNoLock().GetShape(floor.mBodyID);
        return shape == nullptr || shape->GetSubType() != JPH::EShapeSubType::HeightField;
    }

    // Before a step: each dynamic body awake in water buoyed up, slowed
    // and carried along (Jolt's buoyancy: the water it displaces under a
    // flat surface at the level over its centre).
    std::vector<WaterEntry> entries; // since the last step() call began (WaterEntry: splashes)
    std::vector<InWater> in_water;   // and InWater: what is wet
    u64 floated = 0; // float_bodies' calls: the fixed steps
    // The step each awake moving body was last seen dry (above the water:
    // none of its own shape under it; by its id's index, its sequence number
    // with it), and the step it last went in: wet now and dry the step
    // before, it went in. A body asleep is not seen, so one woken wet, or
    // made under water, was not dry the step before: no splash; nor one in
    // a room under the water (not dry: under it). One that went in does not
    // again within k_splash_again steps (landing in a rough sea it touches
    // and leaves the falling surface a few times over: one splash). (Grown
    // by doubling up to the most bodies; 12 bytes a body.)
    struct Dry {
        u32 sequence = 0;
        u32 step = 0;
        u32 splashed = 0; // the step it last went in, plus 1 (0: never)
    };
    std::vector<Dry> dry;
    static constexpr u32 k_splash_again = 30; // half a second
    Dry& dry_of(JPH::BodyID id) {
        const u32 index = id.GetIndex();
        if (index >= dry.size()) {
            const usize most = std::max<usize>(settings.max_bodies, 64);
            dry.resize(std::max<usize>(index + 1, std::min<usize>(std::max<usize>(dry.size() * 2, 64), most)));
        }
        Dry& d = dry[index];
        if (d.sequence != id.GetSequenceNumber()) d = {id.GetSequenceNumber(), 0, 0}; // (another body there now)
        return d;
    }
    void seen_dry(JPH::BodyID id) { dry_of(id).step = static_cast<u32>(floated); }
    bool dry_before(JPH::BodyID id) const {
        const u32 index = id.GetIndex();
        return index < dry.size() && dry[index].sequence == id.GetSequenceNumber() &&
               dry[index].step == static_cast<u32>(floated - 1);
    }

    // How fast the surface at (x, z) fell over the last `dt` seconds (m/s;
    // rising: less than 0): a sea's swell; lakes and rivers stand.
    float surface_fall(const world::WaterHere& here, double x, double z, double dt) const {
        if (here.water == nullptr || here.water->kind != world::WaterKind::sea) return 0.0f;
        const double scale = world::swell_scale(*here.water);
        if (!(dt > 0.0)) return 0.0f;
        double fall = scale > 0.0 ? scale * (world::swell_height(swell, x, z, swell_seconds - dt) - world::swell_height(swell, x, z, swell_seconds)) / dt : 0.0;
        for (const Giant& g : giants) { // (it runs on as it is: where it was a moment ago is ahead of here now)
            if (here.water != &water[g.water]) continue;
            const double on = static_cast<double>(g.now.speed) * dt, dx = static_cast<double>(g.now.dir_x), dz = static_cast<double>(g.now.dir_z);
            fall += (world::giant_wave_at(g.now, x + dx * on, z + dz * on).height - world::giant_wave_at(g.now, x, z).height) / dt;
        }
        return std::isfinite(fall) ? static_cast<float>(fall) : 0.0f;
    }

    void float_bodies(float dt) {
        ++floated;
        move_giants();
        wake_before_giants();
        if (water_parts.empty() && !moving_water.on) return; // (no water: nothing seen dry; water set, the first step makes none)
        if (moving_water.on) {
            moving_water.since += static_cast<double>(dt);
            if (moving_water.since >= k_moving_wake_every) wake_stirred();
        }
        JPH::BodyIDVector active;
        system.GetActiveBodies(JPH::EBodyType::RigidBody, active);
        const JPH::Vec3 gravity = system.GetGravity();
        for (const JPH::BodyID id : active) {
            // A first look without the lock (only this thread moves bodies
            // between steps): most bodies are in no water.
            std::optional<world::WaterHere> here;
            bool roofed_over = false; // (in a room under the water: not dry)
            const PhysicsWorld::BodyRipple* ripple = nullptr;
            if (!ripples.empty()) {
                const BodyId own = to_id(id);
                const auto at = std::lower_bound(ripples.begin(), ripples.end(), own,
                                                 [](const PhysicsWorld::BodyRipple& r, BodyId body) { return r.body < body; });
                if (at != ripples.end() && at->body == own) ripple = &*at;
            }
            {
                const JPH::BodyLockRead look(system.GetBodyLockInterfaceNoLock(), id);
                if (!look.Succeeded() || !look.GetBody().IsDynamic()) continue;
                const JPH::Body& b = look.GetBody();
                const JPH::RVec3 centre = b.GetCenterOfMassPosition();
                const JPH::AABox& box = b.GetWorldSpaceBounds();
                here = water_over(static_cast<double>(centre.GetX()), static_cast<double>(centre.GetZ()),
                                  // (A small wave standing over the still level still holds it: a thin plank lies
                                  // less deep than one lifts it, and fell off every crest.)
                                  static_cast<double>(box.mMin.GetY()) - (ripple != nullptr ? std::max(static_cast<double>(ripple->height), 0.0) : 0.0));
                // All under: a roof between it and the surface keeps the water out.
                if (here && static_cast<double>(box.mMax.GetY()) < static_cast<double>(here->level) &&
                    roofed(JPH::RVec3(centre.GetX(), static_cast<JPH::Real>(box.mMax.GetY()) + 0.01f, centre.GetZ()),
                           static_cast<double>(here->level), box.mMax.GetY() - box.mMin.GetY() + 0.02f)) {
                    here.reset();
                    roofed_over = true;
                }
            }
            if (!here) {
                if (!roofed_over) seen_dry(id);
                continue;
            }
            if (ripple != nullptr) {
                here->level += ripple->height;
                here->slope_x += ripple->slope_x;
                here->slope_z += ripple->slope_z;
            }
            const JPH::BodyLockWrite lock(system.GetBodyLockInterface(), id);
            if (!lock.Succeeded()) continue;
            JPH::Body& b = lock.GetBody();
            const JPH::RVec3 centre = b.GetCenterOfMassPosition();
            const JPH::RVec3 surface(centre.GetX(), static_cast<JPH::Real>(here->level), centre.GetZ());
            // (Leaning with the swell: a body on it tilts with it.)
            const JPH::Vec3 up = JPH::Vec3(-here->slope_x, 1.0f, -here->slope_z).Normalized();
            float volume = 0.0f, submerged = 0.0f;
            JPH::Vec3 buoyed_at;
            b.GetSubmergedVolume(surface, up, volume, submerged, buoyed_at);
            const float inverse_mass = b.GetMotionProperties()->GetInverseMass(); // (with what its tethers add)
            if (!(volume > 0.0f) || !(submerged > 0.0f) || !(inverse_mass > 0.0f)) {
                seen_dry(id);
                continue;
            }
            in_water.push_back({to_id(id), 0, static_cast<double>(here->level)});
            // Just gone in, going down fast enough: a splash. Wet now, seen dry the step before (its
            // own shape, as turned), going down at k_entry_speed or more both by itself and against the
            // surface (riding a falling swell is not going in, nor is the swell rising round it). A
            // body woken wet, pushed down, or made under water was not seen dry: none. One that went
            // in lately is not again.
            if (dry_before(id)) {
                const JPH::Vec3 v = b.GetLinearVelocity();
                const float down = -v.GetY();
                if (down >= PhysicsWorld::k_entry_speed && std::isfinite(down)) {
                    const double cx = static_cast<double>(centre.GetX()), cz = static_cast<double>(centre.GetZ());
                    const float against = down - surface_fall(*here, cx, cz, static_cast<double>(dt));
                    Dry& d = dry_of(id);
                    const bool lately = d.splashed != 0 && static_cast<u32>(floated) + 1 - d.splashed <= k_splash_again;
                    if (against >= PhysicsWorld::k_entry_speed && !lately) {
                        d.splashed = static_cast<u32>(floated) + 1;
                        const JPH::AABox& box = b.GetWorldSpaceBounds();
                        WaterEntry& e = entries.emplace_back();
                        e.body = to_id(id);
                        // (Where it broke the surface: the middle of what is under so far, a log
                        // end first at its end.)
                        // (buoyed_at: from the centre of mass.)
                        e.point = {cx + (std::isfinite(buoyed_at.GetX()) ? static_cast<double>(buoyed_at.GetX()) : 0.0),
                                   static_cast<double>(here->level),
                                   cz + (std::isfinite(buoyed_at.GetZ()) ? static_cast<double>(buoyed_at.GetZ()) : 0.0)};
                        e.speed = against;
                        e.across = std::hypot(v.GetX(), v.GetZ());
                        e.mass = own_mass(b);
                        const float bx = box.mMax.GetX() - box.mMin.GetX(), bz = box.mMax.GetZ() - box.mMin.GetZ();
                        e.size = std::max(bx, bz);
                        // (A log lying askew fills little of its box: no wider than its own two longest sides.)
                        const JPH::Vec3 own = b.GetShape()->GetLocalBounds().GetSize();
                        const float least = std::min({own.GetX(), own.GetY(), own.GetZ()});
                        const float sides = least > 0.0f ? own.GetX() * own.GetY() * own.GetZ() / least : 0.0f;
                        e.round = std::sqrt(std::max(std::min(bx * bz, sides), 0.0f));
                    }
                }
            }
            // Jolt's factor: 1 is a body as dense as the water.
            const float buoyancy = k_water_density * volume * inverse_mass;
            const float floats = k_water_density * volume / own_mass(b); // how light it is for its size
            // Riding the swell: kept awake (its turns, where it stops a
            // moment at the top and the bottom, would otherwise let it sleep).
            // (Only what floats: a body sunk to the bed sleeps.)
            if ((here->slope_x != 0.0f || here->slope_z != 0.0f) && (submerged < volume * 0.999f || floats > 1.0f)) {
                b.ResetSleepTimer();
            }
            const JPH::Vec3 flow(here->flow_x, 0.0f, here->flow_z);
            // Bobbing settles (the waves a moving body makes carry its
            // motion off, which quadratic drag alone leaves for a long
            // time): its speed against the water lost by a share, by how
            // much is under and how light it is for its size (a sunk rock
            // is not swept along a river bed). Before the buoyancy, so what
            // holds it up against gravity is not taken off with it.
            const float under = std::min(2.0f * submerged / volume, 1.0f);
            const float keep = std::max(0.0f, 1.0f - k_water_damping * under * std::min(floats, 1.0f) * dt);
            // Towards the flow only what floats (or nearly): a sunk body is
            // left to the drag (a rock rolls only in a fast river).
            const JPH::Vec3 along = flow * std::clamp((floats - 0.9f) / 0.1f, 0.0f, 1.0f);
            b.SetLinearVelocityClamped(along + (b.GetLinearVelocity() - along) * keep);
            b.SetAngularVelocityClamped(b.GetAngularVelocity() * keep);
            b.ApplyBuoyancyImpulse(volume, submerged, buoyed_at, buoyancy, k_water_drag, k_water_turn_drag, flow,
                                   gravity, dt);
        }
    }

    // The tide gone from `was` to `now`: only what its surface has passed (sunk well under it they sleep on), and of
    // the rivers only as far up as it is felt.
    void wake_tide(double was, double now) {
        constexpr float far = static_cast<float>(2.0 * k_world_reach);
        const double reach = 1.0 + swell_reach();
        for (const WaterPart& part : water_parts) {
            const double sea = tidal[part.water];
            if (!std::isfinite(sea)) continue;
            const world::Water& w = water[part.water];
            double low = sea + std::min(was, now), high = sea + std::max(was, now);
            if (w.kind == world::WaterKind::river && part.segment + 1 < w.path.size()) {
                const double a = static_cast<double>(w.path[part.segment].level), b = static_cast<double>(w.path[part.segment + 1].level);
                const double least = std::min(a, b), most = std::max(a, b);
                const double was_low = world::tidal_level(least, sea, was), now_low = world::tidal_level(least, sea, now);
                if (std::fabs(was_low - now_low) < 0.005) continue;
                low = std::min(was_low, now_low);
                high = std::max(world::tidal_level(most, sea, was), world::tidal_level(most, sea, now));
            }
            const float bottom = static_cast<float>(low - reach), top = static_cast<float>(high + reach);
            wake_in(part.everywhere ? JPH::AABox(JPH::Vec3(-far, bottom, -far), JPH::Vec3(far, top, far))
                                    : JPH::AABox(JPH::Vec3(static_cast<float>(part.x0), bottom, static_cast<float>(part.z0)),
                                                 JPH::Vec3(static_cast<float>(part.x1), top, static_cast<float>(part.z1))));
        }
    }

    // Wakes the sleeping moving bodies the water reaches (each part's
    // ground, from the deep up to its top: the sea's everywhere under it),
    // so they float, or fall where it went.
    void wake_in_water(usize only = ~usize{0}) {
        for (const WaterPart& part : water_parts) {
            if (only != ~usize{0} && part.water != only) continue;
            // (Past the world's reach each way: the sea is under every body there is.)
            constexpr float far = static_cast<float>(2.0 * k_world_reach);
            const bool sea = water[part.water].kind == world::WaterKind::sea;
            const float top = std::isfinite(part.top) ? part.top + (sea ? static_cast<float>(swell_reach()) : 0.0f) + static_cast<float>(tide_rise()) : far;
            const JPH::AABox box = part.everywhere
                                       ? JPH::AABox(JPH::Vec3(-far, -far, -far), JPH::Vec3(far, top, far))
                                       : JPH::AABox(JPH::Vec3(static_cast<float>(part.x0), -far, static_cast<float>(part.z0)),
                                                    JPH::Vec3(static_cast<float>(part.x1), top, static_cast<float>(part.z1)));
            wake_in(box);
        }
    }

    JPH::BodyInterface& bodies_interface() { return system.GetBodyInterface(); }
    const JPH::BodyInterface& bodies_interface() const { return system.GetBodyInterface(); }

    JPH::Body* create(const BodyDesc& d, const JPH::RefConst<JPH::Shape>& shape,
                      const JPH::CollisionGroup* group = nullptr) {
        if (shape == nullptr || !valid_desc(d)) return nullptr;
        if (d.motion != Motion::fixed && shape->MustBeStatic()) return nullptr; // (a height field, triangles)
        const bool moving = d.motion != Motion::fixed;
        any_kinematic = any_kinematic || d.motion == Motion::kinematic;
        const JPH::EMotionType motion = d.motion == Motion::fixed       ? JPH::EMotionType::Static
                                        : d.motion == Motion::kinematic ? JPH::EMotionType::Kinematic
                                                                        : JPH::EMotionType::Dynamic;
        JPH::BodyCreationSettings s(shape, to_jolt(d.position), to_jolt(d.rotation), motion,
                                    moving ? layers::moving : layers::fixed);
        s.mFriction = std::max(d.friction, 0.0f);
        s.mRestitution = std::clamp(d.restitution, 0.0f, 1.0f);
        s.mAngularDamping = std::isfinite(d.angular_damping) ? std::clamp(d.angular_damping, 0.0f, 1.0f) : 0.05f;
        // Never faster than a body may go (a piece knocked off a chunk already spinning as it falls takes
        // the chunk's spin and the blow's: over the most, Jolt asserts, and steps it down anyway). (A
        // number that is none was refused above; one too large to square is brought down first.)
        const auto within = [](const Vec3& v, float most) {
            const float large = std::max(std::fabs(v.x), std::max(std::fabs(v.y), std::fabs(v.z)));
            if (!(large > most * 0.5f) || !std::isfinite(large)) return std::isfinite(large) ? v : Vec3{};
            const Vec3 unit = v * (1.0f / large);
            const float l = length(unit) * large;
            // (As fast as it may by this sum is over it by Jolt's own, one time in many: what flew apart at full spin.)
            return l > 0.999f * most ? unit * (0.999f * most / length(unit)) : v;
        };
        s.mLinearVelocity = to_jolt(within(d.linear_velocity, s.mMaxLinearVelocity));
        s.mAngularVelocity = to_jolt(within(d.angular_velocity, s.mMaxAngularVelocity));
        s.mUserData = d.user;
        s.mUseManifoldReduction = !d.report_parts; // merged manifolds keep one part's id
        // What rolls must not catch on the seams between the ground's triangles (a ball hopped half its height on
        // level ground, and lost a third of its speed). Not for all: rubble with edges of its own keeps
        // rocking on them then (up to 8 of 1,000 bits still awake after 15 s; else 2), and a ragdoll's bones
        // wedged in a gully hang still at speed (10 steps; else 1).
        s.mEnhancedInternalEdgeRemoval = d.motion == Motion::dynamic && group == nullptr && rolls(*shape);
        if (group != nullptr) {
            s.mCollisionGroup = *group;
        }
        // Swept when fast: a ragdoll's bone (no doll is left threaded through a wall), and one whose middle
        // is in the air, up to so many parts (more against as many take tens of milliseconds). For all
        // others see stop_gone_through.
        constexpr usize k_most_swept = 64;
        if (d.motion == Motion::dynamic && (group != nullptr || (d.parts.size() <= k_most_swept && !middle_inside(*shape)))) {
            s.mMotionQuality = JPH::EMotionQuality::LinearCast;
        }
        if (d.motion == Motion::dynamic) {
            JPH::MassProperties sheet;
            const bool hollow = d.mass <= 0.0f && weighs_nothing(*shape, sheet);
            if (d.mass > 0.0f) {
                s.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                s.mMassPropertiesOverride.mMass = d.mass;
            } else if (hollow) {
                s.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
                s.mMassPropertiesOverride = sheet;
            }
            const Vec3 more = d.extra_inertia;
            if (std::isfinite(more.x) && std::isfinite(more.y) && std::isfinite(more.z) &&
                (more.x > 0.0f || more.y > 0.0f || more.z > 0.0f)) {
                JPH::MassProperties given = hollow ? sheet : shape->GetMassProperties();
                if (d.mass > 0.0f) given.ScaleToMass(d.mass);
                given.mInertia(0, 0) += std::max(more.x, 0.0f);
                given.mInertia(1, 1) += std::max(more.y, 0.0f);
                given.mInertia(2, 2) += std::max(more.z, 0.0f);
                s.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
                s.mMassPropertiesOverride = given;
            }
        }
        if (d.motion == Motion::kinematic) {
            // A giantess's foot pushes sleeping buildings awake.
            s.mCollideKinematicVsNonDynamic = false;
        }
        JPH::Body* made = bodies_interface().CreateBody(s);
        if (made != nullptr) room_for(made->GetID());
        if (made != nullptr && d.motion != Motion::dynamic) note_lowest(*made);
        return made;
    }

    // The lowest there ever was to come down on: what is far under it has fallen out of the world.
    double lowest_ground = std::numeric_limits<double>::infinity();
    std::vector<JPH::BodyID> lying; // those let lie, by their index
    bool lower = false;             // it went down since they were looked at
    u32 fall_look = 0;              // steps since the falling were looked at
    u64 fallen = 0;
    void note_lowest(double y) {
        if (!std::isfinite(y) || y >= lowest_ground) return;
        lowest_ground = y;
        lower = true;
        hits.fallen_under = static_cast<float>(y - k_fall_under);
    }
    void note_lowest(const JPH::Body& body) {
        note_lowest(static_cast<double>(body.GetWorldSpaceBounds().mMin.GetY()));
    }
    void note_ground(JPH::BodyID b) { // (one moved)
        const JPH::BodyLockRead lock(system.GetBodyLockInterfaceNoLock(), b);
        if (lock.Succeeded() && !lock.GetBody().IsDynamic()) note_lowest(lock.GetBody());
    }
    std::optional<double> fall_floor() const {
        if (lowest_ground == std::numeric_limits<double>::infinity()) return std::nullopt;
        return lowest_ground - k_fall_under;
    }
    // Those awake that fell out of the world: asleep where they are.
    void let_lie(const JPH::BodyIDVector& active) {
        const std::optional<double> floor = fall_floor();
        if (!floor) return;
        JPH::BodyInterface& bi = bodies_interface();
        if (lower) {
            // (There is more under them than there was: those over the floor now fall on.)
            lower = false;
            for (JPH::BodyID& b : lying) {
                if (b.IsInvalid()) continue;
                const bool there = bi.IsAdded(b);
                if (there && static_cast<double>(bi.GetPosition(b).GetY()) < *floor) continue;
                if (there) {
                    bi.ActivateBody(b);
                    --fallen;
                }
                b = JPH::BodyID();
            }
        }
        for (const JPH::BodyID b : active) {
            if (is_character_body(b) || bi.GetMotionType(b) != JPH::EMotionType::Dynamic) continue;
            if (static_cast<double>(bi.GetPosition(b).GetY()) >= *floor || bi.GetLinearVelocity(b).GetY() > 0.0f) continue;
            if (!bi.IsActive(b)) continue; // (fell asleep with one before it)
            bi.SetLinearAndAngularVelocity(b, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            bi.DeactivateBody(b);
            if (lying[b.GetIndex()] == b) continue; // (moved where it lay, and let lie again)
            lying[b.GetIndex()] = b;
            ++fallen;
        }
    }

    // Wakes the sleeping moving bodies in or touching a box (what rested on
    // a fixed body that goes or moves).
    void wake_in(const JPH::AABox& box) {
        JPH::AABox grown = box;
        grown.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        bodies_interface().ActivateBodiesInAABox(grown, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::moving)),
                                                 JPH::SpecifiedObjectLayerFilter(layers::moving));
    }
    // Around a fixed or dynamic body (a crate under another one); a
    // kinematic one pushes what it meets itself.
    void wake_around(JPH::BodyID b) {
        if (bodies_interface().GetMotionType(b) == JPH::EMotionType::Kinematic) return;
        const JPH::BodyLockRead lock(system.GetBodyLockInterfaceNoLock(), b);
        if (lock.Succeeded()) wake_in(lock.GetBody().GetWorldSpaceBounds());
    }

    // A character's Jolt half, at `position` moving at `velocity`; null
    // when its shapes could not be made.
    JPH::Ref<JPH::CharacterVirtual> make_character(const CharacterDesc& d, const DVec3& position, const Vec3& velocity) {
        JPH::RefConst<JPH::Shape> shape = standing_capsule(d.height, d.radius);
        // The body others meet: a little narrower than the character (it
        // keeps that far from things, so it never holds the character back
        // against a wall), and reaching past the top of its padded shape, so
        // something resting on its head rests clear of it: a crate on the
        // head inside the shape would pin it, the floor below and the crate
        // above leaving no way to move.
        JPH::RefConst<JPH::Shape> inner = standing_capsule(d.height + 0.03f, d.radius - 0.02f);
        if (shape == nullptr || inner == nullptr) return nullptr;
        JPH::Ref<JPH::CharacterVirtualSettings> s = new JPH::CharacterVirtualSettings();
        s->mShape = shape;
        s->mMaxSlopeAngle = JPH::DegreesToRadians(d.max_slope_degrees);
        s->mMass = d.mass;
        s->mMaxStrength = d.strength;
        // What touches the lower half-sphere holds it up; the rest only stops it.
        s->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -d.radius);
        s->mEnhancedInternalEdgeRemoval = true; // no snagging on a height field's triangle edges
        s->mInnerBodyShape = inner;
        s->mInnerBodyLayer = layers::moving;
        JPH::Ref<JPH::CharacterVirtual> c =
            new JPH::CharacterVirtual(s, to_jolt(position), JPH::Quat::sIdentity(), d.user, &system);
        c->SetLinearVelocity(to_jolt(velocity));
        return c;
    }

    // A ray for a character's own looks (a wall, a ledge): what it meets
    // first but the character's own body (and other characters').
    // (Plain types, not Jolt's SIMD ones: no alignment padding.)
    struct Hit {
        float distance = 0.0f;
        DVec3 point{};
        Vec3 normal{};
        JPH::BodyID body;
        bool dynamic = false; // pushed about: nothing to hold on to
    };
    std::optional<Hit> look(const JPH::RVec3& from, const JPH::Vec3& along, float length) const {
        const JPH::RRayCast ray(from, along * length);
        JPH::RayCastResult result;
        struct NotCharacters final : JPH::BodyFilter {
            const Impl* impl = nullptr;
            bool ShouldCollideLocked(const JPH::Body& body) const override { return !impl->is_character_body(body.GetID()); }
        } filter;
        filter.impl = this;
        if (!system.GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, filter)) return std::nullopt;
        Hit hit;
        hit.distance = result.mFraction * length;
        const JPH::RVec3 point = ray.GetPointOnRay(result.mFraction);
        hit.point = from_jolt_r(point);
        hit.body = result.mBodyID;
        const JPH::BodyLockRead lock(system.GetBodyLockInterface(), result.mBodyID);
        if (!lock.Succeeded()) return std::nullopt;
        hit.normal = from_jolt(lock.GetBody().GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point));
        hit.dynamic = lock.GetBody().IsDynamic();
        return hit;
    }

    // How fast the surface of `body` at `point` moves (a giant's leg climbed).
    JPH::Vec3 surface_velocity(JPH::BodyID body, const JPH::RVec3& point) const {
        const JPH::BodyLockRead lock(system.GetBodyLockInterface(), body);
        return lock.Succeeded() ? lock.GetBody().GetPointVelocity(point) : JPH::Vec3::sZero();
    }

    // Where a mantle has the feet: up by `rise`, over by `over` (0 to 1).
    static DVec3 mantle_point(const Character& c, double rise, double over) {
        return {c.mantle_from.x + (c.mantle_to.x - c.mantle_from.x) * over,
                c.mantle_from.y + (c.mantle_to.y - c.mantle_from.y) * rise,
                c.mantle_from.z + (c.mantle_to.z - c.mantle_from.z) * over};
    }

    // Room for the character standing at `feet` (its shape a little smaller:
    // touching is room). Characters' bodies are left out.
    bool clear_at(Character& c, const JPH::RVec3& feet) const {
        if (c.room == nullptr) c.room = standing_capsule(c.desc.height - 0.06f, c.desc.radius - 0.03f);
        const JPH::RefConst<JPH::Shape>& shape = c.room;
        if (shape == nullptr) return false;
        const JPH::RVec3 at = feet + JPH::Vec3(0.0f, 0.03f, 0.0f);
        JPH::CollideShapeSettings collide;
        collide.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
        struct NotCharacters final : JPH::BodyFilter {
            const Impl* impl = nullptr;
            bool ShouldCollideLocked(const JPH::Body& body) const override { return !impl->is_character_body(body.GetID()); }
        } filter;
        filter.impl = this;
        system.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(),
                                                  JPH::RMat44::sTranslation(at) * JPH::Mat44::sTranslation(shape->GetCenterOfMass()),
                                                  collide, at, hit, {}, {}, filter);
        return !hit.HadHit();
    }

    // Pulling itself up from `feet` onto `ledge` (not a dynamic body) at `to`.
    void start_mantle(Character& c, const JPH::RVec3& feet, const JPH::RVec3& to, const Hit& ledge) {
        c.mantling = true;
        c.mantle_t = 0.0f;
        c.mantle_from = from_jolt_r(feet);
        c.mantle_to = from_jolt_r(to);
        c.mantle_on = JPH::BodyID();
        const JPH::BodyLockRead lock(system.GetBodyLockInterface(), ledge.body);
        if (lock.Succeeded() && !lock.GetBody().IsStatic()) { // a moving ledge: in its frame
            const JPH::RMat44 into = lock.GetBody().GetWorldTransform().Inversed();
            c.mantle_on = ledge.body;
            c.mantle_from = from_jolt_r(into * feet);
            c.mantle_to = from_jolt_r(into * to);
        }
    }

    // Swimming into a bank or an edge whose top is out of reach of
    // walking up (over k_swim_out_least above its feet, up to
    // k_swim_out_over over the surface: a jetty, a shelf): pulls itself up
    // onto it, as onto a ledge climbed. Higher banks are climbed (climb
    // input) or not left by.
    bool swim_out(Character& c, const world::WaterHere& wet, JPH::Vec3Arg want) {
        if (want.LengthSq() < 0.25f) return false;
        const JPH::CharacterVirtual& cv = *c.body;
        const JPH::Vec3 up = JPH::Vec3::sAxisY();
        const JPH::Vec3 dir = want.Normalized();
        const JPH::RVec3 feet = cv.GetPosition();
        // Only at the surface (not diving under a jetty), onto an edge
        // shallow enough to stand on (not more of the bed), out of reach of
        // walking up.
        const double surface = static_cast<double>(wet.level);
        if (static_cast<double>(feet.GetY()) < surface - static_cast<double>(swim_depth(c.desc)) - 0.2) return false;
        const double highest = surface + k_swim_out_over;
        const double lowest = std::max({static_cast<double>(feet.GetY()) + std::max(k_swim_out_least, c.desc.step_height),
                                        surface - static_cast<double>(swim_depth(c.desc) - k_swim_leave)});
        if (!(highest > lowest)) return false;
        const JPH::RVec3 above(feet.GetX(), static_cast<JPH::Real>(highest + 0.05), feet.GetZ());
        // Room over the ledge's edge first (no reaching through a wall).
        const float ahead = c.desc.radius + 0.3f;
        if (look(above, dir, ahead)) return false;
        const std::optional<Hit> ledge = look(above + dir * ahead, -up, static_cast<float>(highest + 0.05 - lowest));
        const float steep = std::cos(JPH::DegreesToRadians(c.desc.max_slope_degrees));
        if (!ledge || ledge->dynamic || ledge->normal.y < steep) return false;
        const JPH::RVec3 to = to_jolt(ledge->point) + up * 0.02f;
        const JPH::RVec3 risen(feet.GetX(), to.GetY(), feet.GetZ());
        if (!clear_at(c, (feet + risen) * 0.5) || !clear_at(c, risen) || !clear_at(c, (risen + to) * 0.5) ||
            !clear_at(c, to)) {
            return false;
        }
        start_mantle(c, feet, to, *ledge);
        return true;
    }

    // One fixed step on a wall, or onto its ledge. False: not climbing (any
    // more): the step goes on as walking or falling.
    bool climb_step(Character& c, float dt) {
        JPH::CharacterVirtual& cv = *c.body;
        const JPH::Vec3 up = JPH::Vec3::sAxisY();
        const float h = c.desc.height;
        const float r = c.desc.radius;
        const float steep = std::cos(JPH::DegreesToRadians(c.desc.max_slope_degrees));
        c.climb_wait = std::max(0.0f, c.climb_wait - dt);
        c.out_from_under = std::max(0.0f, c.out_from_under - dt);
        if (c.mantling) {
            // Up first, then over the edge (a jump pressed meanwhile lasts its fifth of a second).
            c.jump_wait = std::max(0.0f, c.jump_wait - dt);
            c.mantle_t = std::min(1.0f, c.mantle_t + dt / 0.45f);
            const double t = c.mantle_t;
            const double rise = std::min(1.0, t / 0.6);
            const double over = std::clamp((t - 0.6) / 0.4, 0.0, 1.0);
            DVec3 at = mantle_point(c, rise, over);
            const JPH::RVec3 from = cv.GetPosition();
            if (!c.mantle_on.IsInvalid()) {
                // On a moving ledge: where its frame has the point now.
                const JPH::BodyLockRead lock(system.GetBodyLockInterface(), c.mantle_on);
                if (lock.Succeeded()) {
                    at = from_jolt_r(lock.GetBody().GetWorldTransform() * to_jolt(at));
                } else { // the ledge went: falls from where it is
                    c.mantling = false;
                    c.climbing = false;
                    c.mantle_on = JPH::BodyID();
                }
            }
            if (!c.mantling) {
                refresh(cv);
                return false;
            }
            cv.SetPosition(to_jolt(at));
            c.velocity = from_jolt(JPH::Vec3(cv.GetPosition() - from) / dt);
            cv.SetLinearVelocity(JPH::Vec3::sZero());
            c.vertical = 0.0f;
            if (c.mantle_t >= 1.0f) {
                c.mantling = false;
                c.climbing = false;
                c.mantle_on = JPH::BodyID();
                c.velocity = {};
                refresh(cv);
            }
            return true;
        }
        const JPH::Vec3 want(c.input.velocity.x, 0.0f, c.input.velocity.z);
        const JPH::RVec3 feet = cv.GetPosition();
        const JPH::RVec3 chest = feet + up * (0.5f * h);
        if (!c.climbing) {
            // Taking hold: walking into something too steep to walk on.
            // (A jump asked for is a jump, not a push off a wall just met.)
            if (!c.input.climb || c.climb_wait > 0.0f || c.jump_wait > 0.0f || want.LengthSq() < 0.25f) return false;
            const JPH::Vec3 dir = want.Normalized();
            // A ledge too high to step onto and low enough to reach over (a giant's toes, a wall to
            // the waist), its top ground it can stand on, even sloping back (her instep): pulled up
            // onto it at once, as onto a wall's top climbed (its face may be too low for the chest
            // to hold, and its top a slope it can walk, which is no wall).
            // The face rises from the ground it stands on (not a stair a step or two up), and the top
            // found over it is the same thing's (not a table's top past its leg).
            const std::optional<Hit> face = look(feet + up * (c.desc.step_height + 0.02f), dir, r + 0.35f);
            std::optional<Hit> before;
            if (face) before = look(feet + up * c.desc.step_height + dir * std::max(face->distance - 0.05f, 0.0f), -up, c.desc.step_height + 0.1f);
            if (face && !face->dynamic && std::fabs(face->normal.y) < steep &&
                !(before && before->point.y > feet.GetY() + 0.1)) {
                const float past = face->distance + r + 0.05f;
                const std::optional<Hit> ledge = look(feet + up * (h + 0.1f) + dir * past, -up, h + 0.1f - c.desc.step_height);
                if (ledge && ledge->body == face->body && ledge->normal.y >= steep &&
                    ledge->point.y > feet.GetY() + c.desc.step_height && ledge->point.y < feet.GetY() + h + 0.05) {
                    // (Raised as far as its round foot stands off a slope there.)
                    const float lift = r / std::max(ledge->normal.y, steep) - r;
                    const JPH::RVec3 to = to_jolt(ledge->point) + up * (lift + 0.02f);
                    const JPH::RVec3 risen(feet.GetX(), to.GetY(), feet.GetZ());
                    if (clear_at(c, (feet + risen) * 0.5) && clear_at(c, risen) && clear_at(c, (risen + to) * 0.5) &&
                        clear_at(c, to)) {
                        c.climbing = true;
                        c.wall = face->body;
                        c.wall_normal = from_jolt(-dir);
                        start_mantle(c, feet, to, *ledge);
                        return climb_step(c, dt);
                    }
                }
            }
            // (Or its head, where what it walks into leans out over it and stops it there first:
            // the underside of a giant's limb. It holds on by its chest all the same, below, which
            // reaches a quarter metre further: an overhang whose face at chest height is further
            // back than that is taken and let go at once, as before.)
            std::optional<Hit> wall = look(chest, dir, r + 0.35f);
            if (!wall) wall = look(feet + up * std::max(h - r, 0.5f * h), dir, r + 0.35f);
            // (Or an underside sloping down toward it over its head, that it has walked in under: a
            // giant's heel lifted off the ground. It climbs out along that and up the heel's back.)
            bool under_it = false;
            if (!wall) {
                const JPH::Vec3 slant = (dir + up).Normalized();
                std::optional<Hit> over = look(feet + up * std::max(h - r, 0.5f * h), slant, r + 0.6f);
                const JPH::Vec3 level = over ? JPH::Vec3(over->normal.x, 0.0f, over->normal.z) : JPH::Vec3::sZero();
                if (over && !over->dynamic && over->normal.y < -0.2f && level.Length() > 0.1f && level.Normalized().Dot(dir) < -0.3f) {
                    wall = over;
                    under_it = true;
                }
            }
            if (!wall || wall->dynamic) return false; // (a crate walked into is pushed)
            JPH::Vec3 flat(wall->normal.x, 0.0f, wall->normal.z);
            if ((std::fabs(wall->normal.y) >= steep && !under_it) || flat.LengthSq() < 1e-4f) return false;
            flat = flat.Normalized();
            if (flat.Dot(dir) > -0.5f) return false; // along it, not into it
            c.climbing = true;
            c.wall = wall->body;
            c.wall_normal = from_jolt(flat);
        }
        const JPH::Vec3 n = to_jolt(c.wall_normal);
        if (!c.input.climb) {
            c.climbing = false;
            return false;
        }
        // Pushed off: away and up, falling from there.
        if (c.jump_wait > 0.0f) {
            const JPH::Vec3 push = n * (0.5f * c.jump_speed) + up * (0.7f * c.jump_speed);
            c.climbing = false;
            c.climb_wait = 0.4f;
            c.jump_wait = 0.0f;
            c.velocity = from_jolt(push);
            c.vertical = push.GetY();
            cv.SetLinearVelocity(push);
            return false;
        }
        // (Just out from under an underside, the face it leads to may lie a little further in than the
        // reach it holds by: a lifted heel's back, met past the heel's edge. It reaches for that.)
        const float reach = c.out_from_under > 0.0f ? r + 1.2f : r + 0.6f;
        const std::optional<Hit> wall = look(chest, -n, reach);
        const JPH::Vec3 across = up.Cross(n).Normalized();
        float climb = want.Dot(-n); // into it: up
        float side = want.Dot(across);
        const float speed = std::sqrt(climb * climb + side * side);
        if (speed > c.desc.climb_speed) {
            climb *= c.desc.climb_speed / speed;
            side *= c.desc.climb_speed / speed;
        }
        // The top: the wall goes on at the chest but not over the head:
        // up onto the ledge, if there is ground there with room to stand.
        if (wall && !wall->dynamic && climb > 0.0f && !look(feet + up * (h + 0.05f), -n, r + 0.6f)) {
            const JPH::RVec3 above = feet + up * (h + 0.6f) - n * (r + 0.4f);
            const std::optional<Hit> ledge = look(above, -up, h + 0.6f);
            if (ledge && ledge->normal.y >= steep && ledge->point.y > feet.GetY() + 0.3) {
                const JPH::RVec3 to = to_jolt(ledge->point) + up * (r / std::max(ledge->normal.y, steep) - r + 0.02f);
                // Room on the way: risen beside the wall, halfway over, and there.
                const JPH::RVec3 risen(feet.GetX(), to.GetY(), feet.GetZ());
                if (clear_at(c, risen) && clear_at(c, (risen + to) * 0.5) && clear_at(c, to)) {
                    start_mantle(c, feet, to, *ledge);
                    return climb_step(c, dt);
                }
            }
        }
        // What leans out over it, before its head: a giant's shin leaning out, the underside of her
        // knee or thigh, thicker than what it holds at the chest. The head is kept off it and the
        // climb goes out and up along it, round the overhang, instead of being stopped there with
        // the head pressed in (and its hold lost or stuck).
        const JPH::RVec3 head_at = feet + up * std::max(h - r, 0.5f * h);
        std::optional<Hit> head = look(head_at, -n, reach);
        if (head && (head->dynamic || head->normal.y >= steep)) head.reset();
        std::optional<Hit> roof = look(head_at, up, r + 0.3f);
        if (roof && (roof->dynamic || roof->normal.y > -0.2f)) roof.reset();
        // Or what its head is pressed against from above off to one side, which the ray up the
        // middle misses or meets further up (an underside's edge just over its brow, a step out from
        // a shin to the thigh above): the most downward-facing of its contacts round the top of its
        // head, touching it.
        {
            bool touched = false;
            for (const JPH::CharacterContact& k : cv.GetActiveContacts()) {
                if (!k.mHadCollision || k.mWasDiscarded || k.mIsSensorB || k.mCharacterB != nullptr ||
                    k.mMotionTypeB == JPH::EMotionType::Dynamic || k.mContactNormal.GetY() > -0.2f ||
                    k.mPosition.GetY() < head_at.GetY() || (touched && k.mContactNormal.GetY() >= roof->normal.y)) {
                    continue;
                }
                Hit top;
                top.distance = r; // (touching)
                top.point = from_jolt_r(k.mPosition);
                top.normal = from_jolt(k.mContactNormal);
                top.body = k.mBodyB;
                roof = top;
                touched = true;
            }
        }
        const bool held = wall && !wall->dynamic && std::fabs(wall->normal.y) < steep;
        // (Its head pressed under an underside, it hangs on by that while it works out from under.)
        const bool under = roof && roof->distance < r + 0.3f;
        if (under || (head && !held && head->normal.y < 0.0f)) c.out_from_under = 0.5f; // (and while it hangs by its head round one leaning out)
        // Or what it is pressed against that the rays level from its chest and head pass over: a face
        // leaning back (the top of a giant's breast, her upper chest), met only by its feet: a ray
        // there, else the one of its contacts facing most the way it faces out.
        std::optional<Hit> touch = look(feet + up * (r + 0.05f), -n, r + 0.6f); // (by its feet)
        // (Held on to past where it could stand, to where it lies near flat: on the round of a giant's
        // shoulder or buttock the slope eases from too steep to standing ground, and letting go just
        // short of that left it sliding back down the steep part.)
        if (touch && (touch->dynamic || touch->normal.y < 0.2f || touch->normal.y >= std::max(steep, 0.9f))) touch.reset();
        if (!held && !head && !under && !touch) {
            float best = -0.5f;
            for (const JPH::CharacterContact& k : cv.GetActiveContacts()) {
                const JPH::Vec3 kn = k.mContactNormal;
                if (!k.mHadCollision || k.mWasDiscarded || k.mIsSensorB || k.mCharacterB != nullptr ||
                    k.mMotionTypeB == JPH::EMotionType::Dynamic || kn.GetY() < 0.2f || kn.GetY() >= std::max(steep, 0.9f) ||
                    kn.Dot(n) <= best) {
                    continue;
                }
                best = kn.Dot(n);
                Hit t;
                t.distance = r; // (touching)
                t.point = from_jolt_r(k.mPosition);
                t.normal = from_jolt(kn);
                t.body = k.mBodyB;
                touch = t;
            }
        }
        if (!held && !head && !under && !touch && c.out_from_under > 0.0f && climb > 0.0f) {
            // Just out past the edge of an underside (a balcony's, a thigh's over a shin), with its
            // face over its head: up and in, to the face, not let go under it.
            JPH::Vec3 out = up * climb - n * 0.5f * climb + across * side;
            const float fast = out.Length();
            if (!(fast <= k_max_character_speed)) out = fast > 0.0f ? out * (k_max_character_speed / fast) : JPH::Vec3::sZero();
            cv.SetLinearVelocity(out);
            const JPH::RVec3 from = cv.GetPosition();
            cv.Update(dt, JPH::Vec3::sZero(), system.GetDefaultBroadPhaseLayerFilter(layers::moving),
                      system.GetDefaultLayerFilter(layers::moving), {}, {}, temp);
            c.velocity = from_jolt(JPH::Vec3(cv.GetPosition() - from) / dt);
            c.vertical = 0.0f;
            return true;
        }
        if (!held && !head && !under && !touch) {
            // Nothing to hold: past an edge, onto ground it can walk, or what
            // it held came loose (a wall knocked down).
            c.climbing = false;
            return false;
        }
        // The nearer of what is at its chest and at its head is what it climbs along.
        const Hit& grip = !held && !head ? (touch ? *touch : *roof) : !held || (head && head->distance < wall->distance) ? *head : *wall;
        JPH::Vec3 flat(grip.normal.x, 0.0f, grip.normal.z);
        if (flat.LengthSq() > 1e-4f && (held || head || touch)) c.wall_normal = from_jolt(flat.Normalized());
        c.wall = grip.body;
        // Down on the ground, climbing down: lets go.
        if (climb < 0.0f && cv.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround) {
            c.climbing = false;
            return false;
        }
        // Kept just off the wall, moving with it: square to it, as near as the nearer end of its body is
        // (a face leaning back is touched by its feet, one leaning over by its head; measured level
        // from its chest either seems further than it is, and pressing level into an overhang presses
        // the head up into it).
        const JPH::Vec3 face = to_jolt(grip.normal);
        const JPH::RVec3 on = to_jolt(grip.point);
        const float gap = std::min(JPH::Vec3(feet + up * r - on).Dot(face), JPH::Vec3(feet + up * (h - r) - on).Dot(face)) - r;
        JPH::Vec3 hold = -face * std::clamp((gap - 0.05f) * 10.0f, -1.0f, 3.0f);
        // Up along the surface where it leans (out and up under an overhang, in and up on a steep
        // slope: straight up would press it into the one and lift it off the other).
        JPH::Vec3 rise = up;
        JPH::Vec3 facing = to_jolt(grip.normal);
        if (under) {
            // Its head under an underside: along that, out from under it (kept just off it, not held
            // in to the wall below it).
            // (Taken as facing out from the wall: an edge met where two of a giant's limbs overlap can
            // face back in, and climbing along that goes into her.)
            const JPH::Vec3 below = to_jolt(roof->normal);
            const float level = JPH::Vec3(below.GetX(), 0.0f, below.GetZ()).Length();
            facing = (n * std::max(level, 0.3f) + up * below.GetY()).Normalized();
            hold = -facing * std::clamp((roof->distance - r + 0.02f) * 10.0f, -1.0f, 3.0f); // (pressed on lightly: kept)
        }
        const JPH::Vec3 along = up - facing * up.Dot(facing);
        if (along.LengthSq() > 0.09f) rise = along.Normalized();
        else if (climb > 0.0f) rise = n; // (flat over it: out)
        JPH::Vec3 out = rise * climb + across * side + hold + surface_velocity(grip.body, to_jolt(grip.point));
        const float fast = out.Length();
        if (!(fast <= k_max_character_speed)) out = fast > 0.0f ? out * (k_max_character_speed / fast) : JPH::Vec3::sZero();
        cv.SetLinearVelocity(out);
        const JPH::RVec3 from = cv.GetPosition();
        cv.Update(dt, JPH::Vec3::sZero(), system.GetDefaultBroadPhaseLayerFilter(layers::moving),
                  system.GetDefaultLayerFilter(layers::moving), {}, {}, temp);
        c.velocity = from_jolt(JPH::Vec3(cv.GetPosition() - from) / dt);
        c.vertical = 0.0f;
        return true;
    }

    // After a step: a carried character where its carrier has it now.
    // Its speed is the carrier's there (a body put somewhere at once
    // carries it there at once, not flinging it on when let go).
    void carry(Character& c) {
        JPH::RVec3 to;
        JPH::Vec3 v;
        {
            // (Let go before moving the character: that locks its own body.)
            const JPH::BodyLockRead lock(system.GetBodyLockInterface(), c.carrier);
            if (!lock.Succeeded()) { // the carrier went: let go
                c.carrier = JPH::BodyID();
                return;
            }
            to = lock.GetBody().GetWorldTransform() * to_jolt(c.carry_at);
            v = lock.GetBody().GetPointVelocity(to);
        }
        const float speed = v.Length();
        if (!(speed <= k_max_character_speed)) v = speed > 0.0f ? v * (k_max_character_speed / speed) : JPH::Vec3::sZero();
        c.body->SetPosition(to);
        c.body->SetLinearVelocity(v);
        refresh(*c.body); // what it touches where it is held (held up in the air: not on the ground)
        c.velocity = from_jolt(v);
        c.vertical = v.GetY();
    }

    void refresh(JPH::CharacterVirtual& c, const Character* self = nullptr) { // (self: those it slips through are not touched)
        c.RefreshContacts(system.GetDefaultBroadPhaseLayerFilter(layers::moving),
                          system.GetDefaultLayerFilter(layers::moving), NotItsOwn(*this, c.GetUserData(), self), {}, temp);
    }

    std::vector<ContactHit> bumps;                     // this step's
    std::vector<std::pair<BodyId, u32>> against_now;   // scratch

    // What a character moved with `v` has run into (ContactHit::bump): the fixed bodies it touches
    // now and did not before.
    // `v` what it was told to do, `was` how it really moved the step before (none into what it leans
    // on, however hard: a wall whose body is made anew as it breaks is not run into again).
    void bump(Character& c, JPH::Vec3Arg v, JPH::Vec3Arg was) {
        const JPH::CharacterVirtual& cv = *c.body;
        against_now.clear();
        const float mass = c.desc.mass;
        // (A heavier one's walk is as much of a blow as a person's run.)
        const float least = PhysicsWorld::k_least_bump_speed * std::min(std::cbrt(80.0f / std::max(mass, 1.0f)), 1.0f);
        for (const JPH::CharacterContact& k : cv.GetActiveContacts()) {
            if (!k.mHadCollision || k.mWasDiscarded || k.mIsSensorB || k.mCharacterB != nullptr ||
                k.mMotionTypeB != JPH::EMotionType::Static) {
                continue;
            }
            const std::pair<BodyId, u32> key{to_id(k.mBodyB), k.mSubShapeIDB.GetValue()};
            if (std::find(against_now.begin(), against_now.end(), key) != against_now.end()) continue;
            against_now.push_back(key);
            const float closing = -std::max(v.Dot(k.mContactNormal), was.Dot(k.mContactNormal)); // (the normal faces the character)
            const float from = k.mContactNormal.GetY() > 0.7f ? PhysicsWorld::k_least_bump_landing : least;
            if (!(closing >= from) || bumps.size() >= PhysicsWorld::k_most_bumps ||
                std::find(c.against.begin(), c.against.end(), key) != c.against.end()) {
                continue;
            }
            // (One with limbs of its own strikes with those.)
            if (c.desc.user != 0 && std::any_of(part_of_user.begin(), part_of_user.end(), [&c](const auto& p) { return p.second == c.desc.user; })) continue;
            ContactHit hit;
            hit.a = k_no_body;
            hit.b = key.first;
            {
                const JPH::BodyLockRead lock(system.GetBodyLockInterface(), k.mBodyB);
                if (!lock.Succeeded()) continue;
                hit.part_b = part_of(lock.GetBody(), k.mSubShapeIDB);
            }
            hit.impulse = PhysicsWorld::k_bump_share * mass * closing;
            hit.point = from_jolt_r(k.mPosition);
            hit.normal = from_jolt(k.mContactNormal) * -1.0f;
            hit.striker = true;
            hit.bump = true;
            hit.user = c.desc.user;
            if (std::isfinite(hit.impulse)) bumps.push_back(hit);
        }
        c.against.swap(against_now);
    }

    // One fixed step of a character: its velocity from its input, then
    // moved (sliding along what it meets, up steps, down onto the floor).
    void step_character(Character& c, float dt) {
        const bool calm = c.calm > 0.0f;
        c.calm = std::max(c.calm - dt, 0.0f); // (however it moves this step)
        // The water over its feet: deep enough, it swims (until a little
        // shallower: no flicker at the edge of a shelf).
        const JPH::RVec3 feet = c.body->GetPosition();
        std::optional<world::WaterHere> wet =
            water_parts.empty() ? std::nullopt
                                : water_over(static_cast<double>(feet.GetX()), static_cast<double>(feet.GetZ()),
                                             static_cast<double>(feet.GetY()));
        // Under a roof (a tunnel under the lake): dry. (From the head up: all under.)
        const JPH::RVec3 head = feet + JPH::Vec3(0.0f, c.desc.height + 0.01f, 0.0f);
        if (wet && static_cast<double>(head.GetY()) < static_cast<double>(wet->level) &&
            roofed(head, static_cast<double>(wet->level), c.desc.height + 0.02f)) {
            wet.reset();
        }
        const float deep = swim_depth(c.desc);
        c.surface_fall = wet ? surface_fall(*wet, static_cast<double>(feet.GetX()), static_cast<double>(feet.GetZ()), dt) : 0.0f;
        c.water_depth = wet ? static_cast<float>(static_cast<double>(wet->level) - static_cast<double>(feet.GetY())) : 0.0f;
        c.swimming = wet && c.water_depth > (c.swimming ? deep - k_swim_leave : deep);
        // Climbing down into water deep enough to swim: lets go of the wall.
        if (c.climbing && !c.mantling && c.water_depth > deep &&
            to_jolt(c.input.velocity).Dot(to_jolt(c.wall_normal)) > 0.1f) {
            c.climbing = false;
        }
        if (climb_step(c, dt)) {
            c.along = {};
            c.swimming = false; // (holding on, out of it)
            return;
        }
        if (c.swimming && wet) {
            // (A plain copy: GCC's optimizer cannot tell the optional is set.)
            const world::WaterHere water_here = wet.value_or(world::WaterHere{});
            if (swim_out(c, water_here, to_jolt(c.input.velocity) * JPH::Vec3(1.0f, 0.0f, 1.0f)) && climb_step(c, dt)) {
                c.swimming = false;
                return;
            }
            c.along = {};
            swim_step(c, water_here, dt);
            return;
        }
        JPH::CharacterVirtual& cv = *c.body;
        const JPH::Vec3 up = JPH::Vec3::sAxisY();
        const JPH::Vec3 gravity = system.GetGravity();
        cv.UpdateGroundVelocity(); // what it stands on may have changed speed
        // How it really moved: a wall, a ceiling or a slope stopped what it asked for.
        JPH::Vec3 v = to_jolt(c.velocity);
        const JPH::Vec3 was = v;
        JPH::Vec3 ground = cv.GetGroundVelocity();
        if (const auto under = character_bodies.find(cv.GetGroundBodyID().GetIndexAndSequenceNumber()); under != character_bodies.end()) {
            ground = to_jolt(under->second->along); // (somebody's own body has no speed)
        }
        JPH::Vec3 want = asks(c);
        if (calm) {
            const JPH::Vec3 over_ground(v.GetX() - ground.GetX(), 0.0f, v.GetZ() - ground.GetZ());
            const float most = std::max(c.calm_speed, want.Length());
            const float fast = over_ground.Length();
            if (fast > most) {
                const JPH::Vec3 kept = over_ground * (most / fast);
                v = JPH::Vec3(ground.GetX() + kept.GetX(), v.GetY(), ground.GetZ() + kept.GetZ());
            }
        }
        if (c.water_depth > k_wade_from) { // wading: the deeper, the slower
            const float wading = std::min((c.water_depth - k_wade_from) / std::max(deep - k_wade_from, 0.01f), 1.0f);
            want *= 1.0f - (1.0f - k_wade_slowest) * wading;
        }
        // Not on its way up off the ground (a jump), by the speed it was
        // given: walking up a slope rises without leaving it.
        // (What it stands on may start down all at once, or stop going up, a lift: it goes down with that as down a step.
        // What goes up faster throws it, and so does what is loose: a plank, a crate kicked from under it.)
        const bool sinks = ground.GetY() < c.ground_rise && c.ground_rise < k_throws_up && (c.ground_rise - ground.GetY()) * dt < c.desc.step_height &&
                           system.GetBodyInterface().GetMotionType(cv.GetGroundBodyID()) != JPH::EMotionType::Dynamic;
        const bool towards_ground = c.vertical - (sinks ? c.ground_rise : ground.GetY()) < 0.1f;
        c.ground_rise = ground.GetY();
        JPH::Vec3 out;
        // On ground it can walk, gravity presses it into the ground and no more: none of it along a
        // slope, down which it would creep (a giant's instep) while standing still.
        JPH::Vec3 pull = gravity;
        JPH::Vec3 slope = JPH::Vec3::sZero();
        const float cos_walkable = std::cos(JPH::DegreesToRadians(c.desc.max_slope_degrees));
        if (cv.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround && towards_ground) {
            // (By the surface it stands on, not the contact's normal: on a box's edge that leans
            // towards it, and pressing into it would hold it there; it rolls off as before.)
            const JPH::Vec3 contact = cv.GetGroundNormal();
            const JPH::BodyLockRead lock(system.GetBodyLockInterface(), cv.GetGroundBodyID());
            if (lock.Succeeded()) {
                const JPH::Vec3 surface = lock.GetBody().GetWorldSpaceSurfaceNormal(cv.GetGroundSubShapeID(), cv.GetGroundPosition());
                if (surface.GetY() > 0.0f && surface.Dot(contact) > 0.995f) {
                    pull = surface * gravity.Dot(surface);
                    slope = contact; // (what Jolt tests its support by)
                }
            }
            // Walking: its speed over the ground, carried along with it.
            const JPH::Vec3 ground_flat(ground.GetX(), 0.0f, ground.GetZ());
            const JPH::Vec3 over = JPH::Vec3(v.GetX(), 0.0f, v.GetZ()) - ground_flat;
            const JPH::Vec3 walk = approach(over, want, c.input.acceleration * dt);
            out = ground + walk;
            if (c.jump_wait > 0.0f) {
                out += up * c.jump_speed;
                c.jump_wait = 0.0f;
            } else if (slope.GetY() >= cos_walkable && walk.Dot(slope) < 0.0f) {
                // Up a slope that also leans sideways (her instep): pushed into it, Jolt takes off the
                // part into the slope, and with it some of the way asked, turning it off along the slope
                // (and its speed measured so turns the next ask). Asked a little further into the slope
                // across, so what is left is the way asked over the ground.
                const JPH::Vec3 across(slope.GetX(), 0.0f, slope.GetZ());
                const float more = walk.Dot(slope) / (slope.GetY() * slope.GetY());
                out += across * std::max(more, -1.0f * walk.Length() / std::max(across.Length(), 1e-6f));
            }
        } else {
            // In the air: its own speed up or down, slowed where something
            // stopped it (a ceiling, a slope it slides on), never turned
            // round by how a step up or an edge moved it.
            float vy = c.vertical;
            if (vy > 0.0f) vy = std::min(vy, std::max(v.GetY(), 0.0f));
            else vy = std::max(vy, std::min(v.GetY(), 0.0f));
            const JPH::Vec3 flat(v.GetX(), 0.0f, v.GetZ());
            out = approach(flat, want, c.input.air_acceleration * dt) + up * vy;
            c.jump_wait = std::max(0.0f, c.jump_wait - dt);
        }
        out += pull * dt;
        // A fall's speed has an end (air): no endless speed-up into a world still empty.
        out.SetY(std::clamp(out.GetY(), -k_max_character_speed, k_max_character_speed));
        c.vertical = out.GetY();
        const JPH::BodyID on = cv.GetGroundBodyID();
        const bool rides = on_deck(c, ground);
        const JPH::Vec3 along = rides ? to_jolt(c.along) : JPH::Vec3::sZero();
        const JPH::Vec3 over_deck = out - along;
        if (rides) cv.SetListener(&deck);
        cv.SetLinearVelocity(over_deck);
        JPH::CharacterVirtual::ExtendedUpdateSettings update;
        update.mStickToFloorStepDown = JPH::Vec3(0.0f, -std::max(c.desc.step_height, 0.05f), 0.0f);
        update.mWalkStairsStepUp = JPH::Vec3(0.0f, c.desc.step_height, 0.0f);
        const JPH::RVec3 from = cv.GetPosition();
        cv.ExtendedUpdate(dt, gravity, update, system.GetDefaultBroadPhaseLayerFilter(layers::moving),
                          system.GetDefaultLayerFilter(layers::moving), NotItsOwn(*this, c.desc.user, &c), {}, temp);
        const bool over = towards_ground && !calm && over_corner(c, from, over_deck, want, gravity, dt);
        c.velocity = from_jolt(JPH::Vec3(cv.GetPosition() - from) / dt);
        if (over) { // (put down on the edge's rim it may be pushed off it: no speed of its own, which would build up step by step)
            const float fast = std::hypot(c.velocity.x, c.velocity.z), most = std::hypot(over_deck.GetX(), over_deck.GetZ());
            if (fast > most) c.velocity = {c.velocity.x * most / fast, c.velocity.y, c.velocity.z * most / fast};
        }
        if (rides) {
            cv.SetListener(nullptr);
            cv.SetLinearVelocity(out);
            c.velocity = from_jolt(to_jolt(c.velocity) + along);
            carried_along.push_back({&c, on, from_jolt(along)});
        }
        if (calm) { // (pushed out of what it grew into: no run into it)
            c.against.clear();
        } else {
            bump(c, out, was);
        }
    }

    // Held at the edge of a step it could take: met right at its edge, or its corner, Jolt goes by the top's normal, takes
    // it for ground to walk on and tries no step up, while the edge itself is as good as a wall. So from a step higher,
    // and down again onto what is there; where that gets it no farther, or only onto a ledge too narrow to go on from (a
    // wall's courses, stairs as steep as a ladder), it stays where it was (false).
    bool over_corner(Character& c, const JPH::RVec3& from, const JPH::Vec3& out, const JPH::Vec3& want, const JPH::Vec3& gravity, float dt) {
        JPH::CharacterVirtual& cv = *c.body;
        const float speed = want.Length();
        if (!(speed > 0.1f) || !(c.desc.step_height > 0.0f) || !cv.IsSupported()) return false;
        const JPH::Vec3 asked(out.GetX(), 0.0f, out.GetZ()), moved(cv.GetPosition() - from);
        const float walkable = std::cos(JPH::DegreesToRadians(c.desc.max_slope_degrees));
        const double feet = cv.GetPosition().GetY();
        // (Held as it goes into the edge: met at a slant one slides along it.)
        bool edge = false;
        JPH::RVec3 top = cv.GetPosition(); // the highest of them,
        JPH::Vec3 ahead = want / speed;    // and the way into it
        for (const JPH::CharacterContact& k : cv.GetActiveContacts()) {
            if (!k.mHadCollision || k.mWasDiscarded || k.mCharacterB != nullptr || k.mMotionTypeB == JPH::EMotionType::Dynamic || !(k.mContactNormal.GetY() < walkable) ||
                !(k.mSurfaceNormal.GetY() >= walkable) || static_cast<double>(k.mPosition.GetY()) - feet > static_cast<double>(c.desc.step_height)) {
                continue;
            }
            const JPH::Vec3 into = JPH::Vec3(-k.mContactNormal.GetX(), 0.0f, -k.mContactNormal.GetZ()).NormalizedOr(JPH::Vec3::sZero());
            if (!(into.Dot(want) > 0.2f * speed) || !(moved.Dot(into) < 0.1f * asked.Dot(into) * dt)) continue;
            if (edge && !(k.mPosition.GetY() > top.GetY())) continue;
            edge = true;
            top = k.mPosition;
            ahead = into;
        }
        if (!edge) return false;
        const auto gone = [&] { return JPH::Vec3(cv.GetPosition() - from).Dot(ahead); };
        const float before = gone(), most = asked.Dot(ahead) * dt;
        const JPH::RVec3 held = cv.GetPosition();
        const auto broad = system.GetDefaultBroadPhaseLayerFilter(layers::moving);
        const auto layer = system.GetDefaultLayerFilter(layers::moving);
        const NotItsOwn others(*this, c.desc.user, &c);
        const NoPeople things(*this, others);
        // (Under a low ceiling only as high as the edge.)
        JPH::Vec3 up(0.0f, c.desc.step_height, 0.0f);
        const auto room = [&] {
            Anything hit;
            cv.CheckCollision(held + up, cv.GetRotation(), ahead, 0.0f, cv.GetShape(), held, hit, broad, layer, things, {});
            if (hit.met) return false;
            // (Those it touches in a crowd are beside it: only not up into one standing over it, who would be flung off.)
            IntoPeople into(*this, 0.1f * c.desc.radius);
            cv.CheckCollision(held + up, cv.GetRotation(), ahead, 0.0f, cv.GetShape(), held, into, broad, layer, others, {});
            return !into.met;
        };
        if (!room()) {
            up.SetY(std::min(static_cast<float>(static_cast<double>(top.GetY()) - feet) + 1.1f * cv.GetCharacterPadding(), c.desc.step_height));
            if (!(up.GetY() > 0.0f) || !room()) return false;
        }
        // What is stood on a little past the edge, from head height down: no higher than one walks up from there.
        const float past = 0.5f * c.desc.radius, over = 0.95f * c.desc.height;
        const JPH::RRayCast down_there{top + past * ahead + JPH::Vec3(0.0f, over, 0.0f), JPH::Vec3(0.0f, -over, 0.0f)};
        JPH::RayCastResult there;
        if (system.GetNarrowPhaseQuery().CastRay(down_there, there, broad, layer, things) &&
            over * (1.0f - there.mFraction) > past * std::tan(JPH::DegreesToRadians(c.desc.max_slope_degrees)) + 0.1f * past) {
            return false;
        }
        cv.SetPosition(held + up);
        cv.RefreshContacts(broad, layer, others, {}, temp);
        cv.SetLinearVelocity(asked);
        cv.Update(dt, gravity, broad, layer, others, {}, temp);
        const bool down = cv.StickToFloor(-up * 1.05f, broad, layer, others, {}, temp);
        const bool on = down && gone() > std::max(before, 0.0f) + 0.5f * most;
        if (!on) {
            cv.SetPosition(held);
            cv.RefreshContacts(broad, layer, others, {}, temp);
        }
        cv.SetLinearVelocity(out);
        return on;
    }

    // A fixed step swimming: through the water at its input (carried by the
    // flow), up to the surface and no higher, down diving; with no input up
    // or down it floats up to where it rests (feet swim_depth under the surface).
    void swim_step(Character& c, const world::WaterHere& wet, float dt) {
        JPH::CharacterVirtual& cv = *c.body;
        const JPH::Vec3 v = to_jolt(c.velocity);
        const JPH::Vec3 flow(wet.flow_x, 0.0f, wet.flow_z);
        JPH::Vec3 want = asks(c);
        const float across = want.Length();
        if (across > c.desc.swim_speed) want *= c.desc.swim_speed / across;
        const JPH::Vec3 flat(v.GetX(), 0.0f, v.GetZ());
        JPH::Vec3 out = flow + approach(flat - flow, want, k_swim_acceleration * dt);
        // How far under where it rests its feet are (less than 0: above, as a fall in).
        const float under = (wet.level - swim_depth(c.desc)) - static_cast<float>(cv.GetPosition().GetY());
        const float asked = std::clamp(c.input.velocity.y, -c.desc.swim_speed, c.desc.swim_speed);
        const float to_rest = k_swim_hold * under; // up to where it rests, never past it
        const float wanted = asked < 0.0f ? asked : std::min(std::max(asked, k_swim_float_up), to_rest);
        // (Water's drag growing with the speed squared: a fall in slows within metres.)
        const float brake = k_swim_vertical_acceleration + k_swim_drag * v.GetY() * v.GetY();
        out.SetY(approach(v.GetY(), std::max(wanted, -k_max_character_speed), brake * dt));
        c.jump_wait = 0.0f; // (no jumping out of the water)
        c.vertical = out.GetY();
        cv.SetLinearVelocity(out);
        JPH::CharacterVirtual::ExtendedUpdateSettings update;
        update.mStickToFloorStepDown = JPH::Vec3::sZero(); // afloat: not pulled down onto the bed
        update.mWalkStairsStepUp = JPH::Vec3(0.0f, c.desc.step_height, 0.0f);
        const JPH::RVec3 from = cv.GetPosition();
        cv.ExtendedUpdate(dt, system.GetGravity(), update, system.GetDefaultBroadPhaseLayerFilter(layers::moving),
                          system.GetDefaultLayerFilter(layers::moving), NotItsOwn(*this, c.desc.user, &c), {}, temp);
        c.velocity = from_jolt(JPH::Vec3(cv.GetPosition() - from) / dt);
    }

    std::vector<BodyId> add(std::span<const BodyDesc> descs, std::span<const JPH::RefConst<JPH::Shape>> shapes) {
        std::vector<BodyId> out(descs.size(), k_no_body);
        std::vector<JPH::BodyID> moving;
        std::vector<JPH::BodyID> fixed;
        for (usize i = 0; i < descs.size(); ++i) {
            JPH::Body* body = create(descs[i], shapes[i]);
            if (body == nullptr) continue; // bad description, or the world is full
            (descs[i].motion == Motion::fixed ? fixed : moving).push_back(body->GetID());
            out[i] = to_id(body->GetID());
        }
        // Moving bodies start awake (they may be falling), fixed ones asleep.
        JPH::BodyInterface& bi = bodies_interface();
        for (auto* group : {&fixed, &moving}) {
            if (group->empty()) continue;
            const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(group->data(), static_cast<int>(group->size()));
            bi.AddBodiesFinalize(group->data(), static_cast<int>(group->size()), state,
                                 group == &moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        }
        bodies += static_cast<u32>(fixed.size() + moving.size());
        return out;
    }
};

PhysicsWorld::PhysicsWorld(JobSystem& jobs, const PhysicsSettings& settings)
    : m_impl(std::make_unique<Impl>(jobs, settings)) {}

// --- Ragdolls -----------------------------------------------------------------

namespace {

bool valid_ragdoll(const RagdollDesc& d) {
    if (d.bones.empty() || d.bones.size() > k_max_ragdoll_bones) return false;
    if (!(d.friction >= 0.0f && d.friction <= 100.0f) || !(d.restitution >= 0.0f && d.restitution <= 1.0f) ||
        !(d.joint_friction >= 0.0f && d.joint_friction <= 1.0e6f)) {
        return false;
    }
    for (usize i = 0; i < d.bones.size(); ++i) {
        const RagdollBone& b = d.bones[i];
        if (i == 0 ? b.parent != -1 : (b.parent < 0 || static_cast<usize>(b.parent) >= i)) return false;
        if (!finite(b.position) || !finite(b.rotation) || !finite(b.linear_velocity) || !finite(b.angular_velocity) ||
            !finite(b.part.offset) || !finite(b.part.rotation) || !finite(b.twist_axis)) {
            return false;
        }
        if (!(b.mass >= 1.0e-3f && b.mass <= 1.0e6f)) return false;
        if (std::holds_alternative<HeightShape>(b.part.shape) || std::holds_alternative<TriangleShape>(b.part.shape)) return false;
        if (!(length(b.twist_axis) >= 1e-3f && length(b.twist_axis) <= 1e3f)) return false;
        if (!(b.swing_degrees >= 0.0f && b.swing_degrees <= 179.0f) ||
            !(b.twist_degrees >= 0.0f && b.twist_degrees <= 179.0f)) {
            return false;
        }
        if (b.centre && !finite(*b.centre)) return false;
        if (!finite(b.hinge_axis) || !(b.side_degrees >= 0.0f && b.side_degrees <= 179.0f)) return false;
        if (b.hinge_axis.x != 0.0f || b.hinge_axis.y != 0.0f || b.hinge_axis.z != 0.0f) {
            // (Square enough to the twist axis to tell which way it folds.)
            const float along = length(b.hinge_axis);
            if (!(along >= 1e-3f && along <= 1e3f)) return false;
            const float square = length(cross(b.hinge_axis, b.twist_axis)) / (along * length(b.twist_axis));
            if (!(square >= 1e-3f)) return false;
        }
    }
    for (const auto& [a, b] : d.no_collide) {
        if (a >= d.bones.size() || b >= d.bones.size() || a == b) return false;
    }
    return true;
}

bool valid_drive(const RagdollDrive& d) {
    return d.frequency >= 0.1f && d.frequency <= 30.0f && d.damping >= 0.0f && d.damping <= 10.0f &&
           d.max_torque > 0.0f && d.max_torque <= 1.0e9f;
}

// A direction square to `axis` (unit length).
JPH::Vec3 square_to(JPH::Vec3Arg axis) { return axis.GetNormalizedPerpendicular(); }

} // namespace

RagdollId PhysicsWorld::add_ragdoll(const RagdollDesc& desc) {
    if (!valid_ragdoll(desc)) return k_no_ragdoll;
    Impl& impl = *m_impl;
    const usize count = desc.bones.size();
    // Every shape first: nothing is added unless all of it can be.
    std::vector<BodyDesc> bodies(count);
    std::vector<JPH::RefConst<JPH::Shape>> shapes(count);
    for (usize i = 0; i < count; ++i) {
        const RagdollBone& b = desc.bones[i];
        BodyDesc& d = bodies[i];
        d.parts.push_back(b.part);
        d.motion = Motion::dynamic;
        d.position = b.position;
        d.rotation = b.rotation;
        d.mass = b.mass;
        d.friction = desc.friction;
        d.restitution = desc.restitution;
        d.linear_velocity = b.linear_velocity;
        d.angular_velocity = b.angular_velocity;
        d.user = desc.user;
        shapes[i] = body_shape(d);
        if (shapes[i] == nullptr) return k_no_ragdoll;
    }
    const RagdollId id = impl.next_ragdoll;
    // A bone and the one it hangs from overlap at their joint: they never collide.
    JPH::Ref<JPH::GroupFilterTable> filter = new JPH::GroupFilterTable(static_cast<JPH::uint>(count));
    for (usize i = 1; i < count; ++i) {
        filter->DisableCollision(static_cast<JPH::CollisionGroup::SubGroupID>(i),
                                 static_cast<JPH::CollisionGroup::SubGroupID>(desc.bones[i].parent));
    }
    for (const auto& [a, b] : desc.no_collide) {
        filter->DisableCollision(static_cast<JPH::CollisionGroup::SubGroupID>(a),
                                 static_cast<JPH::CollisionGroup::SubGroupID>(b));
    }
    Impl::Ragdoll ragdoll;
    std::vector<JPH::Body*> made(count, nullptr);
    std::vector<JPH::BodyID> ids;
    ids.reserve(count);
    JPH::BodyInterface& bi = impl.bodies_interface();
    for (usize i = 0; i < count; ++i) {
        const JPH::CollisionGroup group(filter, id, static_cast<JPH::CollisionGroup::SubGroupID>(i));
        made[i] = impl.create(bodies[i], shapes[i], &group);
        if (made[i] == nullptr) { // the world is full: what was made goes again
            if (!ids.empty()) bi.DestroyBodies(ids.data(), static_cast<int>(ids.size()));
            return k_no_ragdoll;
        }
        ids.push_back(made[i]->GetID());
    }
    ragdoll.joints.resize(count);
    for (usize i = 1; i < count; ++i) {
        const RagdollBone& b = desc.bones[i];
        const RagdollBone& parent = desc.bones[static_cast<usize>(b.parent)];
        JPH::SwingTwistConstraintSettings s;
        s.mSpace = JPH::EConstraintSpace::WorldSpace;
        s.mPosition1 = s.mPosition2 = to_jolt(b.position);
        const JPH::Vec3 twist = to_jolt(b.twist_axis).Normalized();
        // A hinge folds about its axis (made square to the twist axis): the plane axis.
        const bool hinge = b.hinge_axis.x != 0.0f || b.hinge_axis.y != 0.0f || b.hinge_axis.z != 0.0f;
        JPH::Vec3 plane = square_to(twist);
        if (hinge) {
            const JPH::Vec3 axis = to_jolt(b.hinge_axis);
            plane = (axis - twist * axis.Dot(twist)).Normalized();
        }
        const JPH::Quat own = to_jolt(b.rotation);
        // The parent's side of the joint: where the bone's axes are at the middle of its range.
        const JPH::Quat middle = b.centre ? to_jolt(parent.rotation) * to_jolt(*b.centre) : own;
        s.mTwistAxis1 = middle * twist;
        s.mPlaneAxis1 = middle * plane;
        s.mTwistAxis2 = own * twist;
        s.mPlaneAxis2 = own * plane;
        // (Jolt's "normal" angle is the lean toward the normal axis: the turn about the plane axis.)
        s.mNormalHalfConeAngle = b.swing_degrees * 0.017453292f;
        s.mPlaneHalfConeAngle = (hinge ? b.side_degrees : b.swing_degrees) * 0.017453292f;
        s.mTwistMinAngle = -b.twist_degrees * 0.017453292f;
        s.mTwistMaxAngle = b.twist_degrees * 0.017453292f;
        s.mMaxFrictionTorque = desc.joint_friction;
        ragdoll.joints[i] = static_cast<JPH::SwingTwistConstraint*>(
            s.Create(*made[static_cast<usize>(b.parent)], *made[i]));
    }
    ragdoll.bodies.resize(count);
    for (usize i = 0; i < count; ++i) {
        ragdoll.bodies[i] = to_id(ids[i]);
        impl.ragdoll_bones[ragdoll.bodies[i]] = {id, static_cast<u32>(i)};
    }
    // (Adding puts `ids` in an order of its own: the bones' are kept above.)
    const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
    bi.AddBodiesFinalize(ids.data(), static_cast<int>(ids.size()), state, JPH::EActivation::Activate);
    for (usize i = 1; i < count; ++i) impl.system.AddConstraint(ragdoll.joints[i]);
    impl.bodies += static_cast<u32>(count);
    ragdoll.jolt_ids.resize(count);
    for (usize i = 0; i < count; ++i) ragdoll.jolt_ids[i] = from_id(ragdoll.bodies[i]);
    ragdoll.targets.assign(count, Quat{});
    impl.ragdolls.emplace(id, std::move(ragdoll));
    ++impl.next_ragdoll;
    // (Never none, nor Jolt's own "no group".)
    while (impl.next_ragdoll == k_no_ragdoll || impl.next_ragdoll == JPH::CollisionGroup::cInvalidGroup) {
        ++impl.next_ragdoll;
    }
    return id;
}

void PhysicsWorld::remove_ragdoll(RagdollId id) {
    Impl& impl = *m_impl;
    const auto it = impl.ragdolls.find(id);
    if (it == impl.ragdolls.end()) return;
    for (const JPH::Ref<JPH::SwingTwistConstraint>& joint : it->second.joints) {
        if (joint != nullptr) impl.system.RemoveConstraint(joint);
    }
    const std::vector<BodyId> bodies = std::move(it->second.bodies);
    for (const BodyId b : bodies) impl.ragdoll_bones.erase(b);
    impl.ragdolls.erase(it);
    remove_many(bodies); // (no longer bones: they go as bodies do, what rested on them woken)
}

bool PhysicsWorld::contains_ragdoll(RagdollId id) const { return m_impl->ragdolls.contains(id); }

usize PhysicsWorld::ragdolls() const { return m_impl->ragdolls.size(); }

usize PhysicsWorld::ragdoll_bones() const { return m_impl->ragdoll_bones.size(); }

std::span<const BodyId> PhysicsWorld::ragdoll_bodies(RagdollId id) const {
    const auto it = m_impl->ragdolls.find(id);
    return it == m_impl->ragdolls.end() ? std::span<const BodyId>() : std::span<const BodyId>(it->second.bodies);
}

std::optional<RagdollBoneOf> PhysicsWorld::ragdoll_bone(BodyId id) const {
    const auto it = m_impl->ragdoll_bones.find(id);
    return it == m_impl->ragdoll_bones.end() ? std::nullopt : std::optional<RagdollBoneOf>(it->second);
}

bool PhysicsWorld::drive_ragdoll(RagdollId id, std::span<const Quat> turns, const RagdollDrive& drive) {
    Impl& impl = *m_impl;
    const auto it = impl.ragdolls.find(id);
    if (it == impl.ragdolls.end() || turns.size() != it->second.bodies.size() || !valid_drive(drive)) return false;
    for (usize i = 1; i < turns.size(); ++i) {
        if (!finite(turns[i])) return false;
    }
    Impl::Ragdoll& r = it->second;
    const bool same_drive = r.driven && r.drive.frequency == drive.frequency && r.drive.damping == drive.damping &&
                            r.drive.max_torque == drive.max_torque;
    bool changed = !same_drive;
    for (usize i = 1; i < turns.size(); ++i) {
        JPH::SwingTwistConstraint& joint = *r.joints[i];
        if (!same_drive) {
            for (JPH::MotorSettings* m : {&joint.GetSwingMotorSettings(), &joint.GetTwistMotorSettings()}) {
                m->mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
                m->mSpringSettings.mFrequency = drive.frequency;
                m->mSpringSettings.mDamping = drive.damping;
                m->SetTorqueLimit(drive.max_torque);
            }
            joint.SetSwingMotorState(JPH::EMotorState::Position);
            joint.SetTwistMotorState(JPH::EMotorState::Position);
        }
        // (Of unit length first: the same turn handed in again is then the same numbers. Written
        // the other way round, q and -q, it is the same target too.)
        const Quat turn = normalize(turns[i]);
        const Quat& had = r.targets[i];
        const bool same = turn == had || Quat{-turn.x, -turn.y, -turn.z, -turn.w} == had;
        if (!same_drive || !same) {
            joint.SetTargetOrientationBS(to_jolt(turn));
            r.targets[i] = turn;
            changed = true;
        }
    }
    r.drive = drive;
    r.driven = true;
    // A motor does not wake a sleeping bone: a new target does.
    if (changed) impl.wake(r);
    return true;
}

void PhysicsWorld::relax_ragdoll(RagdollId id) {
    const auto it = m_impl->ragdolls.find(id);
    if (it == m_impl->ragdolls.end() || !it->second.driven) return;
    for (const JPH::Ref<JPH::SwingTwistConstraint>& joint : it->second.joints) {
        if (joint == nullptr) continue;
        joint->SetSwingMotorState(JPH::EMotorState::Off);
        joint->SetTwistMotorState(JPH::EMotorState::Off);
    }
    it->second.driven = false;
    m_impl->wake(it->second); // held up no more
}

bool PhysicsWorld::move_ragdoll(RagdollId id, const DVec3& position, const Quat& rotation) {
    const auto it = m_impl->ragdolls.find(id);
    if (it == m_impl->ragdolls.end() || !finite(position) || !finite(rotation)) return false;
    JPH::BodyInterface& bi = m_impl->bodies_interface();
    const std::vector<BodyId>& bones = it->second.bodies;
    JPH::RVec3 root_at;
    JPH::Quat root_turn;
    bi.GetPositionAndRotation(from_id(bones.front()), root_at, root_turn);
    const JPH::Quat turn = (to_jolt(rotation) * root_turn.Conjugated()).Normalized();
    const JPH::RVec3 to = to_jolt(position);
    for (const BodyId bone : bones) m_impl->wake_around(from_id(bone)); // what rested on it where it was
    for (const BodyId bone : bones) {
        const JPH::BodyID b = from_id(bone);
        JPH::RVec3 at;
        JPH::Quat q;
        bi.GetPositionAndRotation(b, at, q);
        JPH::Vec3 linear, angular;
        bi.GetLinearAndAngularVelocity(b, linear, angular);
        bi.SetPositionAndRotation(b, to + turn * JPH::Vec3(at - root_at), (turn * q).Normalized(),
                                  JPH::EActivation::Activate);
        bi.SetLinearAndAngularVelocity(b, turn * linear, turn * angular);
        m_impl->snap(b); // (drawn there at once)
    }
    for (const BodyId bone : bones) m_impl->wake_around(from_id(bone)); // and what it now touches
    return true;
}

bool PhysicsWorld::place_ragdoll(RagdollId id, std::span<const BodyState> states, bool made_now) {
    const auto it = m_impl->ragdolls.find(id);
    if (it == m_impl->ragdolls.end() || states.size() != it->second.bodies.size()) return false;
    bool awake = false;
    for (const BodyState& s : states) {
        if (!finite(s.position) || !finite(s.rotation) || !finite(s.linear_velocity) || !finite(s.angular_velocity) ||
            !(length(s.linear_velocity) <= 1000.0f) || !(length(s.angular_velocity) <= 1000.0f))
            return false;
        awake = awake || s.active;
    }
    JPH::BodyInterface& bi = m_impl->bodies_interface();
    const std::vector<BodyId>& bones = it->second.bodies;
    if (!made_now) {
        for (const BodyId bone : bones) m_impl->wake_around(from_id(bone)); // what rested on it where it was
    }
    for (usize i = 0; i < bones.size(); ++i) {
        const JPH::BodyID b = from_id(bones[i]);
        const BodyState& s = states[i];
        bi.SetPositionAndRotation(b, to_jolt(s.position), to_jolt(s.rotation).Normalized(),
                                  awake ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        m_impl->snap(b); // (drawn there at once)
        if (awake) {
            bi.SetLinearAndAngularVelocity(b, to_jolt(s.linear_velocity), to_jolt(s.angular_velocity));
        } else {
            // (Asleep as it lay: at rest, its bones sleeping together.)
            bi.SetLinearAndAngularVelocity(b, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            bi.DeactivateBody(b);
        }
    }
    if (awake) {
        for (const BodyId bone : bones) m_impl->wake_around(from_id(bone)); // and what it now touches
    }
    return true;
}

bool PhysicsWorld::ragdoll_driven(RagdollId id) const {
    const auto it = m_impl->ragdolls.find(id);
    return it != m_impl->ragdolls.end() && it->second.driven;
}

struct PhysicsWorld::Disposal {
    std::thread thread;
    std::atomic<bool> done{false};
};

PhysicsWorld::~PhysicsWorld() {
    m_impl.reset();
    for (const std::unique_ptr<Disposal>& d : m_disposals) d->thread.join();
}

void PhysicsWorld::clear() {
    auto fresh = std::make_unique<Impl>(m_impl->jobs.jobs(), m_impl->settings);
    fresh->steps = m_impl->steps;
    fresh->alone_steps = m_impl->alone_steps;
    fresh->dropped = m_impl->dropped;
    fresh->next_character = m_impl->next_character;
    fresh->next_ragdoll = m_impl->next_ragdoll; // (ragdolls themselves go with the old world)
    fresh->next_hinge = m_impl->next_hinge;
    fresh->carried = m_impl->carried;
    fresh->fallen = m_impl->fallen;
    fresh->set_water(m_impl->water);
    fresh->swell = m_impl->swell;
    fresh->swell_seconds = m_impl->swell_seconds;
    fresh->tide = m_impl->tide;
    fresh->woken_tide = m_impl->woken_tide;
    fresh->obstacles = m_impl->obstacles;
    fresh->obstacles_given = m_impl->obstacles_given;
    // Characters carry on in the fresh world where they were.
    for (auto& [id, c] : m_impl->characters) {
        Impl::Character moved = c;
        moved.carrier = JPH::BodyID(); // (its carrier went with the old world)
        moved.climbing = false;
        moved.mantling = false;
        moved.body = fresh->make_character(c.desc, from_jolt_r(c.body->GetPosition()), c.velocity);
        if (moved.body != nullptr) {
            fresh->slipping += Impl::may_slip(moved) ? 1u : 0u;
            fresh->index_character(fresh->characters.emplace(id, std::move(moved)).first->second); // (where it is kept)
        }
    }
    m_impl->characters.clear(); // their bodies out of the old world here, not on its thread
    std::swap(m_impl, fresh);
    ++m_clears;
    m_moved.clear();
    m_hits.clear();
    m_squeezes.clear();
    // Letting tens of thousands of bodies go takes tens of milliseconds: on
    // a thread of its own, never waited for here (one still going when the
    // next comes just runs beside it).
    std::erase_if(m_disposals, [](const std::unique_ptr<Disposal>& d) {
        if (!d->done.load(std::memory_order_acquire)) return false;
        d->thread.join(); // finished: at once
        return true;
    });
    // At most two old worlds in memory (a script loading scenes in a loop
    // waits here instead of piling them up).
    while (m_disposals.size() >= 2) {
        m_disposals.front()->thread.join();
        m_disposals.erase(m_disposals.begin());
    }
    auto disposal = std::make_unique<Disposal>();
    Disposal* d = disposal.get();
    d->thread = std::thread([d, old = std::move(fresh)]() mutable {
        old.reset();
        d->done.store(true, std::memory_order_release);
    });
    m_disposals.push_back(std::move(disposal));
}

BodyId PhysicsWorld::add(const BodyDesc& desc) {
    const std::vector<BodyId> ids = add_many(std::span<const BodyDesc>(&desc, 1));
    return ids.front();
}

std::vector<BodyId> PhysicsWorld::add_many(std::span<const BodyDesc> descs) {
    std::vector<JPH::RefConst<JPH::Shape>> shapes;
    shapes.reserve(descs.size());
    for (const BodyDesc& d : descs) shapes.push_back(valid_desc(d) ? body_shape(d) : nullptr);
    return m_impl->add(descs, shapes);
}

PreparedShape PhysicsWorld::prepare(const BodyDesc& desc) const {
    PreparedShape out;
    if (!valid_desc(desc)) return out;
    JPH::RefConst<JPH::Shape> shape = body_shape(desc);
    if (shape != nullptr) out.m_data = std::make_shared<const PreparedShapeData>(PreparedShapeData{std::move(shape)});
    return out;
}

PreparedShape PhysicsWorld::scaled(const PreparedShape& shape, Vec3 scale) const {
    PreparedShape out;
    if (!shape.valid() || !finite(scale) || scale.x == 0.0f || scale.y == 0.0f || scale.z == 0.0f) return out;
    const JPH::Vec3 by = to_jolt(scale);
    if (!shape.m_data->shape->IsValidScale(by)) return out;
    JPH::RefConst<JPH::Shape> made = new JPH::ScaledShape(shape.m_data->shape, by);
    out.m_data = std::make_shared<const PreparedShapeData>(PreparedShapeData{std::move(made)});
    return out;
}

std::vector<BodyId> PhysicsWorld::add_many(std::span<const BodyDesc> descs, std::span<const PreparedShape> shapes) {
    GIANT_ASSERT(descs.size() == shapes.size(), "physics: a prepared shape for each body");
    std::vector<JPH::RefConst<JPH::Shape>> made;
    made.reserve(shapes.size());
    for (const PreparedShape& s : shapes) made.push_back(s.valid() ? s.m_data->shape : nullptr);
    return m_impl->add(descs, made);
}

void PhysicsWorld::remove(BodyId id) { remove_many(std::span<const BodyId>(&id, 1)); }

void PhysicsWorld::remove_many(std::span<const BodyId> ids, bool wake_neighbours) {
    std::vector<JPH::BodyID> gone;
    gone.reserve(ids.size());
    JPH::BodyInterface& bi = m_impl->bodies_interface();
    for (const BodyId id : ids) {
        const JPH::BodyID b = from_id(id);
        if (!b.IsInvalid() && bi.IsAdded(b) && !m_impl->is_character_body(b) && !m_impl->ragdoll_bones.contains(id)) {
            gone.push_back(b);
        }
    }
    std::sort(gone.begin(), gone.end());
    gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
    if (gone.empty()) return;
    // (Jolt's constraints must not outlive their bodies.)
    if (m_impl->holding > 0 && std::any_of(gone.begin(), gone.end(), [this](JPH::BodyID b) { return m_impl->hinged.contains(to_id(b)); })) {
        for (auto& [id, h] : m_impl->hinges) {
            if (h.joint == nullptr) continue;
            const auto going = [&gone](BodyId body) { return std::binary_search(gone.begin(), gone.end(), from_id(body)); };
            if (going(h.a) || going(h.b)) m_impl->let_go(h, HingeState::Is::parted);
        }
    }
    // Jolt leaves what slept on a removed body asleep, in the air.
    if (wake_neighbours) {
        for (const JPH::BodyID b : gone) m_impl->wake_around(b);
    }
    for (Impl::Tied& t : m_impl->tethers) {
        if (t.line == nullptr) continue;
        for (const Tether::End& e : t.tether.ends) {
            if (e.body != k_no_body && std::binary_search(gone.begin(), gone.end(), from_id(e.body))) {
                m_impl->untie(t, wake_neighbours);
                break;
            }
        }
    }
    bi.RemoveBodies(gone.data(), static_cast<int>(gone.size()));
    bi.DestroyBodies(gone.data(), static_cast<int>(gone.size()));
    if (!m_impl->part_of_user.empty()) {
        for (const JPH::BodyID b : gone) m_impl->part_of_user.erase(to_id(b));
    }
    m_impl->bodies -= static_cast<u32>(gone.size());
}

HingeId PhysicsWorld::add_hinge(const HingeDesc& desc) {
    Impl& impl = *m_impl;
    if (desc.a == desc.b || !contains(desc.a) || !contains(desc.b)) return 0;
    if (impl.is_character_body(from_id(desc.a)) || impl.is_character_body(from_id(desc.b))) return 0; // (it goes its own way)
    for (const Vec3& v : {desc.at_a, desc.at_b, desc.axis_a, desc.axis_b, desc.normal_a, desc.normal_b}) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return 0;
    }
    for (const float f : {desc.stiff, desc.holds, desc.most, desc.worn, desc.wears}) {
        if (!std::isfinite(f) || f < 0.0f) return 0;
    }
    // (An axis, and a way square to it, or there is no hinge.)
    const auto frame = [](const Vec3& axis, const Vec3& normal, JPH::Vec3& a, JPH::Vec3& n) {
        a = to_jolt(axis);
        n = to_jolt(normal);
        if (a.LengthSq() < 1.0e-12f) return false;
        a = a.Normalized();
        n -= a * a.Dot(n);
        if (n.LengthSq() < 1.0e-12f) return false;
        n = n.Normalized();
        return true;
    };
    JPH::HingeConstraintSettings s;
    s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
    if (!frame(desc.axis_a, desc.normal_a, s.mHingeAxis1, s.mNormalAxis1) || !frame(desc.axis_b, desc.normal_b, s.mHingeAxis2, s.mNormalAxis2)) return 0;
    JPH::Body* bodies[2] = {};
    {
        const JPH::BodyLockInterface& locks = impl.system.GetBodyLockInterfaceNoLock();
        bodies[0] = locks.TryGetBody(from_id(desc.a));
        bodies[1] = locks.TryGetBody(from_id(desc.b));
    }
    if (bodies[0] == nullptr || bodies[1] == nullptr || !(bodies[0]->IsDynamic() || bodies[1]->IsDynamic())) return 0;
    s.mPoint1 = to_jolt(DVec3{desc.at_a.x, desc.at_a.y, desc.at_a.z}) - bodies[0]->GetShape()->GetCenterOfMass();
    s.mPoint2 = to_jolt(DVec3{desc.at_b.x, desc.at_b.y, desc.at_b.z}) - bodies[1]->GetShape()->GetCenterOfMass();
    s.mMaxFrictionTorque = desc.stiff;
    Impl::Hinge h;
    h.joint = static_cast<JPH::HingeConstraint*>(s.Create(*bodies[0], *bodies[1]));
    h.a = desc.a;
    h.b = desc.b;
    h.desc = desc;
    h.now.worn = desc.worn;
    h.now.bent = h.joint->GetCurrentAngle();
    impl.system.AddConstraint(h.joint);
    ++impl.hinged[h.a];
    ++impl.hinged[h.b];
    ++impl.holding;
    impl.hinges.emplace(impl.next_hinge, std::move(h));
    return impl.next_hinge++;
}

void PhysicsWorld::remove_hinge(HingeId id) {
    const auto it = m_impl->hinges.find(id);
    if (it == m_impl->hinges.end()) return;
    m_impl->let_go(it->second, HingeState::Is::parted);
    m_impl->hinges.erase(it);
}

std::optional<HingeState> PhysicsWorld::hinge(HingeId id) const {
    const auto it = m_impl->hinges.find(id);
    return it == m_impl->hinges.end() ? std::nullopt : std::optional<HingeState>(it->second.now);
}

bool PhysicsWorld::hinged(BodyId body) const { return m_impl->hinged.contains(body); }

usize PhysicsWorld::hinges() const { return m_impl->holding; }

void PhysicsWorld::set_tethers(std::span<const Tether> given) {
    std::vector<Impl::Tied>& before = m_impl->tethers;
    std::vector<Impl::Tied>& next = m_impl->tethers_next;
    auto& by = m_impl->tethers_by;
    if (given.empty() && before.empty()) return;
    const auto bodies_of = [](const Tether& t) { return (static_cast<u64>(t.ends[0].body) << 32) | t.ends[1].body; };
    const auto apart_from = [](const Tether& a, const Tether& b) { // how unlike they are, in metres
        double d = static_cast<double>(std::fabs(a.length - b.length));
        for (u32 k = 0; k < 2; ++k) {
            d += a.ends[k].body == k_no_body ? length(a.ends[k].at - b.ends[k].at) : static_cast<double>(length(a.ends[k].local - b.ends[k].local));
        }
        return static_cast<float>(d);
    };
    next.clear();
    by.clear();
    bool looked = false;
    for (const Tether& t : given) {
        if (next.size() >= k_max_tethers) break;
        // (A place the world has no room for is no place: its square would be past any number.)
        bool good = std::isfinite(t.length) && t.length > 0.0f;
        for (const Tether::End& e : t.ends) {
            good = good && (e.body == k_no_body ? std::fabs(e.at.x) <= k_far_off && std::fabs(e.at.y) <= k_far_off && std::fabs(e.at.z) <= k_far_off
                                                : std::fabs(e.local.x) <= k_far_local && std::fabs(e.local.y) <= k_far_local && std::fabs(e.local.z) <= k_far_local);
        }
        if (!good) continue;
        // The one of before between the same bodies (of the same key; of those the nearest) is the same one, with all
        // it pulls: in its old place in the list as nearly always, or found.
        Impl::Tied* was = nullptr;
        float least = 0.0f;
        const auto same = [&](const Tether& x) { return x.key == t.key && bodies_of(x) == bodies_of(t); };
        if (const usize i = next.size(); i < before.size() && before[i].line != nullptr && same(before[i].tether) && (t.key != 0 || before[i].tether == t)) {
            was = &before[i];
        } else {
            if (!looked) {
                looked = true;
                for (u32 k = 0; k < before.size(); ++k) by.push_back({{bodies_of(before[k].tether), k}, k});
                std::sort(by.begin(), by.end());
            }
            for (auto it = std::lower_bound(by.begin(), by.end(), std::pair{std::pair{bodies_of(t), 0u}, 0u});
                 it != by.end() && it->first.first == bodies_of(t); ++it) {
                Impl::Tied& one = before[it->second];
                if (one.line == nullptr || one.tether.key != t.key) continue;
                const float off = apart_from(one.tether, t);
                if (was != nullptr && !(off < least)) continue;
                least = off;
                was = &one;
            }
        }
        Impl::Tied& to = next.emplace_back();
        if (was == nullptr) {
            to.tether = t;
            m_impl->tie(to);
            continue;
        }
        to.tether = t;
        std::swap(to.line, was->line);
        bool changed = t.length != was->tether.length;
        if (changed) to.line->set_length(t.length);
        for (u32 k = 0; k < 2; ++k) {
            if (t.ends[k].body == k_no_body) {
                if (t.ends[k].at == was->tether.ends[k].at) continue;
                to.line->send(k, to_jolt(t.ends[k].at));
                // (What slept on it is woken once that pulls.)
                if (to.line->apart(k) > t.length + k_tether_slip) m_impl->wake_ends(to);
            } else if (!(t.ends[k].local == was->tether.ends[k].local)) {
                to.line->set_local(k, to_jolt(t.ends[k].local));
                changed = true;
            }
        }
        if (changed) m_impl->wake_ends(to);
    }
    // (What hung asleep on one that is gone falls. What else holds it may have been given up for that one.)
    auto& let_go = m_impl->tethers_let_go;
    let_go.clear();
    for (Impl::Tied& t : before) {
        if (t.line == nullptr) continue;
        for (const Tether::End& e : t.tether.ends) {
            if (e.body != k_no_body) let_go.push_back(e.body);
        }
        m_impl->untie(t, true);
    }
    before.clear();
    if (!let_go.empty()) {
        std::sort(let_go.begin(), let_go.end());
        for (Impl::Tied& t : next) {
            for (const Tether::End& e : t.tether.ends) {
                if (t.line != nullptr && e.body != k_no_body && std::binary_search(let_go.begin(), let_go.end(), e.body)) t.line->anew();
            }
        }
    }
    std::swap(before, next);
}

usize PhysicsWorld::tether_count() const { return m_impl->tethers.size(); }

bool PhysicsWorld::contains(BodyId id) const {
    const JPH::BodyID b = from_id(id);
    return !b.IsInvalid() && m_impl->bodies_interface().IsAdded(b);
}

usize PhysicsWorld::size() const { return m_impl->bodies; }

std::optional<BodyState> PhysicsWorld::state(BodyId id) const {
    if (!contains(id)) return std::nullopt;
    const JPH::BodyInterface& bi = m_impl->bodies_interface();
    const JPH::BodyID b = from_id(id);
    BodyState s;
    JPH::RVec3 position;
    JPH::Quat rotation;
    bi.GetPositionAndRotation(b, position, rotation);
    s.position = from_jolt_r(position);
    s.rotation = from_jolt(rotation);
    s.linear_velocity = from_jolt(bi.GetLinearVelocity(b));
    s.angular_velocity = from_jolt(bi.GetAngularVelocity(b));
    s.active = bi.IsActive(b);
    return s;
}

std::optional<DVec3> PhysicsWorld::centre_of_mass(BodyId id) const {
    if (!contains(id)) return std::nullopt;
    return from_jolt_r(m_impl->bodies_interface().GetCenterOfMassPosition(from_id(id)));
}

std::optional<LocalBounds> PhysicsWorld::local_bounds(BodyId id) const {
    if (!contains(id)) return std::nullopt;
    const JPH::RefConst<JPH::Shape> shape = m_impl->bodies_interface().GetShape(from_id(id));
    if (shape == nullptr) return std::nullopt;
    // (Jolt's are around the centre of mass, which is this far from the body's position.)
    const JPH::AABox box = shape->GetLocalBounds();
    const JPH::Vec3 com = shape->GetCenterOfMass();
    LocalBounds out{from_jolt(box.mMin + com), from_jolt(box.mMax + com)};
    if (!finite(out.min) || !finite(out.max)) return std::nullopt;
    return out;
}

u64 PhysicsWorld::user(BodyId id) const {
    // (Without a lock: a ray's filter asks it with a body locked. Between steps.)
    const JPH::Body* b = m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(from_id(id));
    return b != nullptr ? b->GetUserData() : 0;
}

void PhysicsWorld::set_transform(BodyId id, const DVec3& position, const Quat& rotation) {
    if (!contains(id) || !finite(position) || !finite(rotation) || m_impl->is_character_body(from_id(id))) return;
    if (m_impl->ragdoll_bones.contains(id)) return; // (a bone alone would tear its joints: move_ragdoll)
    // (Put here now: a move it was sent on and has not begun is off.)
    if (const auto sent = m_impl->kinematic_sent.find(id); sent != m_impl->kinematic_sent.end()) {
        m_impl->kinematic_moves[sent->second].body = JPH::BodyID();
        m_impl->kinematic_sent.erase(sent);
    }
    m_impl->wake_around(from_id(id)); // a fixed body: what rested on it where it was
    m_impl->bodies_interface().SetPositionAndRotation(from_id(id), to_jolt(position), to_jolt(rotation),
                                                      JPH::EActivation::Activate);
    m_impl->wake_around(from_id(id)); // and what it now touches
    for (const Impl::Tied& t : m_impl->tethers) { // and what hangs from it
        if (t.line != nullptr && t.line->holds(from_id(id))) m_impl->wake_ends(t);
    }
    m_impl->snap(from_id(id)); // (drawn there at once: a teleport is not slid to)
    m_impl->note_ground(from_id(id));
}

void PhysicsWorld::set_velocity(BodyId id, const Vec3& linear, const Vec3& angular) {
    if (!contains(id) || !finite(linear) || !finite(angular) || m_impl->is_character_body(from_id(id))) return;
    m_impl->bodies_interface().SetLinearAndAngularVelocity(from_id(id), to_jolt(linear), to_jolt(angular));
}

void PhysicsWorld::rest(std::span<const std::vector<BodyId>> heaps) {
    if (heaps.empty()) return;
    const JPH::BodyLockInterface& locks = m_impl->system.GetBodyLockInterfaceNoLock();
    struct Heap {
        std::vector<JPH::BodyID> ids;
        std::vector<JPH::AABox> bounds;
        JPH::AABox all;
        bool stays = false; // awake
    };
    constexpr float k_near = 0.05f;
    std::vector<Heap> ours(heaps.size());
    std::unordered_map<BodyId, usize> heap_of;
    for (usize h = 0; h < heaps.size(); ++h) {
        for (const BodyId id : heaps[h]) {
            if (!contains(id) || m_impl->is_character_body(from_id(id)) || m_impl->ragdoll_bones.contains(id)) continue;
            const JPH::BodyLockRead lock(locks, from_id(id));
            if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) continue;
            JPH::AABox box = lock.GetBody().GetWorldSpaceBounds();
            box.ExpandBy(JPH::Vec3::sReplicate(k_near));
            ours[h].ids.push_back(from_id(id));
            ours[h].bounds.push_back(box);
            ours[h].all.Encapsulate(box);
            heap_of.emplace(id, h);
        }
    }
    // Kept awake by what is awake and in none, then by the heaps that are.
    const auto touched = [&](const JPH::AABox& box, std::vector<usize>& woken) {
        for (usize h = 0; h < ours.size(); ++h) {
            if (ours[h].stays || !ours[h].all.Overlaps(box)) continue;
            if (std::none_of(ours[h].bounds.begin(), ours[h].bounds.end(), [&](const JPH::AABox& b) { return b.Overlaps(box); })) continue;
            ours[h].stays = true;
            woken.push_back(h);
        }
    };
    std::vector<usize> woken;
    JPH::BodyIDVector active;
    m_impl->system.GetActiveBodies(JPH::EBodyType::RigidBody, active);
    for (const JPH::BodyID id : active) {
        if (heap_of.contains(to_id(id))) continue;
        const JPH::BodyLockRead lock(locks, id);
        if (lock.Succeeded()) touched(lock.GetBody().GetWorldSpaceBounds(), woken);
    }
    while (!woken.empty()) {
        const usize h = woken.back();
        woken.pop_back();
        for (const JPH::AABox& box : ours[h].bounds) touched(box, woken);
    }
    for (const Heap& h : ours) {
        if (!h.stays && !h.ids.empty()) m_impl->bodies_interface().DeactivateBodies(h.ids.data(), static_cast<int>(h.ids.size()));
    }
}

void PhysicsWorld::hold(std::span<const BodyId> bodies, bool held, bool awake) {
    JPH::BodyInterface& bodies_now = m_impl->bodies_interface();
    for (const BodyId id : bodies) {
        if (!contains(id) || m_impl->is_character_body(from_id(id)) || m_impl->ragdoll_bones.contains(id)) continue;
        if (bodies_now.GetMotionType(from_id(id)) != (held ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static)) continue;
        if (bodies_now.GetObjectLayer(from_id(id)) != layers::moving) continue; // (a fixed body stays one)
        bodies_now.SetMotionType(from_id(id), held ? JPH::EMotionType::Static : JPH::EMotionType::Dynamic,
                                 awake && !held ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    }
}

PhysicsWorld::HeldLook PhysicsWorld::look_at_held(std::span<const BodyId> bodies, const std::function<bool(BodyId)>& ours,
                                                  const std::function<bool(BodyId)>& wedged) const {
    const JPH::BodyLockInterface& locks = m_impl->system.GetBodyLockInterfaceNoLock();
    struct Held {
        BodyId id = k_no_body;
        JPH::AABox box;
        usize heap = 0; // (another of its heap; itself: the one it goes by)
        bool stands = false;
        bool busy = false; // (by its heap's one)
    };
    std::vector<Held> held;
    for (const BodyId id : bodies) {
        if (!contains(id)) continue;
        const JPH::BodyLockRead lock(locks, from_id(id));
        if (lock.Succeeded()) held.push_back({id, lock.GetBody().GetWorldSpaceBounds(), 0, wedged(id), false});
    }
    // (From the bottom up: what holds a piece up has been looked at.)
    std::sort(held.begin(), held.end(), [](const Held& a, const Held& b) {
        const float ya = a.box.GetCenter().GetY(), yb = b.box.GetCenter().GetY();
        return ya != yb ? ya < yb : a.id < b.id;
    });
    std::unordered_map<BodyId, usize> which;
    which.reserve(held.size());
    for (usize k = 0; k < held.size(); ++k) {
        held[k].heap = k;
        which.emplace(held[k].id, k);
    }
    const auto heap_of = [&held](usize k) {
        while (held[k].heap != k) k = held[k].heap = held[held[k].heap].heap;
        return k;
    };
    HeldLook out;
    for (usize at = 0; at < held.size(); ++at) {
        Held& h = held[at];
        JPH::AABox near = h.box;
        near.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> close;
        const JPH::SpecifiedBroadPhaseLayerFilter moving{JPH::BroadPhaseLayer(layers::moving)};
        m_impl->system.GetBroadPhaseQuery().CollideAABox(near, close, moving);
        bool carried = false;
        for (const JPH::BodyID other : close.mHits) {
            const BodyId id = to_id(other);
            if (id == h.id) continue;
            // Under it: lower, over the same ground (not beside it), and reaching up to it.
            const auto under = [&h](const JPH::AABox& b) {
                return b.GetCenter().GetY() < h.box.GetCenter().GetY() && b.mMax.GetY() > h.box.mMin.GetY() - 0.05f &&
                       b.mMin.GetX() < h.box.mMax.GetX() - 0.02f && b.mMax.GetX() > h.box.mMin.GetX() + 0.02f &&
                       b.mMin.GetZ() < h.box.mMax.GetZ() - 0.02f && b.mMax.GetZ() > h.box.mMin.GetZ() + 0.02f;
            };
            if (const auto known = which.find(id); known != which.end()) {
                const Held& o = held[known->second];
                h.stands = h.stands || (o.stands && under(o.box));
                const usize one = heap_of(at), two = heap_of(known->second);
                held[two].busy = held[one].busy || held[two].busy;
                held[one].heap = two;
                continue;
            }
            const JPH::BodyLockRead lock(locks, other);
            if (!lock.Succeeded()) continue;
            const bool below = under(lock.GetBody().GetWorldSpaceBounds());
            h.stands = h.stands || below;
            if (!lock.GetBody().IsActive()) continue;
            held[heap_of(at)].busy = true;
            carried = carried || (below && !ours(id));
        }
        // The ground: bounds say little of a hillside, so rays down through its middle and corners.
        const JPH::Vec3 centre = h.box.GetCenter(), half = h.box.GetExtent();
        for (int k = 0; k < 5 && !h.stands; ++k) {
            const float x = k == 0 ? 0.0f : (k % 2 == 0 ? 0.9f : -0.9f), z = k == 0 ? 0.0f : (k < 3 ? 0.9f : -0.9f);
            const JPH::RRayCast ray(JPH::RVec3(centre + JPH::Vec3(x * half.GetX(), half.GetY(), z * half.GetZ())), JPH::Vec3(0.0f, -2.0f * half.GetY() - 0.1f, 0.0f));
            JPH::RayCastResult hit;
            const JPH::SpecifiedBroadPhaseLayerFilter fixed{JPH::BroadPhaseLayer(layers::fixed)};
            h.stands = m_impl->system.GetNarrowPhaseQuery().CastRay(ray, hit, fixed);
        }
        if (carried) h.stands = false;
        if (!h.stands) {
            out.adrift.push_back(h.id);
            held[heap_of(at)].busy = true; // (it falls)
        }
    }
    for (usize k = 0; k < held.size(); ++k) {
        if (!held[heap_of(k)].busy) out.calm.push_back(held[k].id);
    }
    return out;
}

std::vector<BodyId> PhysicsWorld::clear_of(std::span<const BodyId> bodies, std::span<const BodyId> on) const {
    const JPH::BodyLockInterface& locks = m_impl->system.GetBodyLockInterfaceNoLock();
    const auto bounds = [&](BodyId id) {
        JPH::AABox box;
        if (!contains(id)) return box; // (empty: touches nothing)
        const JPH::BodyLockRead lock(locks, from_id(id));
        if (lock.Succeeded()) box = lock.GetBody().GetWorldSpaceBounds();
        return box;
    };
    std::vector<JPH::AABox> lower;
    lower.reserve(on.size());
    for (const BodyId id : on) {
        lower.push_back(bounds(id));
        lower.back().ExpandBy(JPH::Vec3::sReplicate(0.05f));
    }
    // (By their low x, so each is held against those it may reach only.)
    std::sort(lower.begin(), lower.end(), [](const JPH::AABox& a, const JPH::AABox& b) { return a.mMin.GetX() < b.mMin.GetX(); });
    float widest = 0.0f;
    for (const JPH::AABox& box : lower) widest = std::max(widest, box.GetSize().GetX());
    std::vector<BodyId> out;
    for (const BodyId id : bodies) {
        const JPH::AABox box = bounds(id);
        auto at = std::lower_bound(lower.begin(), lower.end(), box.mMin.GetX() - widest, [](const JPH::AABox& a, float x) { return a.mMin.GetX() < x; });
        bool clear = true;
        for (; clear && at != lower.end() && at->mMin.GetX() <= box.mMax.GetX(); ++at) {
            clear = !at->Overlaps(box) || at->GetCenter().GetY() >= box.GetCenter().GetY();
        }
        if (clear) out.push_back(id);
    }
    return out;
}

std::optional<std::array<DVec3, 3>> PhysicsWorld::rest_points(BodyId id) const {
    if (!contains(id)) return std::nullopt;
    const JPH::BodyLockRead lock(m_impl->system.GetBodyLockInterfaceNoLock(), from_id(id));
    if (!lock.Succeeded()) return std::nullopt;
    const JPH::Body& body = lock.GetBody();
    const JPH::Vec3 half = body.GetShape()->GetLocalBounds().GetExtent();
    const int least = half.GetLowestComponentIndex();
    const JPH::RVec3 centre = body.GetCenterOfMassPosition();
    JPH::RVec3 at[3] = {centre, centre, centre};
    for (int axis = 0, k = 1; axis < 3; ++axis) {
        if (axis == least) continue;
        JPH::Vec3 out = JPH::Vec3::sZero();
        out.SetComponent(static_cast<JPH::uint>(axis), half[static_cast<JPH::uint>(axis)]);
        at[k++] += body.GetRotation() * out;
    }
    std::array<DVec3, 3> out;
    for (usize i = 0; i < 3; ++i) out[i] = {static_cast<double>(at[i].GetX()), static_cast<double>(at[i].GetY()), static_cast<double>(at[i].GetZ())};
    return out;
}

void PhysicsWorld::add_impulse(BodyId id, const Vec3& impulse, const DVec3& point) {
    if (!contains(id) || !finite(impulse) || !finite(point) || m_impl->is_character_body(from_id(id))) return;
    JPH::BodyInterface& bodies = m_impl->bodies_interface();
    if (bodies.GetMotionType(from_id(id)) != JPH::EMotionType::Dynamic) return;
    bodies.AddImpulse(from_id(id), to_jolt(impulse), to_jolt(point));
}

void PhysicsWorld::move_kinematic(BodyId id, const DVec3& position, const Quat& rotation) {
    if (!contains(id) || !finite(position) || !finite(rotation) || m_impl->is_character_body(from_id(id))) return;
    if (m_impl->ragdoll_bones.contains(id)) return;
    if (m_impl->bodies_interface().GetMotionType(from_id(id)) != JPH::EMotionType::Kinematic) return;
    // (Moved by step(), at one speed over all the steps of its call: see there.)
    const Impl::KinematicMove move{from_id(id), position, rotation};
    const auto [sent, first] = m_impl->kinematic_sent.try_emplace(id, static_cast<u32>(m_impl->kinematic_moves.size()));
    if (first) {
        m_impl->kinematic_moves.push_back(move);
    } else {
        m_impl->kinematic_moves[sent->second] = move;
    }
}

namespace {
// Marks a ScaledShape made by rescale_kinematic (its inner shape: the one the body was made with).
constexpr JPH::uint64 k_rescaled_shape = 0x6769616e74726573ull; // "giantres"
} // namespace

bool PhysicsWorld::rescale_kinematic(BodyId id, Vec3 by) {
    if (!contains(id) || !finite(by) || m_impl->is_character_body(from_id(id))) return false;
    if (m_impl->ragdoll_bones.contains(id)) return false;
    JPH::BodyInterface& bodies = m_impl->bodies_interface();
    if (bodies.GetMotionType(from_id(id)) != JPH::EMotionType::Kinematic) return false;
    JPH::RefConst<JPH::Shape> base = bodies.GetShape(from_id(id));
    if (base == nullptr) return false;
    if (base->GetSubType() == JPH::EShapeSubType::Scaled && base->GetUserData() == k_rescaled_shape) {
        base = static_cast<const JPH::ScaledShape*>(base.GetPtr())->GetInnerShape();
    }
    const bool plain = std::fabs(by.x - 1.0f) < 1e-6f && std::fabs(by.y - 1.0f) < 1e-6f && std::fabs(by.z - 1.0f) < 1e-6f;
    JPH::RefConst<JPH::Shape> made = base;
    if (!plain) {
        const JPH::Vec3 scale = to_jolt(by);
        if (by.x == 0.0f || by.y == 0.0f || by.z == 0.0f || !base->IsValidScale(scale)) return false;
        JPH::Ref<JPH::Shape> scaled = new JPH::ScaledShape(base, scale);
        scaled->SetUserData(k_rescaled_shape);
        made = scaled;
    }
    // (Kinematic: no mass to bring in line.) What rested on it or now meets it is woken, over where
    // it was and where it now reaches: a shrink leaves nothing asleep in the air.
    const auto bounds = [&] {
        const JPH::BodyLockRead lock(m_impl->system.GetBodyLockInterfaceNoLock(), from_id(id));
        return lock.Succeeded() ? lock.GetBody().GetWorldSpaceBounds() : JPH::AABox();
    };
    JPH::AABox around = bounds();
    bodies.SetShape(from_id(id), made, false, JPH::EActivation::Activate);
    for (const Impl::Tied& t : m_impl->tethers) { // (its middle may have moved)
        if (t.line == nullptr) continue;
        for (u32 k = 0; k < 2; ++k) {
            if (t.tether.ends[k].body == id) t.line->set_local(k, to_jolt(t.tether.ends[k].local));
        }
    }
    around.Encapsulate(bounds());
    if (around.IsValid()) m_impl->wake_in(around);
    return true;
}

namespace {
// Calls in a row with room for another step before the step budget allows it.
constexpr u32 k_budget_rise = 8;
} // namespace

u32 PhysicsWorld::step(double seconds) {
    const auto start = std::chrono::steady_clock::now();
    m_moved.clear();
    m_hits.clear();
    m_squeezes.clear();
    m_impl->entries.clear();
    m_impl->in_water.clear();
    if (!std::isfinite(seconds) || seconds <= 0.0) {
        m_impl->last_step_ms = 0.0;
        return 0;
    }
    m_impl->carried += seconds;
    // Kinematic bodies sent somewhere go there at one speed over all of this call's steps (a
    // frame of two steps moves them half the way in each: what stands on one is carried evenly,
    // and a body sent every frame is where it was sent at each frame's end, however many steps
    // the frame ran). Those the last call got there and nobody sent again stand, before the
    // characters step.
    u32 steps = 0;
    // At most as many as the time budget holds at the last call's cost a step (at least one): a
    // heavy step (a city's pieces falling) slows the world down at once, rather than running four
    // a frame, making the frame longer and the next frame owe more.
    // The cost a step is smoothed, and the cap rises only after k_budget_rise calls in a row with
    // room for more (it falls at once): a cost hovering near a boundary does not flip the frame
    // between one step and two.
    u32 cap = m_impl->settings.max_steps_per_call;
    if (m_impl->settings.step_budget_ms > 0.0 && m_impl->per_step_ms > 0.0) {
        // (A frame long for other reasons keeps its steps: the budget is at least step_budget_share
        // of the time this call covers, so that only steps that are themselves most of a frame are
        // left out. A machine drawing a frame a second still runs its four cheap steps.)
        const double budget = std::max(m_impl->settings.step_budget_ms,
                                       static_cast<double>(m_impl->settings.step_budget_share) * seconds * 1000.0);
        const double fit = std::min(std::floor(budget / m_impl->per_step_ms), static_cast<double>(cap));
        const u32 fits = static_cast<u32>(std::max(fit, 1.0));
        if (m_impl->budget_cap == 0 || fits < m_impl->budget_cap) {
            m_impl->budget_cap = fits;
            m_impl->budget_room = 0;
        } else if (fits > m_impl->budget_cap && ++m_impl->budget_room >= k_budget_rise) {
            m_impl->budget_cap = std::min(m_impl->budget_cap + 1, cap);
            m_impl->budget_room = 0;
        } else if (fits == m_impl->budget_cap) {
            m_impl->budget_room = 0;
        }
        cap = std::min(cap, m_impl->budget_cap);
    }
    for (double left = m_impl->carried; left >= k_step_seconds && steps < cap; left -= k_step_seconds) {
        ++steps;
    }
    if (steps > 0) {
        for (const Impl::Tied& t : m_impl->tethers) {
            if (t.line != nullptr) t.line->call(static_cast<float>(steps * k_step_seconds));
        }
        JPH::BodyInterface& bodies = m_impl->bodies_interface();
        const auto kinematic = [&](JPH::BodyID body) {
            return bodies.IsAdded(body) && bodies.GetMotionType(body) == JPH::EMotionType::Kinematic;
        };
        for (const JPH::BodyID arrived : m_impl->kinematic_arrived) {
            const bool again = m_impl->kinematic_sent.contains(to_id(arrived));
            if (!again && kinematic(arrived)) bodies.SetLinearAndAngularVelocity(arrived, JPH::Vec3::sZero(), JPH::Vec3::sZero());
        }
        m_impl->kinematic_arrived.clear();
        for (const Impl::KinematicMove& m : m_impl->kinematic_moves) {
            if (m.body.IsInvalid() || !kinematic(m.body)) continue;
            m_impl->note_lowest(m.position.y);
            bodies.MoveKinematic(m.body, to_jolt(m.position), to_jolt(m.rotation), static_cast<float>(steps * k_step_seconds));
            m_impl->kinematic_arrived.push_back(m.body);
            if (const usize i = m.body.GetIndex(); i < m_impl->drawn_from.size()) { // (where it was sent: drawn there)
                m_impl->drawn_from[i].sent_id = to_id(m.body);
                m_impl->drawn_from[i].sent_step = m_impl->steps + steps;
            }
        }
        m_impl->kinematic_moves.clear();
        m_impl->kinematic_sent.clear();
    }
    u32 run = 0;
    while (m_impl->carried >= k_step_seconds) {
        if (run == cap) {
            // Too far behind: drop the rest (slow motion, not a spiral of death).
            const double left = std::floor(m_impl->carried / k_step_seconds);
            m_impl->dropped += static_cast<u32>(std::min(left, 1e9));
            m_impl->carried = std::fmod(m_impl->carried, k_step_seconds);
            break;
        }
        m_impl->carried -= k_step_seconds;
        // The last step this call runs: where what is awake was, to draw it on its way from there.
        const bool last = m_impl->carried < k_step_seconds || run + 1 == m_impl->settings.max_steps_per_call;
        if (last) m_impl->keep_before_step(m_impl->steps + run + 1);
        const usize step_entries = m_impl->entries.size();
        const usize step_in_water = m_impl->in_water.size();
        m_impl->float_bodies(static_cast<float>(k_step_seconds));
        // (This step's bodies in id order: found in the active list's. The characters follow, in id order.)
        std::sort(m_impl->entries.begin() + static_cast<std::ptrdiff_t>(step_entries), m_impl->entries.end(),
                  [](const WaterEntry& x, const WaterEntry& y) { return x.body < y.body; });
        std::sort(m_impl->in_water.begin() + static_cast<std::ptrdiff_t>(step_in_water), m_impl->in_water.end(),
                  [](const InWater& x, const InWater& y) { return x.body < y.body; });
        m_impl->swell_seconds += k_step_seconds;
        m_impl->part_those_passing();
        for (auto& [id, c] : m_impl->characters) {
            c.previous = from_jolt_r(c.body->GetPosition());
            if (!c.carrier.IsInvalid() || c.held) { // (not stepped: out of the water as far as it knows)
                c.swimming = false;
                c.water_depth = 0.0f;
                // (Held: not moved, so wet or not as it was: let go in the water, no splash. Carried:
                // as where it is carried, after the step.)
            }
            if (!c.carrier.IsInvalid() || c.held) c.along = c.held ? Vec3{} : c.velocity;
            if (!c.carrier.IsInvalid()) {
                c.jump_wait = 0.0f; // (carried after the step, below)
            } else if (!c.held) {
                // Its own speed down as it came (a fall or a jump's; not how a step down
                // stairs or a slope moved it, nor the ground it stands on going down: a
                // sinking raft, a lift), and across.
                float down = -c.vertical;
                if (c.body->GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround) {
                    down += c.body->GetGroundVelocity().GetY();
                }
                const float across = std::hypot(c.velocity.x, c.velocity.z);
                m_impl->step_character(c, static_cast<float>(k_step_seconds));
                const bool wet = c.water_depth > 0.0f;
                if (wet) {
                    m_impl->in_water.push_back({0, id, c.previous.y + static_cast<double>(c.water_depth)});
                }
                if (wet && !c.was_wet && std::isfinite(down) && down >= k_entry_speed &&
                    down - c.surface_fall >= k_entry_speed) {
                    // (Its depth was measured from where its feet were as the step began.)
                    WaterEntry& e = m_impl->entries.emplace_back();
                    e.character = id;
                    e.point = {c.previous.x, c.previous.y + static_cast<double>(c.water_depth), c.previous.z};
                    e.speed = down - c.surface_fall;
                    e.across = std::isfinite(across) ? across : 0.0f;
                    e.mass = c.desc.mass;
                    e.size = e.round = 2.0f * c.desc.radius;
                }
                c.was_wet = wet;
            } else {
                // A jump pressed while held still lasts only its fifth of a second.
                c.jump_wait = std::max(0.0f, c.jump_wait - static_cast<float>(k_step_seconds));
            }
        }
        m_impl->carry_along(static_cast<float>(k_step_seconds));
        m_impl->steady(static_cast<float>(k_step_seconds));
        m_impl->keep_middles();
        m_impl->let_ride();
        m_impl->woken.found.clear();
        m_impl->woken.listening = true;
        if (m_impl->step_alone()) m_impl->jobs.begin_alone(m_impl->system, m_impl->settings.alone_up_to);
        const auto began = std::chrono::steady_clock::now();
        const JPH::EPhysicsUpdateError error =
            m_impl->system.Update(static_cast<float>(k_step_seconds), 1, &m_impl->temp, &m_impl->jobs);
        m_impl->jobs.drain();
        if (m_impl->jobs.end_alone()) m_impl->alone_took(std::chrono::steady_clock::now() - began);
        m_impl->woken.listening = false;
        m_impl->keep_middles_woken();
        m_impl->end_ride();
        m_impl->take_along();
        m_impl->stop_gone_through();
        m_impl->stop_dolls();
        for (auto& [id, c] : m_impl->characters) {
            if (!c.carrier.IsInvalid()) {
                m_impl->carry(c);
                // (Carried into the water: wet as let go there, no splash then.)
                const JPH::RVec3 feet = c.body->GetPosition();
                c.was_wet = !m_impl->water_parts.empty() &&
                            m_impl->water_over(static_cast<double>(feet.GetX()), static_cast<double>(feet.GetZ()),
                                               static_cast<double>(feet.GetY()))
                                .has_value();
            }
        }
        m_impl->work_hinges(static_cast<float>(k_step_seconds));
        m_impl->hits.take(m_hits);
        m_impl->strike_fixed(static_cast<float>(k_step_seconds), m_hits);
        m_hits.insert(m_hits.end(), m_impl->bumps.begin(), m_impl->bumps.end());
        m_impl->bumps.clear();
        m_impl->squeeze_fixed(m_squeezes);
        m_impl->squeeze_loose(m_squeezes);
        if (error != JPH::EPhysicsUpdateError::None) {
            log_warning("physics", "a step ran short: too many body pairs or contacts");
        }
        ++run;
        // Awake in this step (one falling asleep in the last moved in it too).
        JPH::BodyIDVector active;
        m_impl->system.GetActiveBodies(JPH::EBodyType::RigidBody, active);
        for (const JPH::BodyID b : active) m_moved.push_back(to_id(b));
        if (last) m_impl->keep_woken(m_impl->steps + run, active);
        if (after_fixed_step) after_fixed_step();
        if (++m_impl->fall_look >= k_fall_look) {
            m_impl->fall_look = 0;
            m_impl->let_lie(active);
        }
    }
    m_impl->steps += run;
    std::sort(m_hits.begin(), m_hits.end(), [](const ContactHit& x, const ContactHit& y) {
        // (To the point: two of one pair may be as hard, and the workers find them in any order.)
        return std::tie(x.a, x.b, x.part_a, x.part_b, x.impulse, x.point.x, x.point.y, x.point.z) <
               std::tie(y.a, y.b, y.part_a, y.part_b, y.impulse, y.point.x, y.point.y, y.point.z);
    });
    std::sort(m_moved.begin(), m_moved.end()); // the same order every run
    m_moved.erase(std::unique(m_moved.begin(), m_moved.end()), m_moved.end());
    m_impl->last_step_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (run > 0) {
        const double now = m_impl->last_step_ms / run;
        m_impl->per_step_ms = m_impl->per_step_ms > 0.0 ? 0.7 * m_impl->per_step_ms + 0.3 * now : now;
    }
    return run;
}

void PhysicsWorld::set_striker(BodyId body, float mass, BodyId before) {
    if (!std::isfinite(mass) || mass <= 0.0f || !contains(body) ||
        m_impl->bodies_interface().GetMotionType(from_id(body)) != JPH::EMotionType::Kinematic) {
        m_impl->strikers.erase(body);
        return;
    }
    Impl::Striker& striker = m_impl->strikers[body];
    striker.mass = mass;
    if (before != k_no_body && before != body) {
        if (const auto it = m_impl->strikers.find(before); it != m_impl->strikers.end()) striker.touching = it->second.touching;
    }
}

bool PhysicsWorld::struck_by_strikers(BodyId body) const {
    return std::any_of(m_impl->strikers.begin(), m_impl->strikers.end(), [body](const auto& s) {
        return std::any_of(s.second.touching.begin(), s.second.touching.end(), [body](const auto& t) { return t.body == body; });
    });
}

void PhysicsWorld::retouch(BodyId was, BodyId now, std::span<const u32> parts) {
    for (auto& [id, s] : m_impl->strikers) {
        bool changed = false;
        for (auto& t : s.touching) {
            if (t.body != was || t.part >= parts.size() || parts[t.part] == ~0u) continue;
            t.body = now;
            t.part = parts[t.part];
            changed = true;
        }
        if (changed) std::sort(s.touching.begin(), s.touching.end(), [](const auto& x, const auto& y) { return std::tie(x.body, x.part) < std::tie(y.body, y.part); });
    }
}

void PhysicsWorld::set_part_of(BodyId body, u64 user) {
    if (user == 0 || !contains(body)) {
        m_impl->part_of_user.erase(body);
    } else {
        m_impl->part_of_user[body] = user;
    }
}

float distance_to_hull(std::span<const Vec3> corners, const Vec3& scale, const Vec3& from) {
    if (corners.empty()) return std::numeric_limits<float>::max();
    // (From the point itself: near it the numbers are small, and exact.)
    struct Corners {
        std::span<const Vec3> all;
        Vec3 scale, from;
        Vec3 at(usize i) const { return Vec3{all[i].x * scale.x, all[i].y * scale.y, all[i].z * scale.z} - from; }
        JPH::Vec3 GetSupport(JPH::Vec3Arg way) const {
            const Vec3 d{way.GetX(), way.GetY(), way.GetZ()};
            usize best = 0;
            float most = -std::numeric_limits<float>::max();
            for (usize i = 0; i < all.size(); ++i) {
                if (const float along = dot(at(i), d); along > most) {
                    most = along;
                    best = i;
                }
            }
            return to_jolt(at(best));
        }
    };
    const Corners hull{corners, scale, from};
    JPH::GJKClosestPoint gjk;
    JPH::Vec3 apart = to_jolt(hull.at(0)), on_hull, on_point;
    if (apart.IsNearZero()) return 0.0f;
    const float squared = gjk.GetClosestPoints(hull, JPH::PointConvexSupport{JPH::Vec3::sZero()}, 1e-4f, FLT_MAX, apart, on_hull, on_point);
    return squared < FLT_MAX ? std::sqrt(squared) : std::numeric_limits<float>::max();
}

float PhysicsWorld::mass(BodyId body) const {
    const JPH::Body* b = m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(from_id(body)); // (between steps)
    if (b == nullptr || !b->IsDynamic()) return 0.0f;
    const float inverse = b->GetMotionProperties()->GetInverseMass();
    return inverse > 0.0f ? 1.0f / inverse : 0.0f;
}

namespace {
struct AllBodies final : JPH::CollideShapeBodyCollector {
    std::vector<JPH::BodyID> found;
    void AddHit(const JPH::BodyID& id) override { found.push_back(id); }
};
} // namespace

bool PhysicsWorld::fixed_near(BodyId body, float reach, const std::function<bool(BodyId)>& wanted) const {
    const JPH::Body* b = m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(from_id(body));
    if (b == nullptr) return false;
    JPH::AABox box = b->GetWorldSpaceBounds();
    box.ExpandBy(JPH::Vec3::sReplicate(std::max(reach, 0.0f)));
    AllBodies all;
    m_impl->system.GetBroadPhaseQuery().CollideAABox(box, all, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::fixed)),
                                                     JPH::SpecifiedObjectLayerFilter(layers::fixed));
    return std::any_of(all.found.begin(), all.found.end(), [&](const JPH::BodyID& id) { return wanted(to_id(id)); });
}

std::vector<PhysicsWorld::Near> PhysicsWorld::dynamic_near(const DVec3& point, float radius, usize most,
                                                           const std::function<bool(BodyId)>& wanted) const {
    std::vector<Near> out;
    if (!finite(point) || !std::isfinite(radius) || !(radius > 0.0f)) return out;
    AllBodies all;
    m_impl->system.GetBroadPhaseQuery().CollideSphere(JPH::Vec3(to_jolt(point)), radius, all,
                                                      JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(layers::moving)),
                                                      JPH::SpecifiedObjectLayerFilter(layers::moving));
    const JPH::BodyLockInterfaceNoLock& look = m_impl->system.GetBodyLockInterfaceNoLock();
    for (const JPH::BodyID& id : all.found) {
        const JPH::Body* b = look.TryGetBody(id);
        if (b == nullptr || !b->IsDynamic() || b->IsSensor() || !wanted(to_id(id))) continue;
        const JPH::Vec3 way(b->GetCenterOfMassPosition() - to_jolt(point));
        const float distance = way.Length();
        if (!(distance < radius)) continue;
        const JPH::Vec3 away = distance > 1e-3f ? way / distance : JPH::Vec3::sAxisY();
        const JPH::Vec3 size = b->GetWorldSpaceBounds().GetSize();
        const JPH::Vec3 turned = away.Abs();
        const float area = turned.GetX() * size.GetY() * size.GetZ() + turned.GetY() * size.GetX() * size.GetZ() + turned.GetZ() * size.GetX() * size.GetY();
        out.push_back({to_id(id), distance, area, from_jolt(away), from_jolt_r(b->GetCenterOfMassPosition())});
    }
    const auto nearer = [](const Near& x, const Near& y) { return std::tie(x.distance, x.body) < std::tie(y.distance, y.body); };
    std::sort(out.begin(), out.end(), nearer);
    if (out.size() > most) out.resize(most);
    return out;
}

Ahead PhysicsWorld::pressed_ahead(BodyId body, float steps, usize& looks) const {
    Ahead out;
    const JPH::BodyLockInterfaceNoLock& look = m_impl->system.GetBodyLockInterfaceNoLock(); // (between steps)
    const JPH::Body* first = look.TryGetBody(from_id(body));
    if (first == nullptr || !first->IsDynamic() || !first->IsActive() || !std::isfinite(steps)) return out;
    const JPH::Vec3 v = first->GetLinearVelocity();
    const float speed = v.Length();
    out.velocity = from_jolt(v);
    const float inverse = first->GetMotionProperties()->GetInverseMass();
    out.mass = inverse > 0.0f ? 1.0f / inverse : 0.0f;
    if (!(speed > 1e-3f)) return out;
    const JPH::Vec3 way = v / speed;
    // (No further than it is itself: a shell's step may be a street.)
    const float reach = std::min(speed * steps * static_cast<float>(k_step_seconds), first->GetWorldSpaceBounds().GetSize().Length());
    JPH::CollideShapeSettings collide;
    collide.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    std::vector<JPH::BodyID> pushed{first->GetID()};
    std::vector<JPH::CollideShapeResult> hits;
    for (usize k = 0; k < pushed.size() && looks > 0; ++k, --looks) {
        const JPH::Body* by = look.TryGetBody(pushed[k]);
        if (by == nullptr) continue;
        struct Others final : JPH::BodyFilter {
            JPH::BodyID self;
            bool fixed = false;
            bool ShouldCollideLocked(const JPH::Body& b) const override {
                if (b.GetID() == self || b.IsSensor() || b.IsKinematic()) return false;
                return b.IsDynamic() || (fixed && !b.GetShape()->MustBeStatic());
            }
        } filter;
        filter.self = by->GetID();
        filter.fixed = k > 0;
        hits.clear();
        Impl::SomeHits some;
        some.hits = &hits;
        some.most = 2 * k_most_pushed;
        JPH::RMat44 on = by->GetCenterOfMassTransform();
        on.SetTranslation(on.GetTranslation() + way * reach);
        m_impl->system.GetNarrowPhaseQuery().CollideShape(by->GetShape(), JPH::Vec3::sOne(), on, collide, on.GetTranslation(), some, {}, {}, filter);
        std::sort(hits.begin(), hits.end(), [](const JPH::CollideShapeResult& x, const JPH::CollideShapeResult& y) {
            return std::tuple(x.mBodyID2, x.mSubShapeID2.GetValue()) < std::tuple(y.mBodyID2, y.mSubShapeID2.GetValue());
        });
        for (const JPH::CollideShapeResult& r : hits) {
            const JPH::Body* to = look.TryGetBody(r.mBodyID2);
            const float axis = r.mPenetrationAxis.Length();
            // (In its way, not under it or beside it.)
            if (to == nullptr || !(axis > 1e-6f) || r.mPenetrationAxis.Dot(way) < 0.5f * axis) continue;
            if (to->IsDynamic()) {
                if (pushed.size() >= k_most_pushed || std::find(pushed.begin(), pushed.end(), to->GetID()) != pushed.end()) continue;
                pushed.push_back(to->GetID());
                const float held = to->GetMotionProperties()->GetInverseMass();
                if (held > 0.0f) out.carried += 1.0f / held;
            } else {
                out.met.push_back({to_id(to->GetID()), part_of(*to, r.mSubShapeID2)});
            }
        }
    }
    std::sort(out.met.begin(), out.met.end(), [](const Ahead::Met& x, const Ahead::Met& y) { return std::tie(x.body, x.part) < std::tie(y.body, y.part); });
    out.met.erase(std::unique(out.met.begin(), out.met.end()), out.met.end());
    return out;
}

usize PhysicsWorld::strikers() const { return m_impl->strikers.size(); }

CharacterId PhysicsWorld::add_character(const CharacterDesc& desc) {
    if (!valid_character(desc)) return k_no_character;
    Impl::Character c;
    c.desc = desc;
    c.body = m_impl->make_character(desc, desc.position, {});
    c.previous = desc.position;
    if (c.body == nullptr || c.body->GetInnerBodyID().IsInvalid()) return k_no_character; // full
    m_impl->refresh(*c.body); // standing (or not) from the start
    const CharacterId id = m_impl->next_character++;
    m_impl->index_character(m_impl->characters.emplace(id, std::move(c)).first->second); // (where it is kept)
    return id;
}

void PhysicsWorld::remove_character(CharacterId id) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end()) return;
    m_impl->wake_in(it->second.body->GetShape()->GetWorldSpaceBounds(it->second.body->GetCenterOfMassTransform(),
                                                                      JPH::Vec3::sOne()));
    m_impl->character_bodies.erase(it->second.body->GetInnerBodyID().GetIndexAndSequenceNumber());
    m_impl->slipping -= Impl::may_slip(it->second) ? 1u : 0u;
    m_impl->characters.erase(it);
}

bool PhysicsWorld::reshape_character(CharacterId id, const CharacterDesc& as) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end()) return false;
    Impl::Character& c = it->second;
    CharacterDesc desc = as;
    desc.position = from_jolt_r(c.body->GetPosition());
    desc.user = c.desc.user;
    if (!valid_character(desc)) return false;
    JPH::Ref<JPH::CharacterVirtual> made =
        m_impl->make_character(desc, desc.position, from_jolt(c.body->GetLinearVelocity()));
    if (made == nullptr || made->GetInnerBodyID().IsInvalid()) return false; // full
    // (What rested on it or leant against it wakes: it may be smaller now.)
    m_impl->wake_in(c.body->GetShape()->GetWorldSpaceBounds(c.body->GetCenterOfMassTransform(), JPH::Vec3::sOne()));
    m_impl->character_bodies.erase(c.body->GetInnerBodyID().GetIndexAndSequenceNumber());
    c.body = made;
    c.desc = desc;
    c.room = nullptr; // (clear_at's shape: made again at its new size)
    // (Made again while calm still, as one growing is: no faster than before the first, or each
    // push out would be the next one's own speed.)
    const JPH::Vec3 carried = c.body->GetGroundVelocity(); // (over what it stands on, as the clamp is)
    const float moving = std::hypot(c.velocity.x - carried.GetX(), c.velocity.z - carried.GetZ());
    c.calm_speed = c.calm > 0.0f ? std::min(c.calm_speed, moving) : moving;
    c.calm = 0.5f;
    c.climbing = false;
    c.mantling = false;
    m_impl->index_character(c);
    m_impl->refresh(*c.body);
    return true;
}

bool PhysicsWorld::contains_character(CharacterId id) const { return m_impl->characters.count(id) != 0; }

void PhysicsWorld::set_character_input(CharacterId id, const CharacterInput& input) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !valid_input(input)) return;
    const bool was = Impl::may_slip(it->second);
    it->second.input = input;
    m_impl->slipping += (Impl::may_slip(it->second) ? 1u : 0u) - (was ? 1u : 0u); // (unsigned: wraps back)
}

void PhysicsWorld::jump(CharacterId id, float speed) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !std::isfinite(speed) || speed <= 0.0f) return;
    it->second.jump_speed = std::min(speed, k_max_character_speed);
    it->second.jump_wait = k_jump_wait;
}

void PhysicsWorld::set_character_position(CharacterId id, const DVec3& position) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !finite(position)) return;
    it->second.body->SetPosition(to_jolt(position));
    it->second.previous = position;
    it->second.drawn = false; // (drawn there at once, nothing eased)
    it->second.body->SetLinearVelocity(JPH::Vec3::sZero());
    it->second.velocity = {};
    it->second.along = {};
    it->second.vertical = 0.0f;
    it->second.jump_wait = 0.0f;
    it->second.climbing = false;
    it->second.mantling = false;
    it->second.carrier = JPH::BodyID();
    m_impl->refresh(*it->second.body, &it->second);
}

void PhysicsWorld::set_character_velocity(CharacterId id, const Vec3& velocity) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !std::isfinite(velocity.x) || !std::isfinite(velocity.y) ||
        !std::isfinite(velocity.z))
        return;
    // (Scaled down first: a huge but finite speed has no finite length.)
    const float big = std::max({std::fabs(velocity.x), std::fabs(velocity.y), std::fabs(velocity.z)});
    JPH::Vec3 v = to_jolt(big > k_max_character_speed ? velocity * (k_max_character_speed / big) : velocity);
    const float speed = v.Length();
    if (speed > k_max_character_speed) v *= k_max_character_speed / speed;
    Impl::Character& c = it->second;
    c.body->SetLinearVelocity(v);
    c.velocity = from_jolt(v);
    // The speed up it is given: on the ground, what it moved up by (a step,
    // a slope) is not a jump, so no more than the ground's own.
    float vertical = v.GetY();
    if (c.body->GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround) {
        c.body->UpdateGroundVelocity();
        vertical = std::min(vertical, c.body->GetGroundVelocity().GetY());
    }
    c.vertical = vertical;
}

bool PhysicsWorld::take_hold(CharacterId id, const Vec3& wall_normal) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !it->second.carrier.IsInvalid()) return false;
    Impl::Character& c = it->second;
    JPH::Vec3 flat(wall_normal.x, 0.0f, wall_normal.z);
    if (!std::isfinite(flat.GetX()) || !std::isfinite(flat.GetZ()) || flat.LengthSq() < 1e-4f) return false;
    flat = flat.Normalized();
    const float steep = std::cos(JPH::DegreesToRadians(c.desc.max_slope_degrees));
    const JPH::RVec3 chest = c.body->GetPosition() + JPH::Vec3::sAxisY() * (0.5f * c.desc.height);
    const std::optional<Impl::Hit> wall = m_impl->look(chest, -flat, c.desc.radius + 0.35f);
    if (!wall || wall->dynamic || std::fabs(wall->normal.y) >= steep) return false;
    JPH::Vec3 met(wall->normal.x, 0.0f, wall->normal.z);
    if (met.LengthSq() < 1e-4f || met.Normalized().Dot(flat) < 0.5f) return false; // (another face)
    c.climbing = true;
    c.mantling = false;
    c.wall = wall->body;
    c.wall_normal = from_jolt(met.Normalized());
    return true;
}

bool PhysicsWorld::carry_character(CharacterId id, BodyId carrier) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || !contains(carrier) || m_impl->is_character_body(from_id(carrier))) return false;
    const JPH::BodyLockRead lock(m_impl->system.GetBodyLockInterface(), from_id(carrier));
    if (!lock.Succeeded()) return false;
    Impl::Character& c = it->second;
    c.carrier = from_id(carrier);
    c.carry_at = from_jolt_r(lock.GetBody().GetWorldTransform().Inversed() * c.body->GetPosition());
    c.climbing = false;
    c.mantling = false;
    return true;
}

void PhysicsWorld::release_character(CharacterId id) {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end() || it->second.carrier.IsInvalid()) return;
    it->second.carrier = JPH::BodyID();
    m_impl->refresh(*it->second.body, &it->second); // falls on as it was carried (its speed kept)
}

void PhysicsWorld::hold_character(CharacterId id, bool held) {
    const auto it = m_impl->characters.find(id);
    if (it != m_impl->characters.end()) it->second.held = held;
}

double PhysicsWorld::step_fraction() const { return std::clamp(m_impl->carried / k_step_seconds, 0.0, 1.0); }

std::optional<DrawnPose> PhysicsWorld::drawn(BodyId id) const {
    if (id == k_no_body) return std::nullopt;
    const JPH::BodyID jid = from_id(id);
    const JPH::Body* b = m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(jid);
    if (b == nullptr || to_id(b->GetID()) != id || !b->IsInBroadPhase()) return std::nullopt;
    const JPH::RVec3 now = b->GetPosition();
    const JPH::Quat turn = b->GetRotation();
    DrawnPose out{from_jolt_r(now), from_jolt(turn), true};
    if (m_impl->steps == 0) return out;
    const usize i = jid.GetIndex();
    if (i >= m_impl->drawn_from.size() || m_impl->drawn_from[i].id != id || m_impl->drawn_from[i].step != m_impl->steps) return out;
    const JPH::RVec3 was = to_jolt(m_impl->drawn_from[i].position);
    const Quat& r = m_impl->drawn_from[i].rotation;
    const JPH::Quat was_turn(r.x, r.y, r.z, r.w); // (as kept: not made unit again)
    if (was == now && was_turn == turn) return out;
    out.still = false;
    const double f = step_fraction();
    const DVec3 from = from_jolt_r(was);
    out.position = from + (out.position - from) * f;
    // The short way round, at an even speed (slerp; nearly the same turn: a plain blend).
    JPH::Quat a = was_turn;
    JPH::Quat c = turn;
    float cosine = a.Dot(c);
    if (cosine < 0.0f) {
        c = -c;
        cosine = -cosine;
    }
    const float t = static_cast<float>(f);
    JPH::Quat q;
    if (cosine > 0.9995f) {
        q = (a * (1.0f - t) + c * t).Normalized();
    } else {
        const float angle = std::acos(std::min(cosine, 1.0f));
        const float s = std::sin(angle);
        q = (a * (std::sin((1.0f - t) * angle) / s) + c * (std::sin(t * angle) / s)).Normalized();
    }
    out.rotation = from_jolt(q);
    return out;
}

std::optional<DVec3> PhysicsWorld::character_drawn(CharacterId id) const {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end()) return std::nullopt;
    Impl::Character& ch = it->second;
    const JPH::CharacterVirtual& c = *ch.body;
    const DVec3 now = from_jolt_r(c.GetPosition());
    const double f = step_fraction();
    const DVec3 between = ch.previous + (now - ch.previous) * f;
    // What it rides: carried, else what it pulls itself onto or climbs, else what it stands on
    // (on the ground or sliding: not a wall it only touches). Held: none.
    JPH::BodyID on;
    if (!ch.held) {
        const JPH::CharacterVirtual::EGroundState g = c.GetGroundState();
        if (!ch.carrier.IsInvalid()) on = ch.carrier;
        else if (ch.mantling) on = ch.mantle_on;
        else if (ch.climbing) on = ch.wall;
        else if (g == JPH::CharacterVirtual::EGroundState::OnGround || g == JPH::CharacterVirtual::EGroundState::OnSteepGround) on = c.GetGroundBodyID();
    }
    const JPH::Body* b = on.IsInvalid() ? nullptr : m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(on);
    if (b == nullptr || b->IsStatic() || !b->IsInBroadPhase()) on = JPH::BodyID();
    DVec3 target = between;
    if (!on.IsInvalid()) {
        // Where it is now, where it was as the last step began (kept for it, or it did not move),
        // and where it is drawn this frame.
        const JPH::RVec3 at = b->GetPosition();
        const JPH::Quat turn = b->GetRotation();
        JPH::RVec3 was = at;
        JPH::Quat was_turn = turn;
        const BodyId body = to_id(on);
        const usize i = on.GetIndex();
        const Impl::Before* kept = i < m_impl->drawn_from.size() ? &m_impl->drawn_from[i] : nullptr;
        if (kept != nullptr && kept->id == body && kept->step == m_impl->steps) {
            was = to_jolt(kept->position);
            was_turn = JPH::Quat(kept->rotation.x, kept->rotation.y, kept->rotation.z, kept->rotation.w);
        }
        JPH::RVec3 shown = at;
        JPH::Quat shown_turn = turn;
        if (m_impl->is_character_body(on)) {
            // Another character's: drawn as that one is, between steps (not turned).
            for (const auto& [other_id, other] : m_impl->characters) {
                if (other.body->GetInnerBodyID() != on) continue;
                const DVec3 o_now = from_jolt_r(other.body->GetPosition());
                shown = at + to_jolt(other.previous + (o_now - other.previous) * f - o_now);
                break;
            }
        } else if (const auto sent = b->IsKinematic() ? m_impl->kinematic_sent.find(body) : m_impl->kinematic_sent.end();
                   sent != m_impl->kinematic_sent.end() && !m_impl->kinematic_moves[sent->second].body.IsInvalid()) {
            // Sent and not moved there yet (no step since): where it was sent, as its animation draws it.
            shown = to_jolt(m_impl->kinematic_moves[sent->second].position);
            shown_turn = to_jolt(m_impl->kinematic_moves[sent->second].rotation);
        } else if (!(b->IsKinematic() && kept != nullptr && kept->sent_id == body && kept->sent_step == m_impl->steps)) {
            // Moved by the steps alone (falling, pushed, a speed given): drawn between them, as drawn() has it.
            if (const std::optional<DrawnPose> d = drawn(body)) {
                shown = to_jolt(d->position);
                shown_turn = to_jolt(d->rotation);
            }
        } // (else moved where it was last sent: there now, as drawn)
        // Its place on it then and now, blended, put where it is drawn.
        const JPH::Vec3 then_on = was_turn.Conjugated() * JPH::Vec3(to_jolt(ch.previous) - was);
        const JPH::Vec3 now_on = turn.Conjugated() * JPH::Vec3(to_jolt(now) - at);
        const JPH::Vec3 on_it = then_on + (now_on - then_on) * static_cast<float>(f);
        const DVec3 riding = from_jolt_r(shown + JPH::RVec3(shown_turn * on_it));
        if (finite(riding)) target = riding;
    }
    // Getting on or off (or onto another ride): the gap from where it was drawn eased out, not
    // jumped (a jump off a fast lift, let go from a hand); a gap of a metre or more is a move.
    const double clock = static_cast<double>(m_impl->steps) * k_step_seconds + m_impl->carried;
    if (!ch.drawn) {
        ch.drawn_gap = {};
    } else if (on != ch.drawn_on) {
        ch.drawn_gap = ch.drawn_at - target;
        ch.drawn_flip = clock;
        if (!(length(ch.drawn_gap) < 1.0)) ch.drawn_gap = {};
    }
    const double fade = std::clamp(1.0 - (clock - ch.drawn_flip) / k_ride_ease, 0.0, 1.0);
    const DVec3 out = target + ch.drawn_gap * fade;
    ch.drawn = true;
    ch.drawn_on = on;
    ch.drawn_at = out;
    return out;
}

std::optional<CharacterDesc> PhysicsWorld::character_desc(CharacterId id) const {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end()) return std::nullopt;
    return it->second.desc;
}

std::optional<CharacterState> PhysicsWorld::character_state(CharacterId id) const {
    const auto it = m_impl->characters.find(id);
    if (it == m_impl->characters.end()) return std::nullopt;
    const JPH::CharacterVirtual& c = *it->second.body;
    CharacterState s;
    s.position = from_jolt_r(c.GetPosition());
    s.previous = it->second.previous;
    s.held = it->second.held;
    s.velocity = it->second.velocity;
    s.on_ground = c.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround;
    s.on_steep = c.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnSteepGround;
    if (c.IsSupported()) s.ground_normal = from_jolt(c.GetGroundNormal());
    if (c.GetGroundState() != JPH::CharacterVirtual::EGroundState::InAir) {
        s.ground = to_id(c.GetGroundBodyID());
        const JPH::Body* g = m_impl->system.GetBodyLockInterfaceNoLock().TryGetBody(c.GetGroundBodyID());
        s.ground_moving = g != nullptr && !g->IsStatic();
    }
    const Impl::Character& ch = it->second;
    s.climbing = ch.climbing || ch.mantling;
    s.mantling = ch.mantling;
    if (ch.climbing || ch.mantling) {
        s.wall = to_id(ch.wall);
        s.wall_normal = ch.wall_normal;
    }
    if (!ch.carrier.IsInvalid()) s.carrier = to_id(ch.carrier);
    s.swimming = ch.swimming;
    s.water_depth = ch.water_depth;
    return s;
}

BodyId PhysicsWorld::character_body(CharacterId id) const {
    const auto it = m_impl->characters.find(id);
    return it == m_impl->characters.end() ? k_no_body : to_id(it->second.body->GetInnerBodyID());
}

usize PhysicsWorld::characters() const { return m_impl->characters.size(); }

void PhysicsWorld::set_water(std::span<const world::Water> water, bool wake) {
    if (wake) m_impl->wake_in_water(); // where it was (gone or lowered: what floated falls)
    m_impl->set_water(water);
    if (wake) m_impl->wake_in_water(); // and where it is
}

void PhysicsWorld::set_water_levels(std::span<const world::Water> water, usize changed, bool wake) {
    if (water.size() != m_impl->water.size() || changed >= water.size()) {
        set_water(water);
        return;
    }
    const bool moving = m_impl->moving_water.on;
    if (wake) m_impl->wake_in_water(changed);
    m_impl->set_water(water);
    m_impl->moving_water.on = moving; // (the same bodies: the window is still one of them)
    if (wake) m_impl->wake_in_water(changed);
}

void PhysicsWorld::set_giant_waves(std::span<const world::Water> water) {
    m_impl->any_giants = false;
    for (usize i = 0; i < m_impl->water.size() && i < water.size(); ++i) {
        m_impl->water[i].giants = water[i].giants;
        m_impl->any_giants = m_impl->any_giants || !water[i].giants.empty();
    }
    m_impl->giants.clear();
    m_impl->giants_at = std::numeric_limits<double>::quiet_NaN();
    m_impl->move_giants();
}

void PhysicsWorld::set_moving_water(const MovingWater* window) { m_impl->set_moving(window); }

bool PhysicsWorld::has_moving_water() const { return m_impl->moving_water.on; }

void PhysicsWorld::wake_in_water() { m_impl->wake_in_water(); }

std::span<const world::Water> PhysicsWorld::water() const { return m_impl->water; }

void PhysicsWorld::set_water_obstacles(std::span<const world::WaterObstacle> obstacles) {
    m_impl->obstacles.clear();
    m_impl->obstacles_given.clear();
    for (const world::WaterObstacle& o : obstacles) {
        if (m_impl->obstacles.size() >= k_most_water_obstacles) break;
        if (!std::isfinite(o.x) || !std::isfinite(o.z) || !std::isfinite(o.level) || !std::isfinite(o.radius) ||
            !(o.radius > 0.0f) || !std::isfinite(o.flow_x) || !std::isfinite(o.flow_z) || !std::isfinite(o.covered)) {
            continue;
        }
        Impl::Obstacle ob;
        ob.o = o;
        world::obstacle_bounds(o, ob.x0, ob.z0, ob.x1, ob.z1);
        m_impl->obstacles.push_back(ob);
        m_impl->obstacles_given.push_back(o);
    }
}

std::span<const world::WaterObstacle> PhysicsWorld::water_obstacles() const { return m_impl->obstacles_given; }

void PhysicsWorld::set_swell(const world::Swell& swell, double seconds) {
    m_impl->swell = swell;
    // Its clock where the steps are: the time not yet stepped is still to come.
    m_impl->swell_seconds = (std::isfinite(seconds) ? seconds : 0.0) - m_impl->carried;
    m_impl->move_giants();
    // Risen by a quarter metre since the sleepers were last woken (from
    // none: at once): woken where it now reaches, so they float or bob.
    const double reach = m_impl->swell_reach();
    if (reach > m_impl->woken_reach + (m_impl->woken_reach > 0.0 ? 0.25 : 0.0)) {
        m_impl->wake_in_water();
        m_impl->woken_reach = reach;
    } else if (reach < m_impl->woken_reach) {
        m_impl->woken_reach = reach; // (fallen: what it left falls, awake as it rides)
    }
}

void PhysicsWorld::set_tide(double metres) {
    m_impl->tide = std::isfinite(metres) ? std::clamp(metres, -0.5 * static_cast<double>(world::k_most_tide), 0.5 * static_cast<double>(world::k_most_tide)) : 0.0;
    if (!m_impl->any_tidal || std::fabs(m_impl->tide - m_impl->woken_tide) < 0.05) return;
    m_impl->wake_tide(m_impl->woken_tide, m_impl->tide);
    m_impl->woken_tide = m_impl->tide;
}

double PhysicsWorld::tide() const { return m_impl->tide; }

void PhysicsWorld::set_water_ripples(std::span<const BodyRipple> given) {
    std::vector<BodyRipple>& ripples = m_impl->ripples;
    ripples.clear();
    for (const BodyRipple& r : given) {
        if (r.body == k_no_body || !std::isfinite(r.height) || !std::isfinite(r.slope_x) || !std::isfinite(r.slope_z)) continue;
        ripples.push_back(r);
    }
    std::sort(ripples.begin(), ripples.end(), [](const BodyRipple& a, const BodyRipple& b) { return a.body < b.body; });
    for (const BodyRipple& r : ripples) {
        if (std::fabs(r.height) < 0.01f && std::hypot(r.slope_x, r.slope_z) < 0.02f) continue;
        const JPH::BodyID id = from_id(r.body);
        if (!m_impl->bodies_interface().IsAdded(id) || m_impl->bodies_interface().IsActive(id)) continue;
        if (m_impl->bodies_interface().GetMotionType(id) == JPH::EMotionType::Dynamic) m_impl->bodies_interface().ActivateBody(id);
    }
}

const world::Swell& PhysicsWorld::swell() const { return m_impl->swell; }

double PhysicsWorld::swell_seconds() const { return m_impl->swell_seconds; }

bool PhysicsWorld::water_reaches(const DVec3& point, double level) const {
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) || !std::isfinite(level)) {
        return false;
    }
    if (!(point.y < level)) return true; // over it: nothing between
    return !m_impl->roofed(to_jolt(point), level, 0.0f);
}

const std::vector<WaterEntry>& PhysicsWorld::water_entries() const { return m_impl->entries; }

const std::vector<InWater>& PhysicsWorld::in_water() const { return m_impl->in_water; }

std::optional<world::WaterHere> PhysicsWorld::water_at(double x, double z) const {
    // (Its own scratch, kept: the stepping thread's is not this one's.)
    return m_impl->water_over(x, z, -std::numeric_limits<double>::infinity(), m_impl->water_asked);
}

bool PhysicsWorld::is_character_body(BodyId id) const {
    return id != k_no_body && m_impl->is_character_body(from_id(id));
}

bool PhysicsWorld::is_dynamic(BodyId id) const { return contains(id) && m_impl->bodies_interface().GetMotionType(from_id(id)) == JPH::EMotionType::Dynamic; }

std::optional<RayHit> PhysicsWorld::raycast(const DVec3& origin, const Vec3& direction, double max_distance) const {
    return raycast(origin, direction, max_distance, RayFilter{});
}

std::optional<RayHit> PhysicsWorld::raycast(const DVec3& origin, const Vec3& direction, double max_distance,
                                            const RayFilter& filter) const {
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!finite(origin) || !finite(direction) || length < 1e-9f || !std::isfinite(max_distance) ||
        max_distance <= 0.0) {
        return std::nullopt;
    }
    const float reach = static_cast<float>(max_distance) / length;
    const JPH::RRayCast ray(to_jolt(origin), to_jolt(direction) * reach);
    JPH::RayCastResult result;
    struct Filter final : JPH::BodyFilter {
        const RayFilter* f = nullptr;
        bool ShouldCollideLocked(const JPH::Body& body) const override {
            if ((f->fixed_only && !body.IsStatic()) || (f->no_dynamic && body.IsDynamic())) return false;
            if (f->body != k_no_body && to_id(body.GetID()) != f->body) return false;
            return !f->accept || f->accept(to_id(body.GetID()), body.GetUserData());
        }
    } body_filter;
    body_filter.f = &filter;
    // One part of a compound: its shape, held while the ray goes (the
    // filter is asked about each part with the id leading to it).
    JPH::RefConst<JPH::Shape> root;
    if (filter.body != k_no_body && filter.part) {
        if (!contains(filter.body)) return std::nullopt;
        const JPH::BodyLockRead lock(m_impl->system.GetBodyLockInterface(), from_id(filter.body));
        if (lock.Succeeded() && lock.GetBody().GetShape()->GetType() == JPH::EShapeType::Compound) {
            root = lock.GetBody().GetShape();
        }
    }
    if (root != nullptr) {
        struct PartFilter final : JPH::ShapeFilter {
            using JPH::ShapeFilter::ShouldCollide;
            const JPH::CompoundShape* compound = nullptr;
            u32 part = 0;
            bool ShouldCollide(const JPH::Shape* shape, const JPH::SubShapeID& id) const override {
                if (shape == compound) return true;
                JPH::SubShapeID rest;
                return compound->GetSubShapeIndexFromID(id, rest) == part;
            }
        } part_filter;
        part_filter.compound = static_cast<const JPH::CompoundShape*>(root.GetPtr());
        part_filter.part = *filter.part;
        JPH::RayCastSettings settings;
        if (filter.surfaces_only) {
            settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);
            settings.mTreatConvexAsSolid = false;
        }
        JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> closest;
        m_impl->system.GetNarrowPhaseQuery().CastRay(ray, settings, closest, {}, {}, body_filter, part_filter);
        if (!closest.HadHit()) return std::nullopt;
        result = closest.mHit;
    } else if (filter.surfaces_only) {
        JPH::RayCastSettings settings;
        settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);
        settings.mTreatConvexAsSolid = false;
        JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> closest;
        if (filter.fixed_only) {
            const JPH::SpecifiedBroadPhaseLayerFilter broad{JPH::BroadPhaseLayer(layers::fixed)};
            m_impl->system.GetNarrowPhaseQuery().CastRay(ray, settings, closest, broad, {}, body_filter);
        } else {
            m_impl->system.GetNarrowPhaseQuery().CastRay(ray, settings, closest, {}, {}, body_filter);
        }
        if (!closest.HadHit()) return std::nullopt;
        result = closest.mHit;
    } else if (filter.fixed_only) {
        // (Only the fixed tree is walked: nothing that moves is looked at or locked.)
        const JPH::SpecifiedBroadPhaseLayerFilter broad{JPH::BroadPhaseLayer(layers::fixed)};
        if (!m_impl->system.GetNarrowPhaseQuery().CastRay(ray, result, broad, {}, body_filter)) return std::nullopt;
    } else if (!m_impl->system.GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, body_filter)) {
        return std::nullopt;
    }
    RayHit hit;
    hit.body = to_id(result.mBodyID);
    hit.distance = static_cast<double>(result.mFraction) * max_distance;
    const JPH::RVec3 point = ray.GetPointOnRay(result.mFraction);
    hit.point = from_jolt_r(point);
    const JPH::BodyLockInterface& locks = m_impl->system.GetBodyLockInterface();
    const JPH::BodyLockRead lock(locks, result.mBodyID);
    if (lock.Succeeded()) {
        const JPH::Body& body = lock.GetBody();
        hit.user = body.GetUserData();
        hit.normal = from_jolt(body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point));
        hit.part = part_of(body, result.mSubShapeID2);
    }
    return hit;
}

PhysicsStats PhysicsWorld::stats() const {
    PhysicsStats s;
    s.bodies = m_impl->bodies;
    s.characters = static_cast<u32>(m_impl->characters.size());
    // Characters' bodies never sleep: left out, so a world at rest reads 0.
    const u32 active = m_impl->system.GetNumActiveBodies(JPH::EBodyType::RigidBody);
    s.active = active - std::min(active, s.characters);
    s.steps = m_impl->steps;
    s.alone_steps = m_impl->alone_steps;
    s.dropped = m_impl->dropped;
    s.last_step_ms = m_impl->last_step_ms;
    s.fallen = m_impl->fallen;
    return s;
}

std::optional<double> PhysicsWorld::fall_floor() const { return m_impl->fall_floor(); }

} // namespace giant::sim
