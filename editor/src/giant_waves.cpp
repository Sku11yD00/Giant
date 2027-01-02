// Giant waves on the sea (world::GiantWave): their commands, and the spray they throw.
#include "giant_waves.h"
#include "editor_commands.h"

#include "giant/core/assert.h"
#include "giant/world/water.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::GiantWave;
using world::Water;

u32 mixed(u64 v) {
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    v *= 0xc4ceb9fe1a85ec53ull;
    return static_cast<u32>(v ^ (v >> 33));
}
float share(u32 seed, u32 which) { return static_cast<float>(mixed((u64{seed} << 8) + which) >> 8) / 16777216.0f; }

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

Json properties() {
    return {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
            {"position", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}, {"description", "Where it breaks, [x, y, z] metres (y is the sea's own)."}}},
            {"yaw", number(-360, 360, "Degrees it runs to: 0 down -Z, 90 down -X.")},
            {"height", number(1, 60, "Metres its crest stands over the sea (default 12).")},
            {"length", number(0, 2000, "Metres of sea from its foot to its back: longer is slower to rise and runs faster (0, default: ten times its height; at least four).")},
            {"width", number(20, 5000, "Metres along its crest (default 300).")},
            {"run", number(50, 5000, "Metres it is there before its place, rising, and after it, as white water (default 400).")},
            {"every", number(5, 3600, "Seconds from one to the next (default 60; at least the time one takes).")},
            {"visible", {{"type", "boolean"}, {"description", "Hidden: it does not come. Shown again, one sets out at once."}}}};
}

Json to_json(const GiantWave& g) {
    return {{"name", g.name}, {"position", Json::array({g.x, 0.0, g.z})}, {"yaw", g.yaw}, {"height", g.height}, {"length", g.length},
            {"width", g.width}, {"run", g.run}, {"every", g.every}, {"visible", g.visible}, {"takes", world::giant_wave_takes(g)}};
}

void apply(const Json& args, GiantWave& g) {
    if (args.contains("position")) {
        g.x = args["position"][0].get<double>();
        g.z = args["position"][2].get<double>();
    }
    g.yaw = args.value("yaw", g.yaw);
    g.height = args.value("height", g.height);
    g.length = args.value("length", g.length);
    g.width = args.value("width", g.width);
    g.run = args.value("run", g.run);
    g.every = args.value("every", g.every);
    g.visible = args.value("visible", g.visible);
}

// From now on: one sets out at `seconds` on the water's clock.
void send(GiantWave& g, double seconds) {
    const double every = std::max(static_cast<double>(g.every), world::giant_wave_takes(g));
    g.start = std::isfinite(seconds) && seconds > 0.0 && every > 0.0 ? std::fmod(seconds, every) : 0.0;
}

Water* sea_of(EditorState& state) {
    const auto it = std::find_if(state.scene.water.begin(), state.scene.water.end(), [](const Water& w) { return w.kind == world::WaterKind::sea; });
    return it == state.scene.water.end() ? nullptr : &*it;
}

// The sea's list made `after`, as one undoable step (by the sea's name: other water may have come before it since).
CommandResult put(EditorState& state, CommandContext& context, const Water& sea, std::vector<GiantWave> after, Json out) {
    Water changed = sea;
    changed.giants = after;
    if (const auto bad = world::check_water(changed)) return CommandResult::failure(*bad);
    const auto set = [&state, name = sea.name](const std::vector<GiantWave>& list) {
        for (Water& w : state.scene.water) {
            if (w.kind == world::WaterKind::sea && w.name == name) w.giants = list;
        }
    };
    std::vector<GiantWave> before = sea.giants;
    set(after);
    context.record(scene_change(
        state, [set, before = std::move(before)] { set(before); }, [set, after = std::move(after)] { set(after); }));
    return CommandResult::success(std::move(out));
}

// The way to the nearest shore round (x, z), by the ground: where it rises over the sea soonest; none in 2 km: north.
float toward_shore(const world::Terrain& terrain, double x, double z, double level) {
    float best = 0.0f;
    double nearest = 2000.0;
    for (int k = 0; k < 32; ++k) {
        const double yaw = 11.25 * k * 0.017453292519943295, dx = -std::sin(yaw), dz = -std::cos(yaw);
        for (double d = 20.0; d < nearest; d *= 1.15) {
            const auto ground = terrain.height_at(x + dx * d, z + dz * d);
            if (!ground || *ground < level) continue;
            nearest = d;
            best = 11.25f * static_cast<float>(k);
            break;
        }
    }
    return best;
}

} // namespace

void register_giant_wave_commands(ai::CommandRegistry& registry, EditorState& state) {
    const auto add = [&](const char* name, const char* about, Json props, Json required, auto run) {
        const bool added = registry.add({name, about, Json{{"type", "object"}, {"additionalProperties", false}, {"required", std::move(required)}, {"properties", std::move(props)}},
                                         false, std::move(run)});
        GIANT_ASSERT(added, "a giant wave's command could not be registered");
    };
    add("place_giant_wave",
        "Places a giant wave on the sea: a wall of water that comes in over and over, stands up, throws its lip over and breaks at "
        "`position`, its middle first, then runs on as white water; it carries off what floats, swims and lies in its way. It runs to the "
        "nearest shore unless `yaw` is given. At most 4 a sea; there must be a sea. Undoable.",
        properties(), Json::array({"position"}), [&state](const Json& args, CommandContext& context) {
            const Water* sea = sea_of(state);
            if (sea == nullptr) return CommandResult::failure("a giant wave needs a sea (place_water with kind sea)");
            GiantWave g;
            apply(args, g);
            if (!args.contains("yaw")) g.yaw = toward_shore(state.scene.terrain, g.x, g.z, static_cast<double>(sea->level));
            const auto taken = [&](const std::string& name) {
                return std::any_of(sea->giants.begin(), sea->giants.end(), [&name](const GiantWave& o) { return o.name == name; });
            };
            send(g, state.water_seconds);
            g.name = args.value("name", std::string("giant wave"));
            if (args.contains("name") && taken(g.name)) return CommandResult::failure("there is a giant wave named \"" + g.name + "\" already");
            for (int n = 2; taken(g.name); ++n) g.name = "giant wave " + std::to_string(n);
            std::vector<GiantWave> after = sea->giants;
            after.push_back(g);
            return put(state, context, *sea, std::move(after), to_json(g));
        });
    Json changes = properties();
    changes["new_name"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
    add("set_giant_wave", "Changes a giant wave (by name): only the fields given (new_name renames it). Undoable.", std::move(changes), Json::array({"name"}),
        [&state](const Json& args, CommandContext& context) {
            const Water* sea = sea_of(state);
            const std::string name = args["name"].get<std::string>();
            std::vector<GiantWave> after = sea != nullptr ? sea->giants : std::vector<GiantWave>{};
            const auto it = std::find_if(after.begin(), after.end(), [&name](const GiantWave& g) { return g.name == name; });
            if (it == after.end()) return CommandResult::failure("no giant wave named \"" + name + "\"");
            const bool hidden = !it->visible;
            apply(args, *it);
            if (hidden && it->visible) send(*it, state.water_seconds);
            it->name = args.value("new_name", it->name);
            Json out = to_json(*it);
            return put(state, context, *sea, std::move(after), std::move(out));
        });
    add("remove_giant_wave", "Removes a giant wave (by name). Undoable.", Json{{"name", properties()["name"]}}, Json::array({"name"}),
        [&state](const Json& args, CommandContext& context) {
            const Water* sea = sea_of(state);
            const std::string name = args["name"].get<std::string>();
            std::vector<GiantWave> after = sea != nullptr ? sea->giants : std::vector<GiantWave>{};
            if (std::erase_if(after, [&name](const GiantWave& g) { return g.name == name; }) == 0) return CommandResult::failure("no giant wave named \"" + name + "\"");
            return put(state, context, *sea, std::move(after), {{"removed", name}});
        });
}

void GiantWaves::update(std::span<const Water> water, double seconds, double tide, const DVec3& camera) {
    m_now.clear();
    m_here = 0.0;
    m_level = 0.0;
    for (const Water& w : water) {
        if (w.kind != world::WaterKind::sea || !w.visible) continue;
        for (const GiantWave& g : w.giants) {
            const world::GiantWaveNow now = world::giant_wave_now(g, seconds);
            if (!(now.height > 0.0f)) continue;
            m_level = static_cast<double>(w.level) + (w.tide > 0.0f ? tide : 0.0);
            m_now.push_back(now);
            m_here += world::giant_wave_at(now, camera.x, camera.z).height;
        }
    }
}

void GiantWaves::for_render(std::vector<render::GiantWave>& out) const {
    out.clear();
    for (const world::GiantWaveNow& n : m_now) out.push_back({n.x, n.z, n.dir_x, n.dir_z, n.height, n.length, n.half_width, n.progress, n.falls, n.seconds});
}

GiantWaves::Roar GiantWaves::roar(const DVec3& listener) const {
    constexpr double k_white = 8.0, k_rising = 0.6; // for each metre it stands
    Roar loudest;
    double most = 0.0;
    for (const world::GiantWaveNow& n : m_now) {
        const double dx = static_cast<double>(n.dir_x), dz = static_cast<double>(n.dir_z), half = static_cast<double>(n.half_width);
        const double beside = (listener.x - n.x) * -dz + (listener.z - n.z) * dx;
        // (Its ends come later and lower: the place nearest, and the middle of what there is on that side.)
        for (const double part : {1.0, 0.5, 0.0}) {
            const double along = part * std::clamp(beside, -0.9 * half, 0.9 * half);
            const DVec3 at{n.x - dz * along, m_level, n.z + dx * along};
            const world::GiantHere crest = world::giant_wave_at(n, at.x, at.z);
            const double loud = std::max(crest.height, 0.0) * (k_rising + (k_white - k_rising) * crest.broken);
            const DVec3 off = at - listener;
            const double heard = loud / std::max(std::sqrt(dot(off, off)), 2.0);
            if (!(heard > most)) continue;
            most = heard;
            loudest = {at, static_cast<float>(loud)};
        }
    }
    return loudest;
}

void GiantWaves::spray(EffectsState& effects, const DVec3& camera, double seconds) {
    if (m_now.empty() || !(seconds > 0.0)) {
        m_carry = 0.0;
        return;
    }
    m_carry = std::min(m_carry + std::min(seconds, 0.1) * k_tries, 32.0);
    for (; m_carry >= 1.0; m_carry -= 1.0) {
        const u32 seed = mixed(++m_count);
        const world::GiantWaveNow& n = m_now[seed % m_now.size()];
        // Somewhere along the part of its crest within reach.
        const double dx = static_cast<double>(n.dir_x), dz = static_cast<double>(n.dir_z), half = static_cast<double>(n.half_width);
        const double off_x = camera.x - n.x, off_z = camera.z - n.z, beside = off_x * -dz + off_z * dx, off = off_x * dx + off_z * dz;
        if (std::fabs(off) >= k_reach) continue;
        const double room = std::sqrt(k_reach * k_reach - off * off), from = std::max(beside - room, -0.95 * half), to = std::min(beside + room, 0.95 * half);
        if (!(from < to)) continue;
        const double along = from + (to - from) * static_cast<double>(share(seed, 1));
        const double cx = n.x - dz * along, cz = n.z + dx * along;
        const world::GiantHere crest = world::giant_wave_at(n, cx, cz);
        const float u = static_cast<float>(along / half), p = n.progress - world::k_giant_peel * u * u - 0.03f * std::sin(9.0f * u) - 0.015f * std::sin(23.0f * u);
        // Blown off the crest as it stands up; thrown up where the lip lands and all along the bore's front after that.
        const bool bore = p >= 0.8f * n.falls;
        if (p < -0.15f || !(crest.height > 0.5)) continue;
        const float tall = static_cast<float>(crest.height);
        const double on = static_cast<double>(n.length) * static_cast<double>(world::k_giant_front) *
                          (bore ? 1.2 + 1.2 * static_cast<double>(share(seed, 2)) : 0.9 * static_cast<double>(share(seed, 2)));
        const double x = cx + dx * on, z = cz + dz * on;
        const double top = m_level + world::giant_wave_at(n, x, z).height;
        const float fall = std::sqrt(2.0f * 9.81f * tall);
        const bool drops = share(seed, 3) < 0.4f;
        render::ParticleBurst b;
        b.count = drops ? 14 : 8;
        b.spread = std::min(0.25f * tall + 0.3f, 3.0f);
        b.position = {x, top + 0.5 * static_cast<double>(b.spread), z};
        // (As fast on as the wave runs, or it is left standing behind it.)
        const float up = bore ? (0.35f + 0.4f * share(seed, 4)) * fall : 0.25f * fall, forward = bore ? 0.9f * n.speed : 0.6f * n.speed;
        const float speed = std::max(std::hypot(up, forward), 0.1f);
        b.direction = {n.dir_x * forward / speed, up / speed, n.dir_z * forward / speed};
        b.cone_degrees = bore ? 30.0f : 18.0f;
        b.speed_min = 0.6f * speed;
        b.speed_max = 1.05f * speed;
        b.size_scale = drops ? 1.5f : std::clamp(0.35f * tall, 1.0f, 5.0f);
        b.ground = m_level - 0.02;
        b.seed = seed;
        m_given += effects.add_burst(drops ? "spray" : "surf_spray", b, EffectsState::Share::water) ? 1u : 0u;
    }
}

} // namespace giant::editor
