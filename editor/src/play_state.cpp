#include "play_state.h"

#include "walker_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

using platform::InputEvent;
using platform::Key;

constexpr float k_degrees_per_point = 0.15f;
constexpr float k_degrees_to_radians = 0.017453292f;
// How fast the eyes catch up a step up (1/s).
constexpr double k_eye_ease = 14.0;

} // namespace

PlayState::PlayState(PhysicsState& physics, const PlayerSettings& settings) : m_physics(physics), m_settings(settings) {}

DVec3 PlayState::spawn_at(const DVec3& eye) const {
    // (Not on itself: a player put down again, having travelled, may stand under the point already.)
    sim::PhysicsWorld::RayFilter filter;
    filter.accept = [own = m_physics.world().character_body(m_player)](sim::BodyId body, u64) { return body != own; };
    const auto hit = m_physics.world().raycast(eye, {0.0f, -1.0f, 0.0f}, 1000.0, filter);
    return hit ? hit->point + DVec3(0.0, 0.02, 0.0) : eye - DVec3(0.0, static_cast<double>(m_settings.eye_height), 0.0);
}

bool PlayState::placing_waits(const world::Scene& scene, const DVec3& eye) const {
    return m_physics.bodies().entities_waiting() || m_physics.bodies().ground_waiting(scene.terrain, eye) ||
           m_physics.forest().waiting(); // trunks made later could stand inside the player
}

DVec3 PlayState::place_eye(const world::Scene& scene, DVec3 eye) const {
    // A view under the ground with nothing under it to stand on (one never set for this world, as a
    // game's first is): stood on the ground over it, not left to fall. (A cellar's floor under it is stood on.)
    const auto ground = scene.terrain.height_at(eye.x, eye.z);
    if (ground && eye.y < *ground && !m_physics.world().raycast(eye, {0.0f, -1.0f, 0.0f}, 1000.0))
        eye.y = *ground + static_cast<double>(m_settings.eye_height);
    return eye;
}

DVec3 PlayState::eye_at_start(const world::Scene& scene, const DVec3& view) const {
    return spawn_at(place_eye(scene, view)) + DVec3(0.0, static_cast<double>(m_settings.eye_height), 0.0);
}

bool PlayState::start(world::Scene& scene, EditorCamera& camera, u64 scene_generation, const SavedPlayer* at) {
    if (playing()) return true;
    m_physics.catch_up(scene); // a frame's share: never a stall
    sim::CharacterDesc desc = m_settings.body;
    m_place_eye = at != nullptr ? at->feet + DVec3(0.0, static_cast<double>(m_settings.eye_height), 0.0) : place_eye(scene, camera.position);
    desc.position = at != nullptr ? at->feet : spawn_at(m_place_eye);
    m_player = m_physics.world().add_character(desc);
    if (m_player == sim::k_no_character) return false;
    ++m_plays;
    if (begun) begun();
    m_shake = m_shake_coming = 0.0f;
    m_generation = scene_generation;
    m_saved_camera = at != nullptr ? at->returns_to : camera;
    m_was_simulating = at != nullptr ? at->was_simulating : m_physics.simulating();
    if (at != nullptr) {
        m_start = *at;
    } else {
        m_start.reset();
    }
    m_physics.set_simulating(true);
    m_input = {};
    m_keys = {};
    m_held.reset();
    m_shift_mod = m_stop = m_escape = m_from_keys = m_up_from_keys = m_from_stick = m_stick_runs = m_run_latched = false;
    m_waiting = false;
    m_travelled = false;
    m_placing = placing_waits(scene, m_place_eye);
    m_placing_for = 0.0;
    m_physics.world().hold_character(m_player, m_placing);
    if (!m_placing && m_start) put_down();
    m_yaw = camera.yaw_degrees;
    m_pitch = camera.pitch_degrees;
    m_eye = desc.position.y + m_settings.eye_height;
    after_step(camera, 0.0);
    return true;
}

bool PlayState::travel(const world::Scene& scene, EditorCamera& camera, const DVec3& view) {
    if (!playing() || !std::isfinite(view.x) || !std::isfinite(view.y) || !std::isfinite(view.z)) return false;
    sim::PhysicsWorld& world = m_physics.world();
    m_start.reset(); // (a save's place not yet taken: this one instead)
    m_shake = m_shake_coming = 0.0f;
    m_place_eye = place_eye(scene, view);
    const DVec3 at = spawn_at(m_place_eye);
    world.set_character_position(m_player, at); // (still, off any wall or carrier)
    m_waiting = false;
    m_travelled = true; // (whether the world there is coming is known by the next step)
    m_placing = placing_waits(scene, m_place_eye);
    m_placing_for = 0.0;
    world.hold_character(m_player, m_placing);
    m_eye = at.y + m_settings.eye_height;
    after_step(camera, 0.0);
    return true;
}

void PlayState::land(const world::Scene& scene, EditorCamera& camera) {
    if (!playing() || !m_travelled) return;
    m_travelled = false;
    m_placing = false;
    m_physics.world().hold_character(m_player, false);
    m_place_eye = place_eye(scene, m_place_eye); // (the ground has come since: over a point under it)
    put_down();
    after_step(camera, 0.0);
}

void PlayState::put_down() {
    sim::PhysicsWorld& world = m_physics.world();
    if (!m_start) {
        const DVec3 at = spawn_at(m_place_eye);
        world.set_character_position(m_player, at);
        m_eye = at.y + m_settings.eye_height;
        return;
    }
    // As the save had it: where it stood (or hung, or fell), how it moved, what it held or was held by.
    const SavedPlayer s = *m_start;
    m_start.reset();
    world.set_character_position(m_player, s.feet);
    world.set_character_velocity(m_player, s.velocity);
    m_eye = s.feet.y + m_settings.eye_height;
    if (s.carried_by) {
        const sim::BodyId body = m_physics.bodies().body_of(*s.carried_by);
        if (body != sim::k_no_body) world.carry_character(m_player, body);
    } else if (s.climbing && world.take_hold(m_player, *s.climbing)) {
        m_input.climb = true;
    }
}

void PlayState::stop(EditorCamera& camera) {
    if (!playing()) return;
    m_physics.world().remove_character(m_player);
    m_player = sim::k_no_character;
    m_shake = m_shake_coming = 0.0f;
    m_view_back = 0.0f;
    m_physics.set_simulating(m_was_simulating);
    camera = m_saved_camera;
    if (ended) ended();
}

void PlayState::handle_input(const std::vector<InputEvent>& events, bool ui_has_keyboard) {
    if (!playing()) return;
    for (const InputEvent& e : events) {
        switch (e.type) {
        case InputEvent::Type::mouse_move:
        {
            const float k = k_degrees_per_point * (std::isfinite(look_sensitivity) ? std::clamp(look_sensitivity, 0.05f, 10.0f) : 1.0f);
            m_yaw = std::remainder(m_yaw - e.dx * k, 360.0f);
            m_pitch = std::clamp(m_pitch - e.dy * k, -89.0f, 89.0f);
        }
            break;
        case InputEvent::Type::key: {
            // (A gamepad's buttons say nothing of the keyboard's shift.)
            if (!platform::is_pad_key(e.key)) m_shift_mod = (e.modifiers & platform::modifier::shift) != 0;
            // Releases always count, so a key let go over a panel never sticks.
            if (ui_has_keyboard && e.down && e.key != Key::escape) break;
            if (e.key == Key::escape) {
                if (e.down && escape_stops) m_stop = true; // even with a text field focused
                if (e.down && !e.repeat && !escape_stops) m_escape = true; // (held: not again and again)
                break;
            }
            const usize k = static_cast<usize>(e.key);
            if (k == 0 || k >= m_held.size()) break;
            const std::optional<PlayerAction> action = keys.action_of(e.key);
            const bool jumping = action == PlayerAction::jump && action_held(PlayerAction::jump);
            m_held.set(k, e.down);
            if (!action) break;
            // Run clicked on a pad (its stick pressed) while the stick walks: runs until the stick rests.
            if (*action == PlayerAction::run && platform::is_pad_key(e.key) && e.down && m_from_stick) m_stick_runs = true;
            // Run as a switch (run_toggles): a press, not the key repeating, turns it on or off.
            // (A pad's run button too, but while its stick walks: that is the stick's own run, above.)
            if (*action == PlayerAction::run && (!platform::is_pad_key(e.key) || !m_from_stick) && e.down && !e.repeat && run_toggles) {
                m_run_latched = !m_run_latched;
                m_run_walked = false;
                m_run_still = 0.0;
            }
            switch (*action) {
            case PlayerAction::forward:
            case PlayerAction::back:
            case PlayerAction::left:
            case PlayerAction::right: m_from_keys = true; break;
            case PlayerAction::jump:
                if (e.down && !e.repeat && !jumping) jump(); // a press, not the key repeating (nor its other key)
                m_up_from_keys = true; // held: up, swimming (the rest of the input left as it was told)
                break;
            case PlayerAction::down: m_up_from_keys = true; break; // held: down, swimming
            default: break; // (run: read below)
            }
            break;
        }
        case InputEvent::Type::mouse_wheel:
            // In third person the wheel brings the camera nearer (rolled away) or further back.
            if (m_view == View::third && std::isfinite(e.y) && e.y != 0.0f) {
                set_view_distance(m_view_distance * std::pow(k_wheel_step, -std::clamp(e.y, -10.0f, 10.0f)));
            }
            break;
        case InputEvent::Type::focus:
            if (!e.down) { // focus lost: no release will arrive
                m_keys = {};
                m_held.reset();
                m_shift_mod = false;
            }
            break;
        default: break;
        }
    }
    for (usize i = 0; i < m_keys.size(); ++i) {
        constexpr std::array<PlayerAction, 6> of = {PlayerAction::forward, PlayerAction::back, PlayerAction::left,
                                                    PlayerAction::right,   PlayerAction::jump, PlayerAction::down};
        m_keys[i] = action_held(of[i]);
    }
    if (m_from_keys) {
        m_input.climb = true; // the keys climb (set_input can say not to)
        m_input.forward = (m_keys[0] ? 1.0f : 0.0f) - (m_keys[1] ? 1.0f : 0.0f);
        m_input.right = (m_keys[3] ? 1.0f : 0.0f) - (m_keys[2] ? 1.0f : 0.0f);
        // (Shift held from before play: no press came, but the modifiers say so.)
        // (Only when neither shift is another move's: the modifier does not say which shift is held.)
        const auto run_or_free = [&](Key k) { const auto a = keys.action_of(k); return !a || a == PlayerAction::run; };
        m_input.sprint = action_held(PlayerAction::run) ||
                         (m_shift_mod && (keys.held(PlayerAction::run, Key::left_shift) || keys.held(PlayerAction::run, Key::right_shift)) &&
                          run_or_free(Key::left_shift) && run_or_free(Key::right_shift));
    }
    if (run_toggles) {
        if (m_from_keys) m_input.sprint = m_run_latched; // (ended by a press, or by standing still: before_step)
    } else {
        m_run_latched = false;
    }
    if (m_from_keys || m_up_from_keys) m_input.up = (m_keys[4] ? 1.0f : 0.0f) - (m_keys[5] ? 1.0f : 0.0f);
}

void PlayState::set_input(const PlayerInput& input) {
    m_input.forward = std::isfinite(input.forward) ? std::clamp(input.forward, -1.0f, 1.0f) : 0.0f;
    m_input.right = std::isfinite(input.right) ? std::clamp(input.right, -1.0f, 1.0f) : 0.0f;
    m_input.sprint = input.sprint;
    m_input.up = std::isfinite(input.up) ? std::clamp(input.up, -1.0f, 1.0f) : 0.0f;
    m_input.climb = input.climb;
    m_from_keys = false; // until a key is pressed
    m_up_from_keys = false;
}

void PlayState::handle_sticks(float move_x, float move_y, float look_x, float look_y, float seconds) {
    if (!playing()) return;
    const auto stick = [](float v) { return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f; };
    move_x = stick(move_x), move_y = stick(move_y), look_x = stick(look_x), look_y = stick(look_y);
    if (move_x != 0.0f || move_y != 0.0f) {
        if (!m_from_stick) m_before_stick = m_from_keys ? PlayerInput{} : m_input;
        m_input.forward = move_y;
        m_input.right = move_x;
        m_input.climb = true;
        m_input.sprint = m_stick_runs || (run_toggles ? m_run_latched : action_held(PlayerAction::run));
        m_from_stick = true;
    } else {
        m_stick_runs = false;
        if (m_from_stick) {
            // Let go: what was said before it (set_input's), or the keys' (handle_input said so this frame).
            m_from_stick = false;
            if (!m_from_keys) {
                const float up = m_input.up;
                m_input = m_before_stick;
                m_input.up = up;
            }
        }
    }
    const float dt = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
    const float k = k_stick_degrees_per_second * dt * (std::isfinite(stick_sensitivity) ? std::clamp(stick_sensitivity, 0.05f, 10.0f) : 1.0f);
    m_yaw = std::remainder(m_yaw - look_x * std::abs(look_x) * k, 360.0f);
    m_pitch = std::clamp(m_pitch + (stick_inverted ? -1.0f : 1.0f) * look_y * std::abs(look_y) * k, -89.0f, 89.0f);
}

void PlayState::jump() {
    if (playing()) m_physics.world().jump(m_player, m_settings.jump_speed);
}

bool PlayState::take_escape() {
    const bool e = m_escape;
    m_escape = false;
    return e;
}

bool PlayState::action_held(PlayerAction action) const {
    for (const Key k : keys.actions[static_cast<usize>(action)]) {
        const usize i = static_cast<usize>(k);
        if (i != 0 && i < m_held.size() && m_held.test(i)) return true;
    }
    return false;
}

void PlayState::release_keys() {
    m_keys = {};
    m_held.reset();
    m_shift_mod = false;
    if (m_from_keys || m_from_stick) m_input = {};
    if (m_up_from_keys) m_input.up = 0.0f;
    m_from_stick = m_stick_runs = m_run_latched = false;
    m_before_stick = {};
}

void PlayState::look(float yaw_degrees, float pitch_degrees) {
    if (std::isfinite(yaw_degrees)) m_yaw = std::remainder(yaw_degrees, 360.0f);
    if (std::isfinite(pitch_degrees)) m_pitch = std::clamp(pitch_degrees, -89.0f, 89.0f);
}

void PlayState::apply_input() {
    // Along where it looks, level: yaw 0 looks down -z, 90 down -x.
    const float yaw = m_yaw * k_degrees_to_radians;
    const Vec3 forward{-std::sin(yaw), 0.0f, -std::cos(yaw)};
    const Vec3 right{std::cos(yaw), 0.0f, -std::sin(yaw)};
    Vec3 move = forward * m_input.forward + right * m_input.right;
    // On a wall it looks at (within 75 degrees): forward climbs straight up it and right goes along it
    // to the right, whatever way it looks (round a giant's leg, a curved face turns under it as it
    // climbs, and keys read against the view would carry it round and off the far side).
    if (m_input.climb) {
        if (const std::optional<sim::CharacterState> s = m_physics.world().character_state(m_player); s && s->climbing) {
            const Vec3 into{-s->wall_normal.x, 0.0f, -s->wall_normal.z};
            const float flat = std::sqrt(into.x * into.x + into.z * into.z);
            if (flat > 1e-3f && (forward.x * into.x + forward.z * into.z) > 0.26f * flat) {
                const Vec3 in_dir = into * (1.0f / flat);
                const Vec3 along{-in_dir.z, 0.0f, in_dir.x}; // (its right, facing the wall)
                move = in_dir * m_input.forward + along * m_input.right;
            }
        }
    }
    const float length = std::sqrt(move.x * move.x + move.z * move.z);
    if (length > 1.0f) move = move * (1.0f / length); // diagonals no faster
    sim::CharacterInput in;
    in.velocity = move * (m_input.sprint ? m_settings.sprint_speed : m_settings.walk_speed);
    in.velocity.y = m_input.up * m_settings.body.swim_speed; // (swimming: up or down)
    in.climb = m_input.climb && m_climbs;
    m_physics.world().set_character_input(m_player, in);
}

bool PlayState::before_step(const world::Scene& scene, EditorCamera& camera, u64 scene_generation, double seconds) {
    if (!playing()) return false;
    if (m_stop || scene_generation != m_generation) {
        stop(camera);
        return false;
    }
    if (m_run_latched) {
        // Run pressed once: it lasts while the walk does, and through the moment between two keys.
        if (m_input.forward != 0.0f || m_input.right != 0.0f) {
            m_run_walked = true;
            m_run_still = 0.0;
        } else if (m_run_walked && (m_run_still += std::max(seconds, 0.0)) >= k_run_rest) {
            m_run_latched = false;
            if (m_from_keys) m_input.sprint = false;
        }
    }
    apply_input();
    sim::PhysicsWorld& world = m_physics.world();
    if (m_travelled) {
        // Travelled to where the world is still coming: held until it is in (whoever says it is
        // coming has its own longest wait), then put down as one just started.
        if (world_coming) {
            m_placing = true;
            m_placing_for = 0.0;
            world.hold_character(m_player, true);
            return true;
        }
        m_travelled = false;
        if (m_placing) m_place_eye = place_eye(scene, m_place_eye); // (the ground has come since)
    }
    if (m_placing) {
        // Just started: held until what it could stand on is in, then put on it.
        m_placing_for += std::max(seconds, 0.0);
        if (placing_waits(scene, m_place_eye) && m_placing_for < k_most_placing_seconds) return true;
        m_placing = false;
        world.hold_character(m_player, false);
        put_down();
        apply_input(); // (what put_down asked of it: on a wall, holding on)
    }
    // Ground on its way under it (streamed in, just edited): held where it
    // is until it is there, rather than falling through.
    const std::optional<sim::CharacterState> s = world.character_state(m_player);
    m_waiting = s && m_physics.bodies().ground_waiting(scene.terrain, s->position);
    world.hold_character(m_player, m_waiting);
    return true;
}

void PlayState::follow_ride(EditorCamera& camera) {
    if (m_player == sim::k_no_character) return;
    const std::optional<DVec3> drawn = m_physics.world().character_drawn(m_player);
    if (!drawn) return;
    const DVec3 by = *drawn - m_drawn_feet;
    if (by.x == 0.0 && by.y == 0.0 && by.z == 0.0) return;
    // (Carried along with what it rides, eyes, boom and all: nothing eased.)
    camera.position = camera.position + by;
    m_eye += by.y;
    m_eye_at = m_eye_at + by;
    m_feet_at = m_feet_at + by;
    m_drawn_feet = *drawn;
}

void PlayState::after_step(EditorCamera& camera, double seconds) {
    const std::optional<sim::CharacterState> s = player();
    if (!s) return;
    const double dt = std::isfinite(seconds) ? std::max(seconds, 0.0) : 0.0; // (a frame of no countable time: none)
    // Between the last two fixed steps, by how far time is into the next, and on what it rides
    // as that is drawn this frame (a lift, a giant's hand, a cutscene's platform).
    const std::optional<DVec3> drawn = m_physics.world().character_drawn(m_player);
    const DVec3 at = drawn ? *drawn : s->position;
    const double eye = at.y + static_cast<double>(m_settings.eye_height);
    // Up a step (a small rise while on the ground): eased. Anything else
    // (falling, jumping, down a step) followed at once.
    const double rise = eye - m_eye;
    if (s->on_ground && !s->ground_moving && s->carrier == sim::k_no_body && !s->climbing && rise > 0.0 &&
        rise <= static_cast<double>(m_settings.body.step_height) + 0.05) {
        m_eye += rise * (1.0 - std::exp(-k_eye_ease * dt));
    } else {
        m_eye = eye;
    }
    camera.position = {at.x, m_eye, at.z};
    if (m_shake > 0.0f || m_shake_coming > 0.0f) {
        m_shake_time += dt;
        m_shake *= static_cast<float>(std::exp(-dt / static_cast<double>(k_shake_seconds)));
        const float in = std::min(m_shake_coming, k_most_shake * static_cast<float>(dt) / k_shake_in);
        m_shake = std::min(m_shake + in, k_most_shake);
        m_shake_coming -= in;
        if (m_shake < 1e-4f && m_shake_coming <= 0.0f) m_shake = 0.0f;
        camera.position.y += static_cast<double>(m_shake) * std::sin(6.283185307179586 * static_cast<double>(k_shake_hz) * m_shake_time);
    }
    camera.yaw_degrees = m_yaw;
    camera.pitch_degrees = m_pitch;
    m_drawn_feet = at;
    m_eye_at = camera.position;
    m_feet_at = {at.x, m_eye - static_cast<double>(m_settings.eye_height), at.z};
    m_speed_at = s->on_ground && s->carrier == sim::k_no_body && !s->climbing ? Vec3{s->velocity.x, 0.0f, s->velocity.z} : Vec3{};
    // Third person: back from the eyes along where it looks, and a little up.
    const float want = m_view == View::third ? m_view_distance : 0.0f;
    if (want <= 0.0f && m_view_back <= 0.0f) return; // (first person: nothing more)
    const Vec3 back = rotate(quat_from_euler({m_pitch, m_yaw, 0.0f}), {0.0f, 0.0f, 1.0f}); // (it looks down its -z)
    // Where it would stand with nothing in the way, at the longer of the
    // boom wanted and the boom it has: over the head's height (the body is
    // not in the middle of what is looked at; less so within a metre, so
    // it comes home to the eyes), and never under the knees (looking up,
    // it comes down behind the player, not into the ground).
    const float reach = std::max(want, m_view_back);
    DVec3 stand = to_world(back * reach, m_eye_at);
    stand.y += static_cast<double>(k_view_rise * std::min(reach, 1.0f));
    stand.y = std::max(stand.y, std::min(m_feet_at.y + static_cast<double>(k_view_floor), m_eye_at.y));
    const DVec3 along = stand - m_eye_at;
    const double span = length(along);
    if (!(span > 1e-6)) return;
    const Vec3 way{static_cast<float>(along.x / span), static_cast<float>(along.y / span), static_cast<float>(along.z / span)};
    // Not through the ground or a wall: what is fixed stops it, and what
    // carries the player (a giant's hand, her shoulder: the camera is not
    // inside her). Nothing else that moves does (it would throw the camera about).
    const sim::PhysicsWorld& world = m_physics.world();
    const double cast = span + static_cast<double>(k_view_clear_most);
    sim::PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    std::optional<sim::RayHit> hit = world.raycast(m_eye_at, way, cast, fixed);
    if (s->carrier != sim::k_no_body) {
        const sim::BodyId on = s->carrier;
        const world::EntityId whose = on == m_carried_on && m_carried_whose != 0 ? m_carried_whose : m_physics.entity_of(on);
        sim::PhysicsWorld::RayFilter hers;
        // (What it rides on, and her other bodies: not her walking character, which stands round a rider.
        // One pointer held: nothing is allocated for it.)
        const struct {
            const sim::PhysicsWorld& world;
            sim::BodyId on;
            world::EntityId whose;
        } carried{world, on, whose};
        hers.accept = [&carried](sim::BodyId body, u64 user) {
            return body == carried.on || (carried.whose != 0 && user == carried.whose && !carried.world.is_character_body(body));
        };
        const auto met = world.raycast(m_eye_at, way, cast, hers);
        if (met && (!hit || met->distance < hit->distance)) hit = met;
    }
    // Short of what stopped it by what keeps it k_view_clear off its face
    // (further along a line that meets it at a shallow angle; one met
    // further off than that is not in the way yet: nothing jumps as it comes).
    // As a share of the way to where it would stand, so what is wanted and what is clear compare.
    float clear = reach;
    if (hit) {
        const float square = std::fabs(way.x * hit->normal.x + way.y * hit->normal.y + way.z * hit->normal.z);
        const double keep = std::min(static_cast<double>(k_view_clear) / static_cast<double>(std::max(square, 1e-3f)),
                                     static_cast<double>(k_view_clear_most));
        clear = reach * static_cast<float>(std::clamp((hit->distance - keep) / span, 0.0, 1.0));
    }
    const float to = std::min(want, clear);
    m_view_back += (to - m_view_back) * static_cast<float>(1.0 - std::exp(-static_cast<double>(k_view_ease) * dt));
    if (std::fabs(to - m_view_back) < 0.005f) m_view_back = to;
    m_view_back = std::min(m_view_back, clear); // (kept clear at once, glided otherwise)
    camera.position = m_eye_at + along * static_cast<double>(m_view_back / reach);
}

void PlayState::set_view_distance(float metres) {
    if (std::isfinite(metres)) m_view_distance = std::clamp(metres, k_min_view_distance, k_max_view_distance);
}

void PlayState::set_figure(world::EntityId entity, u64 scene_identity) {
    if (entity == m_figure && scene_identity == m_figure_scene) return; // (as it is: shown or not as it was)
    m_figure = entity;
    m_figure_scene = scene_identity;
    m_figure_shown = false;
}

void PlayState::place_figure(const world::Scene& scene, WalkerState& walkers) {
    // (Another scene: its entity of that number is not the figure.)
    if (m_figure != 0 && scene.identity() != m_figure_scene) m_figure = 0;
    std::optional<FigurePose> p = figure_pose();
    if (m_figure_held != 0 && (!p || p->entity != m_figure_held)) {
        (void)walkers.let_go(m_figure_held);
        m_figure_held = 0;
        m_figure_shown = false;
    }
    if (!p) return;
    // Seen from k_figure_from back, and until the camera is nearer than k_figure_until (not on and off at the edge).
    const bool shown = seen_from_outside || m_view_back >= (m_figure_shown ? k_figure_until : k_figure_from);
    if (!shown && (m_figure_shown || m_figure_held == 0)) m_figure_away = p->feet - DVec3{0.0, k_figure_away, 0.0}; // (and left there)
    m_figure_shown = shown;
    if (walkers.hold(scene, p->entity, shown ? p->feet : m_figure_away, p->yaw)) {
        m_figure_held = p->entity;
    } else if (m_figure_held != 0) {
        (void)walkers.let_go(m_figure_held);
        m_figure_held = 0;
        m_figure_shown = false;
    }
}

std::optional<PlayState::FigurePose> PlayState::figure_pose() const {
    if (!playing() || m_figure == 0) return std::nullopt;
    FigurePose p;
    p.entity = m_figure;
    p.feet = m_feet_at;
    p.yaw = (m_yaw + 180.0f) * k_degrees_to_radians; // (yaw 0 looks down -z; a figure's front is its +z)
    p.shown = m_figure_shown;
    p.velocity = m_figure_shown ? m_speed_at : Vec3{};
    return p;
}

void PlayState::shake(float metres) {
    if (!playing() || m_placing || !std::isfinite(metres) || metres <= 0.0f) return;
    const std::optional<sim::CharacterState> s = player();
    if (!s || !s->on_ground || s->carrier != sim::k_no_body || s->climbing || s->swimming) return;
    if (m_shake <= 0.0f && m_shake_coming <= 0.0f) m_shake_time = 0.0;
    m_shake_coming = std::min(m_shake_coming + metres, std::max(k_most_shake - m_shake, 0.0f));
}

bool PlayState::carry_from(const DVec3& feet, world::EntityId entity) {
    if (!playing() || m_placing) return false;
    m_physics.world().release_character(m_player);
    m_physics.world().set_character_position(m_player, feet);
    return carry(entity);
}

bool PlayState::carry(world::EntityId entity) {
    if (!playing() || m_placing || entity == 0) return false; // (placing puts it down where it stands)
    const sim::BodyId body = m_physics.bodies().body_of(entity);
    return body != sim::k_no_body && m_physics.world().carry_character(m_player, body);
}

bool PlayState::carry_on(sim::BodyId body, world::EntityId whose) {
    if (!playing() || m_placing || body == sim::k_no_body) return false;
    if (!m_physics.world().carry_character(m_player, body)) return false;
    m_carried_on = body;
    m_carried_whose = whose;
    return true;
}

sim::BodyId PlayState::carrier() const {
    const std::optional<sim::CharacterState> s = player();
    return s ? s->carrier : sim::k_no_body;
}

bool PlayState::put_at(const DVec3& feet) {
    if (!playing() || m_placing || !std::isfinite(feet.x) || !std::isfinite(feet.y) || !std::isfinite(feet.z)) return false;
    m_physics.world().set_character_position(m_player, feet);
    return true;
}

void PlayState::release() {
    if (playing()) m_physics.world().release_character(m_player);
}

std::optional<world::EntityId> PlayState::carried_by() const {
    const std::optional<sim::CharacterState> s = player();
    if (!s || s->carrier == sim::k_no_body) return std::nullopt;
    const world::EntityId entity = m_physics.bodies().entity_of(s->carrier);
    if (entity == 0) return std::nullopt;
    return entity;
}

std::optional<sim::CharacterState> PlayState::player() const {
    if (!playing()) return std::nullopt;
    return m_physics.world().character_state(m_player);
}

sim::BodyId PlayState::player_body() const {
    return playing() ? m_physics.world().character_body(m_player) : sim::k_no_body;
}

} // namespace giant::editor
