// Growth commands: entities grown (or shrunk) on screen while the physics
// simulates (growth_state.h). View state, not undoable.
#include "animation_state.h"
#include "audio_state.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "footfall_state.h"
#include "growth_pulse.h"
#include "growth_state.h"
#include "physics_state.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "growth command could not be registered");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }

Json growth_json(const world::Scene& scene, world::EntityId id, const GrowthState::Growth& g) {
    Json out = {{"id", id},
                {"size", g.size},
                {"growing", g.growing()},
                {"from", g.from},
                {"to", g.to},
                {"seconds", g.seconds},
                {"elapsed", g.elapsed},
                {"linear", g.linear}};
    if (const world::Entity* e = scene.find(id); e != nullptr) {
        const Vec3 s = e->transform.scale * g.size;
        out["scale"] = Json::array({s.x, s.y, s.z});
    }
    return out;
}

// (Stopped, started again or another scene since the last frame: what grew before is gone
// before it is read.)
void follow(EditorState& state) {
    state.growth->follow(state.scene, state.physics != nullptr && state.physics->simulating(),
                         state.physics != nullptr ? state.physics->runs() : 0);
}

Json pulse_look_json(const EditorState& state, const GrowthPulses& pulses) {
    const GrowthPulses::Look& l = pulses.look();
    Json list = Json::array();
    for (const auto& [id, n] : pulses.pulsing()) {
        list.push_back({{"id", id}, {"pulses", n.pulses}, {"glow", n.glow}, {"lines", n.lines}, {"core", n.core},
                        {"band", n.band}, {"band_at", n.band_at}, {"swell", n.swell}, {"light", n.light}});
    }
    return Json{{"by", l.by},           {"surge_seconds", l.surge_seconds}, {"seconds", l.seconds},
                {"color", Json::array({l.color.x, l.color.y, l.color.z})},  {"glow", l.glow},
                {"swell", l.swell},     {"sparkles", l.sparkles},           {"debris", l.debris},
                {"light", l.light},     {"sound", l.sound},                 {"shake", l.shake}, {"jiggle", l.jiggle},
                {"voices", l.voices},   {"voice", l.voice},
                {"voice_pitch", state.audio != nullptr ? state.audio->voice_pitch : 0.0f},
                {"count", pulses.count()}, {"pulsing", std::move(list)}};
}

// Where a pulsing one stands and how big it is: its feet (its origin, as drawn), its height
// (a person's 1.7 m times the scale it is drawn at), its size and its middle (just over half
// its height: where its glow's core is and its light shines from).
struct Body {
    DVec3 feet{};
    Quat rotation{};
    float height = 1.7f;
    float size = 1.0f;
    DVec3 at(float share) const {
        const Vec3 up = rotate(rotation, Vec3{0.0f, share * height, 0.0f});
        return feet + DVec3{up.x, up.y, up.z};
    }
};
constexpr float k_person_height = 1.7f;
constexpr float k_middle = 0.52f;

std::optional<Body> body_of(const EditorState& state, world::EntityId id) {
    const world::Entity* e = state.scene.find(id);
    if (e == nullptr || state.growth == nullptr) return std::nullopt;
    world::Transform t = e->transform;
    if (const auto at = state.growth->poses().find(id); at != state.growth->poses().end()) {
        t = at->second; // (its size on it)
    } else {
        t.scale = t.scale * state.growth->size(id);
    }
    Body b;
    b.feet = t.position;
    b.rotation = t.rotation;
    b.size = state.growth->size(id);
    b.height = k_person_height * std::fabs(t.scale.y);
    if (!(b.height > 1e-3f) || !std::isfinite(b.height) || !std::isfinite(b.size)) return std::nullopt;
    return b;
}

} // namespace

void pulse_world(EditorState& state) {
    if (state.pulses == nullptr) return;
    GrowthPulses& pulses = *state.pulses;
    const GrowthPulses::Look& look = pulses.look();
    static thread_local std::vector<GrowthPulses::Beat> beats;
    pulses.take(beats);
    for (const GrowthPulses::Beat& beat : beats) {
        const std::optional<Body> body = body_of(state, beat.id);
        if (!body) continue;
        const float size = body->size;
        const DVec3 middle = body->at(k_middle);
        const float scale = body->height / k_person_height; // (particles sized to her)
        if (state.effects != nullptr) {
            // Sparkles rising off her, as many as her glow now.
            render::ParticleBurst sparkle;
            sparkle.count = static_cast<u32>(std::lround(70.0f * beat.share * look.sparkles));
            sparkle.position = middle;
            sparkle.spread = 0.33f * body->height;
            sparkle.direction = {0.0f, 1.0f, 0.0f};
            sparkle.cone_degrees = 180.0f;
            sparkle.speed_min = 0.1f * scale;
            sparkle.speed_max = 0.9f * scale;
            sparkle.size_scale = scale;
            sparkle.seed = beat.seed;
            if (sparkle.count > 0) state.effects->add_burst("pulse_sparkle", sparkle);
            // A haze of light round her while it is strong.
            if (beat.share > 0.4f && look.sparkles > 0.0f) {
                render::ParticleBurst aura = sparkle;
                aura.count = beat.kind == GrowthPulses::BeatKind::start ? 24u : 8u;
                aura.spread = 0.28f * body->height;
                aura.speed_min = 0.0f;
                aura.speed_max = 0.2f * scale;
                aura.seed = beat.seed ^ 0x5bd1e995u;
                state.effects->add_burst("pulse_aura", aura);
            }
        }
        if (beat.kind != GrowthPulses::BeatKind::start) continue;
        // A throb through her soft parts: up, and out from her middle (they swing on as she swells).
        if (state.animation != nullptr && look.jiggle > 0.0f) (void)state.animation->kick_jiggle(beat.id, {0.6f * look.jiggle, 0.9f * look.jiggle});
        // Stones and dust jumping at her feet.
        if (state.effects != nullptr && look.debris > 0.0f) {
            render::ParticleBurst stones;
            stones.count = static_cast<u32>(std::lround(28.0f * look.debris));
            stones.position = body->at(0.03f);
            stones.spread = 0.22f * body->height;
            stones.direction = {0.0f, 1.0f, 0.0f};
            stones.cone_degrees = 55.0f;
            stones.speed_min = 1.2f * std::sqrt(scale);
            stones.speed_max = 3.5f * std::sqrt(scale);
            stones.size_scale = 2.0f * scale;
            stones.ground = body->feet.y;
            stones.seed = beat.seed ^ 0x27d4eb2fu;
            if (stones.count > 0) state.effects->add_burst("debris_chips", stones);
            render::ParticleBurst dust = stones;
            dust.count = static_cast<u32>(std::lround(14.0f * look.debris));
            dust.spread = 0.3f * body->height;
            dust.cone_degrees = 80.0f;
            dust.speed_min = 0.4f * std::sqrt(scale);
            dust.speed_max = 1.6f * std::sqrt(scale);
            dust.size_scale = scale;
            dust.seed = beat.seed ^ 0x165667b1u;
            if (dust.count > 0) state.effects->add_burst("dust_kick", dust);
        }
        if (state.audio != nullptr && look.sound > 0.0f) state.audio->growth_pulse(state.scene, state.physics, middle, size, look.sound);
        // Her voice (a laugh, a moan), from her mouth, at her voice's pitch for her size.
        if (state.audio != nullptr && beat.voice >= 0 && static_cast<usize>(beat.voice) < look.voices.size() && look.voice > 0.0f) {
            if (const std::optional<audio::SoundId> sound = state.audio->find(look.voices[static_cast<usize>(beat.voice)])) {
                // (Echoes by her size: a person's few and near; huge, off hills kilometres away, and over ridges.)
                (void)state.audio->speak(state.scene, state.physics, *sound, body->at(0.91f), size, look.voice,
                                         AudioState::voice_echoes(size));
            }
        }
        if (state.play != nullptr && state.play->playing() && state.footfalls != nullptr && look.shake > 0.0f) {
            // (As a step of hers half again as big; only a player on the ground is shaken.)
            if (const std::optional<sim::CharacterState> player = state.play->player()) {
                state.play->shake(look.shake *
                                  FootfallState::shake(state.footfalls->settings(), size * 1.5f, length(player->position - body->feet)));
            }
        }
    }
    // The swell on each pulsing one's pose, let go of once its pulses end.
    if (state.animation == nullptr) return;
    static thread_local std::vector<std::pair<std::string_view, float>> factors;
    for (const auto& [id, now] : pulses.pulsing()) {
        GrowthPulses::swell_factors(now.swell, factors);
        if (state.animation->set_swell(id, factors)) pulses.swelled.insert(id);
    }
    for (auto it = pulses.swelled.begin(); it != pulses.swelled.end();) {
        if (pulses.pulsing().contains(*it)) {
            ++it;
            continue;
        }
        state.animation->set_swell(*it, {});
        it = pulses.swelled.erase(it);
    }
}

void pulse_glows(const EditorState& state, std::span<const world::EntityId> glow_entities,
                 std::vector<render::SkinGlow>& glows, std::vector<render::LocalLight>& lights) {
    glows.assign(glow_entities.size(), render::SkinGlow{});
    if (state.pulses == nullptr || state.pulses->pulsing().empty()) return;
    const GrowthPulses::Look& look = state.pulses->look();
    for (usize i = 0; i < glow_entities.size(); ++i) {
        const auto now = state.pulses->pulsing().find(glow_entities[i]);
        if (now == state.pulses->pulsing().end()) continue;
        const std::optional<Body> body = body_of(state, glow_entities[i]);
        if (!body) continue;
        const GrowthPulses::Now& n = now->second;
        render::SkinGlow& g = glows[i];
        g.color = look.color;
        g.strength = look.glow;
        g.even = 0.12f * n.glow;
        g.rim = 1.2f * n.glow;
        g.lines = 1.5f * n.lines;
        g.line_scale = 18.0f; // (lines a height of her: about 10 cm apart on a person)
        g.flow = static_cast<float>(n.flow);
        g.band = 2.5f * n.band;
        g.band_at = n.band_at;
        g.band_width = 0.06f;
        g.feet = body->feet;
        g.height = body->height;
        g.core_at = body->at(0.47f);
        g.core_radius = 0.1f * body->height;
        g.core = 3.0f * n.core;
    }
    for (const auto& [id, n] : state.pulses->pulsing()) {
        if (!(n.light > 0.0f) || !(look.light > 0.0f) || lights.size() >= render::k_max_lights) continue;
        const std::optional<Body> body = body_of(state, id);
        if (!body) continue;
        render::LocalLight l;
        l.position = body->at(k_middle);
        l.color = look.color;
        const float scale = body->height / k_person_height;
        l.intensity = 6.0f * n.light * look.light * scale * scale;
        l.range = std::clamp(5.0f * body->height, 1.0f, 300.0f); // (no shadow: kept to what is round her)
        l.source_radius = std::clamp(0.12f * body->height, 0.05f, 10.0f);
        lights.push_back(l);
    }
}

void connect_growth(EditorState& state) {
    if (state.physics == nullptr || state.growth == nullptr) return;
    // With each fixed step run by hand (step_physics), after what was connected before.
    state.physics->before_fixed_step = [&state, before = std::move(state.physics->before_fixed_step)](double seconds) {
        if (before) before(seconds);
        state.growth->update(state.scene, state.physics->simulating(), state.physics->runs(), seconds);
        if (state.pulses != nullptr) state.pulses->update(state.scene, state.physics->simulating(), state.physics->runs(), seconds);
    };
}

void register_growth_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"grow",
         "Grows (or shrinks) an entity on screen while simulating (simulate on first): over `seconds` "
         "(default 8; 0: at once) it goes from the size it has to `size` times the scale the scene gives it, "
         "or `by` times the size it has now (one of the two), about its origin (a character's feet). It "
         "grows by the same share each moment, eased in and out unless `linear`. Nothing is made again as "
         "it grows: it is moved in place, its skin, hit shapes, shadows and the shade it casts on the "
         "world follow (a character's hair too), and a character's cell stays loaded from as far as it is "
         "seen. One walking (walk_to) walks at its size. Its own body and a ragdoll stay the scene's size, "
         "and the camera is not pushed out of it. A cloth and a mirror are refused; at most 256 at once. Growing one already "
         "growing goes on from the size it has. View state, not undoable: the scene keeps the scale it was "
         "given; game saves keep the size; stopping the simulation puts everything back. Returns it as "
         "get_growth's `growing` lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"size", {{"type", "number"}, {"minimum", 0.01}, {"maximum", 1000}, {"description", "Times the scene's scale."}}},
                {"by", {{"type", "number"}, {"minimum", 0.001}, {"maximum", 1000}, {"description", "Times the size it has now."}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 3600}}},
                {"linear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr || state.physics == nullptr) return CommandResult::failure("growing is not available");
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             if (args.contains("size") == args.contains("by")) return CommandResult::failure("give one of size or by");
             const world::EntityId id = args["id"].get<world::EntityId>();
             // (Another scene or run of the simulation since: what grew in the last is gone before its sizes are read.)
             state.growth->follow(state.scene, true, state.physics->runs());
             const float to = args.contains("size") ? args["size"].get<float>()
                                                    : state.growth->size(id) * args["by"].get<float>();
             if (!std::isfinite(to) || to < GrowthState::k_least_size || to > GrowthState::k_most_size) {
                 return CommandResult::failure("that would be " + std::to_string(to) + " times the scene's scale (0.01 to 1000)");
             }
             const double seconds = args.contains("seconds") ? args["seconds"].get<double>() : 8.0;
             const bool linear = args.contains("linear") && args["linear"].get<bool>();
             const std::string error = state.growth->grow(state.scene, id, to, seconds, linear);
             if (!error.empty()) return CommandResult::failure(error);
             const GrowthState::Growth* g = state.growth->find(id); // (none: the scene's size at once)
             return CommandResult::success(growth_json(state.scene, id, g != nullptr ? *g : GrowthState::Growth{}));
         }});
    add(registry,
        {"stop_growth",
         "Ends a growing entity's spurt at the size it has now; with `reset`, puts it back to the scene's "
         "size at once (one whose entity is gone too). Without `id`: every one. Returns `stopped` (their "
         "ids) and `reset`. View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"id", id_schema()}, {"reset", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr) return CommandResult::failure("growing is not available");
             follow(state);
             const bool reset = args.contains("reset") && args["reset"].get<bool>();
             std::vector<world::EntityId> ids;
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 if (state.growth->find(id) == nullptr) return CommandResult::failure("entity " + std::to_string(id) + " has not grown");
                 ids.push_back(id);
             } else {
                 for (const auto& [id, g] : state.growth->growing()) ids.push_back(id);
             }
             Json stopped = Json::array();
             for (const world::EntityId id : ids) {
                 if (reset) {
                     if (state.growth->reset(id)) stopped.push_back(id);
                 } else if (state.growth->stop(id)) {
                     stopped.push_back(id);
                 }
             }
             return CommandResult::success(Json{{"stopped", std::move(stopped)}, {"reset", reset}});
         }});
    add(registry,
        {"get_growth",
         "What has grown: `growing`, each entity given a size of its own (one whose entity is gone for now "
         "too), with its `size` (times the scene's scale), the `scale` it is drawn at (while its entity is "
         "in), whether a spurt is under way (`growing`) and the spurt (`from`, `to`, `seconds`, `elapsed`, "
         "`linear`). With `id`, that one alone (size 1 for one that has not grown).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"id", id_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr) return CommandResult::failure("growing is not available");
             follow(state);
             Json list = Json::array();
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 const GrowthState::Growth* g = state.growth->find(id);
                 if (g == nullptr && state.scene.find(id) == nullptr) return CommandResult::failure("no such entity");
                 list.push_back(growth_json(state.scene, id, g != nullptr ? *g : GrowthState::Growth{}));
             } else {
                 for (const auto& [id, g] : state.growth->growing()) list.push_back(growth_json(state.scene, id, g));
             }
             return CommandResult::success(Json{{"growing", std::move(list)}});
         }});
    add(registry,
        {"growth_pulse",
         "A growth pulse on an entity while simulating (simulate on first): its size surges `by` times "
         "(set_growth_pulse; default 1.12) in a moment, eased out, its soft parts swell out and settle "
         "(a character's breasts, thighs, calves and upper arms, by its joints), a glow washes over its skin "
         "(rim, winding lines, a band climbing from its feet to its head, a hot core), a light of that colour "
         "shines from its middle, sparkles rise and a haze of light hangs round it, stones and dust jump at its "
         "feet, the player's view shakes and the pulse is heard (lower and longer the larger it is). About "
         "three seconds; another while one runs stacks (each is `by` more, the glows and swells add up). "
         "View state, as grow. Returns its growth (get_growth's) and `pulses` (running on it).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr || state.pulses == nullptr || state.physics == nullptr) {
                 return CommandResult::failure("growth pulses are not available");
             }
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             const world::EntityId id = args["id"].get<world::EntityId>();
             state.growth->follow(state.scene, true, state.physics->runs());
             const std::string error = state.pulses->pulse(state.scene, *state.growth, id, state.physics->runs());
             if (!error.empty()) return CommandResult::failure(error);
             const GrowthState::Growth* g = state.growth->find(id);
             Json out = growth_json(state.scene, id, g != nullptr ? *g : GrowthState::Growth{});
             const auto now = state.pulses->pulsing().find(id);
             out["pulses"] = now != state.pulses->pulsing().end() ? now->second.pulses : 0;
             return CommandResult::success(std::move(out));
         }});
    const auto number = [](double lo, double hi, const char* says) {
        return Json{{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", says}};
    };
    add(registry,
        {"set_growth_pulse",
         "How growth pulses look, sound and grow (each given changes; the rest stay): `by` (times the size "
         "each pulse, 0.5 to 4), `surge_seconds` (the size's surge), `seconds` (the whole pulse), `color` "
         "(linear rgb, 0 to 1), `glow` (the skin's glow at its height), `swell` (the breasts' swell at its "
         "height, a share; thighs and arms less), and times as many or as strong: `sparkles`, `debris`, "
         "`light`, `sound`, `shake` (0: none); `voices` (sounds of her voice, load_sound's names: one at random "
         "as each pulse starts, never twice running), `voice` (its loudness) and `voice_pitch` (her voice's "
         "pitch by her size, speak's too: -0.15 deepens it, 0.07 rises as she grows huge). View state. "
         "Returns them all, as get_growth_pulses.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"by", number(0.5, 4, "Times the size each pulse.")},
                {"surge_seconds", number(0.05, 10, "Seconds the size surges over.")},
                {"seconds", number(0.5, 20, "Seconds the whole pulse lasts.")},
                {"color", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"glow", number(0, 100, "The skin's glow at its height.")},
                {"swell", number(0, 1, "The breasts' swell at its height, a share.")},
                {"sparkles", number(0, 4, "Times as many.")},
                {"debris", number(0, 4, "Times as many stones and as much dust.")},
                {"light", number(0, 4, "Times as bright.")},
                {"sound", number(0, 4, "Times as loud.")},
                {"shake", number(0, 4, "Times the view's shake.")},
                {"jiggle", number(0, 3, "Times the throb through her soft parts (breasts, buttocks, belly, thighs) as a pulse starts.")},
                {"voices", {{"type", "array"}, {"maxItems", 32}, {"items", {{"type", "string"}}},
                            {"description", "Sounds (load_sound's names) of her voice: one at random as each pulse starts, never the same twice running. Empty: none."}}},
                {"voice", number(0, 4, "Her voice's loudness, times a person's (her size on top).")},
                {"voice_pitch", number(-0.5, 0.5, "Her voice's pitch by her size (speak's too): its rate is her size to this power (default -0.15: deeper; 0.07: higher as she grows huge).")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.pulses == nullptr) return CommandResult::failure("growth pulses are not available");
             GrowthPulses::Look l = state.pulses->look();
             const auto take = [&args](const char* key, float& v) {
                 if (args.contains(key)) v = args[key].get<float>();
             };
             take("by", l.by);
             take("surge_seconds", l.surge_seconds);
             take("seconds", l.seconds);
             take("glow", l.glow);
             take("swell", l.swell);
             take("sparkles", l.sparkles);
             take("debris", l.debris);
             take("light", l.light);
             take("sound", l.sound);
             take("shake", l.shake);
             take("jiggle", l.jiggle);
             if (args.contains("color")) l.color = {args["color"][0].get<float>(), args["color"][1].get<float>(), args["color"][2].get<float>()};
             take("voice", l.voice);
             if (args.contains("voices")) {
                 l.voices.clear();
                 for (const Json& name : args["voices"]) {
                     const std::string n = name.get<std::string>();
                     if (state.audio != nullptr && !state.audio->find(n)) return CommandResult::failure("no sound named '" + n + "' (load_sound first)");
                     l.voices.push_back(n);
                 }
             }
             if (args.contains("voice_pitch")) {
                 if (state.audio == nullptr) return CommandResult::failure("audio is not available");
                 state.audio->voice_pitch = args["voice_pitch"].get<float>();
             }
             state.pulses->set_look(l);
             return CommandResult::success(pulse_look_json(state, *state.pulses));
         }});
    add(registry,
        {"get_growth_pulses",
         "Growth pulses: how they look (set_growth_pulse's values), `count` (started, ever) and `pulsing`: "
         "each entity with pulses running, how many (`pulses`) and what they add up to now (shares of one "
         "pulse's height: `glow`, `lines`, `core`, `band` and `band_at` (0 its feet, 1 its head), `swell`, `light`).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.pulses == nullptr) return CommandResult::failure("growth pulses are not available");
             return CommandResult::success(pulse_look_json(state, *state.pulses));
         }});
}

} // namespace giant::editor
