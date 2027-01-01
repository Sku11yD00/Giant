#include "giant/world/effects.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace giant::world {

namespace {

std::string range_text(float minimum, float maximum) {
    char text[64];
    std::snprintf(text, sizeof(text), "from %g to %g", static_cast<double>(minimum), static_cast<double>(maximum));
    return text;
}

// Empty when `v` is finite and within [minimum, maximum].
std::string number(const char* what, float v, float minimum, float maximum) {
    if (!std::isfinite(v) || v < minimum || v > maximum) return std::string(what) + " must be " + range_text(minimum, maximum);
    return {};
}

std::string vec(const char* what, const Vec3& v, float minimum, float maximum) {
    for (const float c : {v.x, v.y, v.z}) {
        if (!std::isfinite(c) || c < minimum || c > maximum) {
            return std::string(what) + " values must be " + range_text(minimum, maximum);
        }
    }
    return {};
}

std::optional<std::string> first(std::initializer_list<std::string> problems) {
    for (const std::string& p : problems) {
        if (!p.empty()) return p;
    }
    return std::nullopt;
}

ParticleLook look(const char* name) {
    ParticleLook l;
    l.name = name;
    return l;
}

std::vector<ParticleLook> make_looks() {
    std::vector<ParticleLook> out;
    {
        ParticleLook l = look("smoke"); // grey, rising and spreading, carried off by the wind
        l.life_min = 6.0f;
        l.life_max = 10.0f;
        l.size_start = 0.6f;
        l.size_end = 4.0f;
        l.color_start = {0.32f, 0.31f, 0.30f};
        l.color_end = {0.45f, 0.45f, 0.45f};
        l.opacity_start = 0.55f;
        l.opacity_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 0.6f;
        l.drag = 0.8f;
        l.wobble = 0.6f;
        l.soft = 1.0f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("fire"); // flames: licking tongues, short-lived, shrinking as they rise
        l.form = ParticleForm::flame;
        l.life_min = 0.45f;
        l.life_max = 1.0f;
        l.size_start = 0.5f;
        l.size_end = 0.22f;
        l.color_start = {0.1f, 0.06f, 0.03f};
        l.color_end = {0.05f, 0.05f, 0.05f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.emissive = {3.0f, 1.4f, 0.12f};
        l.emissive_end = 0.75f;
        l.gravity = 0.0f;
        l.buoyancy = 5.0f;
        l.drag = 2.0f;
        l.wind = 0.5f;
        l.wobble = 0.1f;
        l.lit = false;
        l.soft = 0.12f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("sparks"); // hot metal: thin glowing streaks that fall and die out
        l.life_min = 0.4f;
        l.life_max = 1.0f;
        l.size_start = 0.03f;
        l.size_end = 0.01f;
        l.color_start = {1.0f, 0.6f, 0.2f};
        l.color_end = {0.3f, 0.1f, 0.05f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f; // dies out with its glow (unlit: no glow left would be a black streak)
        l.emissive = {20.0f, 8.0f, 2.0f};
        l.emissive_end = 0.1f;
        l.drag = 0.5f;
        l.wind = 0.2f;
        l.form = ParticleForm::streak;
        l.lit = false;
        l.soft = 0.05f;
        l.collide = ParticleCollision::bounce; // (skitter off floors and walls, then lie glowing out)
        l.bounce = 0.35f;
        l.friction = 0.4f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("dust_kick"); // dry earth kicked up: tan, spreading, settling slowly
        l.life_min = 1.5f;
        l.life_max = 3.0f;
        l.size_start = 0.3f;
        l.size_end = 1.5f;
        l.color_start = {0.45f, 0.40f, 0.33f};
        l.color_end = {0.50f, 0.46f, 0.40f};
        l.opacity_start = 0.5f;
        l.opacity_end = 0.0f;
        l.gravity = 0.05f;
        l.drag = 2.0f;
        l.wobble = 0.2f;
        l.soft = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("spray"); // water thrown up: pale drops that fall back
        l.life_min = 0.6f;
        l.life_max = 1.2f;
        l.size_start = 0.05f;
        l.size_end = 0.25f;
        l.color_start = {0.8f, 0.85f, 0.9f};
        l.color_end = {0.85f, 0.88f, 0.9f};
        l.opacity_start = 0.7f;
        l.opacity_end = 0.0f;
        l.drag = 1.0f;
        l.wind = 0.6f;
        l.soft = 0.2f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("bubbles"); // air carried down with what goes into water: it slows, then rises (seen under water only)
        l.life_min = 0.8f;
        l.life_max = 1.3f;
        l.size_start = 0.012f;
        l.size_end = 0.03f;
        l.color_start = {0.85f, 0.95f, 1.0f};
        l.color_end = {0.9f, 0.97f, 1.0f};
        l.opacity_start = 0.75f;
        l.opacity_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 1.4f; // (against the drag: rising at 0.35 m/s)
        l.drag = 4.0f;
        l.wind = 0.0f;
        l.wobble = 0.04f;
        l.soft = 0.02f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("drips"); // water running off what came out of it: a few drops falling
        l.life_min = 0.35f;
        l.life_max = 0.6f;
        l.size_start = 0.009f;
        l.size_end = 0.007f;
        l.color_start = {0.8f, 0.86f, 0.9f};
        l.color_end = {0.8f, 0.86f, 0.9f};
        l.opacity_start = 0.65f;
        l.opacity_end = 0.35f;
        l.form = ParticleForm::streak;
        l.wind = 0.1f;
        l.collide = ParticleCollision::die; // (not through a floor or a bridge)
        l.soft = 0.01f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("mist"); // fine water hanging in the air (a waterfall's foot)
        l.life_min = 4.0f;
        l.life_max = 8.0f;
        l.size_start = 1.0f;
        l.size_end = 5.0f;
        l.color_start = {0.85f, 0.87f, 0.9f};
        l.color_end = {0.85f, 0.87f, 0.9f};
        l.opacity_start = 0.25f;
        l.opacity_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 0.45f; // (rising off the pool in billows; at 0.1, and 0.25, it lay in a low band: PC sandbox3)
        l.drag = 1.0f;
        l.wobble = 0.8f;
        l.soft = 1.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("splash"); // white water churned up at a fall's foot: thick billows rolling off it
        l.life_min = 1.5f;
        l.life_max = 3.0f;
        l.size_start = 0.6f;
        l.size_end = 3.0f;
        l.color_start = {0.97f, 0.98f, 1.0f};
        l.color_end = {0.95f, 0.97f, 1.0f};
        l.opacity_start = 1.0f; // (at 0.75 the ground showed through: beige, like dust, PC water_sandbox4)
        l.opacity_end = 0.0f;
        l.gravity = 0.15f; // (hanging and rolling over the pool: at 0.5 they landed in half a second and sat still)
        l.buoyancy = 0.1f;
        l.drag = 1.5f;
        l.wind = 0.3f;
        l.wobble = 0.3f;
        l.soft = 0.6f;
        out.push_back(l);
    }
    {
        // What a breaker throws off its crest as it lands: a thin white veil of fine spray, gone in a second
        // (the fall's `splash`, billows metres across that hang for three, stood over the surf as a row of
        // round puffs: PC water_ocean11).
        ParticleLook l = look("surf_spray");
        l.life_min = 0.45f;
        l.life_max = 1.1f;
        l.size_start = 0.3f;
        l.size_end = 1.4f;
        l.color_start = {0.97f, 0.98f, 1.0f};
        l.color_end = {0.93f, 0.96f, 1.0f};
        l.opacity_start = 0.8f; // (torn to threads, it covers little)
        l.opacity_end = 0.0f;
        l.gravity = 0.55f;
        l.drag = 2.2f;
        l.wind = 0.8f;
        l.wobble = 0.15f;
        l.soft = 0.35f;
        l.form = ParticleForm::wisp;
        out.push_back(l);
    }
    {
        // What goes into water throws up: a crown of water torn to shreds round it, and the drops flying off that
        // (all of it was `spray`, round white dots however big the thing: PC water_place12).
        ParticleLook l = look("splash_crown");
        l.life_min = 0.35f;
        l.life_max = 0.75f;
        l.size_start = 0.22f;
        l.size_end = 0.6f;
        l.color_start = {0.9f, 0.94f, 0.97f};
        l.color_end = {0.9f, 0.94f, 0.97f};
        l.opacity_start = 0.75f;
        l.opacity_end = 0.0f;
        l.drag = 0.8f;
        l.wind = 0.2f;
        l.wobble = 0.03f;
        l.soft = 0.1f;
        l.form = ParticleForm::wisp;
        out.push_back(l);
    }
    {
        ParticleLook l = look("splash_drops");
        l.life_min = 2.8f; // (longer than a great splash's highest drops fly: gone where they land)
        l.life_max = 3.0f;
        l.size_start = 0.022f;
        l.size_end = 0.012f;
        l.color_start = {0.85f, 0.9f, 0.94f};
        l.color_end = {0.85f, 0.9f, 0.94f};
        l.opacity_start = 0.85f;
        l.opacity_end = 0.4f;
        l.drag = 0.25f;
        l.wind = 0.15f;
        l.soft = 0.02f;
        l.form = ParticleForm::streak;
        l.collide = ParticleCollision::die;
        out.push_back(l);
    }
    {
        ParticleLook l = look("embers"); // glowing flecks drifting up from a fire
        l.life_min = 2.0f;
        l.life_max = 4.0f;
        l.size_start = 0.04f;
        l.size_end = 0.02f;
        l.color_start = {0.1f, 0.05f, 0.02f};
        l.color_end = {0.05f, 0.05f, 0.05f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.emissive = {6.0f, 1.8f, 0.3f};
        l.emissive_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 0.8f;
        l.drag = 1.5f;
        l.wobble = 0.4f;
        l.lit = false;
        l.soft = 0.05f;
        l.collide = ParticleCollision::die; // (gone against a ceiling or wall)
        out.push_back(l);
    }
    {
        ParticleLook l = look("pulse_sparkle"); // a giant's growth pulse: bright pink flecks rising off her skin
        l.life_min = 0.8f;
        l.life_max = 1.8f;
        l.size_start = 0.035f;
        l.size_end = 0.01f;
        l.color_start = {0.0f, 0.0f, 0.0f};
        l.color_end = {0.0f, 0.0f, 0.0f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.emissive = {9.0f, 1.6f, 4.5f};
        l.emissive_end = 0.1f;
        l.gravity = 0.0f;
        l.buoyancy = 0.6f;
        l.drag = 2.0f;
        l.wind = 0.3f;
        l.wobble = 0.15f;
        l.lit = false;
        l.soft = 0.01f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("pulse_aura"); // the haze of light round her as a pulse goes through
        l.life_min = 0.5f;
        l.life_max = 0.9f;
        l.size_start = 0.5f;
        l.size_end = 0.9f;
        l.color_start = {0.0f, 0.0f, 0.0f};
        l.color_end = {0.0f, 0.0f, 0.0f};
        l.opacity_start = 0.18f;
        l.opacity_end = 0.0f;
        l.emissive = {2.4f, 0.35f, 1.1f};
        l.emissive_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 0.2f;
        l.drag = 4.0f;
        l.wind = 0.0f;
        l.lit = false;
        l.soft = 0.4f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("debris_chips"); // bits of stone or wood knocked off: thrown and falling
        l.life_min = 1.0f;
        l.life_max = 2.0f;
        l.size_start = 0.06f;
        l.size_end = 0.06f;
        l.color_start = {0.35f, 0.32f, 0.28f};
        l.color_end = {0.35f, 0.32f, 0.28f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f; // those lying on the ground fade, not vanish
        l.drag = 0.2f;
        l.wind = 0.1f;
        l.form = ParticleForm::streak;
        l.soft = 0.02f;
        l.collide = ParticleCollision::bounce;
        l.bounce = 0.3f;
        l.friction = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("splinters"); // wood torn off by a shot: pale brown slivers thrown and falling
        l.life_min = 1.0f;
        l.life_max = 2.0f;
        l.size_start = 0.05f;
        l.size_end = 0.05f;
        l.color_start = {0.45f, 0.33f, 0.2f};
        l.color_end = {0.45f, 0.33f, 0.2f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.drag = 0.3f;
        l.wind = 0.1f;
        l.form = ParticleForm::streak;
        l.soft = 0.02f;
        l.collide = ParticleCollision::bounce;
        l.bounce = 0.25f;
        l.friction = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("brick_chips"); // bits of fired clay
        l.life_min = 1.2f;
        l.life_max = 2.6f;
        l.size_start = 0.06f;
        l.size_end = 0.06f;
        l.color_start = {0.42f, 0.17f, 0.1f};
        l.color_end = {0.42f, 0.17f, 0.1f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.drag = 0.2f;
        l.wind = 0.1f;
        l.form = ParticleForm::streak;
        l.soft = 0.02f;
        l.collide = ParticleCollision::bounce;
        l.bounce = 0.3f;
        l.friction = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("plaster_chips"); // flakes of plaster and board
        l.life_min = 1.2f;
        l.life_max = 2.6f;
        l.size_start = 0.05f;
        l.size_end = 0.05f;
        l.color_start = {0.72f, 0.7f, 0.66f};
        l.color_end = {0.72f, 0.7f, 0.66f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.drag = 0.2f;
        l.wind = 0.1f;
        l.form = ParticleForm::streak;
        l.soft = 0.02f;
        l.collide = ParticleCollision::bounce;
        l.bounce = 0.15f;
        l.friction = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("glass_shards"); // slivers of glass, bright where they catch the light
        l.life_min = 1.2f;
        l.life_max = 2.6f;
        l.size_start = 0.035f;
        l.size_end = 0.035f;
        l.color_start = {0.75f, 0.85f, 0.85f};
        l.color_end = {0.75f, 0.85f, 0.85f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.drag = 0.2f;
        l.wind = 0.1f;
        l.form = ParticleForm::streak;
        l.soft = 0.02f;
        l.collide = ParticleCollision::bounce;
        l.bounce = 0.35f;
        l.friction = 0.5f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("break_dust"); // ground concrete and stone out of an opening crack
        l.life_min = 1.8f;
        l.life_max = 4.5f;
        l.size_start = 0.35f;
        l.size_end = 2.2f;
        l.color_start = {0.42f, 0.41f, 0.39f};
        l.color_end = {0.5f, 0.49f, 0.47f};
        l.opacity_start = 0.55f;
        l.opacity_end = 0.0f;
        l.gravity = 0.03f;
        l.drag = 2.2f;
        l.wobble = 0.25f;
        l.soft = 0.6f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("brick_dust"); // the same out of brickwork: redder
        l.life_min = 1.8f;
        l.life_max = 4.5f;
        l.size_start = 0.35f;
        l.size_end = 2.2f;
        l.color_start = {0.44f, 0.29f, 0.23f};
        l.color_end = {0.5f, 0.42f, 0.37f};
        l.opacity_start = 0.55f;
        l.opacity_end = 0.0f;
        l.gravity = 0.03f;
        l.drag = 2.2f;
        l.wobble = 0.25f;
        l.soft = 0.6f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("plaster_dust"); // and out of plaster and drywall: near white
        l.life_min = 1.8f;
        l.life_max = 4.5f;
        l.size_start = 0.35f;
        l.size_end = 2.2f;
        l.color_start = {0.68f, 0.67f, 0.64f};
        l.color_end = {0.7f, 0.69f, 0.67f};
        l.opacity_start = 0.55f;
        l.opacity_end = 0.0f;
        l.gravity = 0.03f;
        l.drag = 2.2f;
        l.wobble = 0.25f;
        l.soft = 0.6f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("explosion"); // the ball of fire: bright at once, black smoke in a second
        l.form = ParticleForm::fireball;
        l.life_min = 0.45f;
        l.life_max = 1.2f;
        l.size_start = 0.6f;
        l.size_end = 1.9f;
        l.color_start = {0.05f, 0.045f, 0.04f};
        l.color_end = {0.10f, 0.095f, 0.09f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.emissive = {30.0f, 14.0f, 1.2f};
        l.emissive_end = 0.0f;
        l.gravity = 0.0f;
        l.buoyancy = 2.5f;
        l.drag = 4.0f;
        l.soft = 0.6f;
        out.push_back(l);
    }
    {
        // What fills a room (SmokeState): a metre across at birth (its puffs say how big), hardly moving by
        // itself, since the smoke's own cells carry it. room_dust: the same off broken masonry.
        ParticleLook l = look("room_smoke");
        l.life_min = 2.0f;
        l.life_max = 3.0f;
        l.size_start = 1.0f;
        l.size_end = 1.3f;
        l.color_start = {0.20f, 0.195f, 0.19f};
        l.color_end = {0.26f, 0.255f, 0.25f};
        l.opacity_start = 0.4f;
        l.opacity_end = 0.0f;
        l.gravity = 0.0f;
        l.wind = 0.0f;
        l.wobble = 0.15f;
        l.soft = 0.8f;
        out.push_back(l);
        l.name = "room_dust";
        l.color_start = {0.50f, 0.47f, 0.43f};
        l.color_end = {0.56f, 0.53f, 0.49f};
        l.opacity_start = 0.36f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("blast_smoke"); // what is left of it: dark, rising, thinning
        l.life_min = 3.0f;
        l.life_max = 7.0f;
        l.size_start = 0.6f;
        l.size_end = 3.5f;
        l.color_start = {0.09f, 0.085f, 0.08f};
        l.color_end = {0.26f, 0.25f, 0.24f};
        l.opacity_start = 0.6f;
        l.opacity_end = 0.0f;
        l.gravity = -0.03f;
        l.drag = 1.8f;
        l.wobble = 0.3f;
        l.soft = 0.8f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("leaves"); // shaken off a falling tree: fluttering down, carried by the wind
        l.life_min = 4.0f;
        l.life_max = 7.0f;
        l.size_start = 0.07f;
        l.size_end = 0.07f;
        l.color_start = {0.16f, 0.24f, 0.07f};
        l.color_end = {0.3f, 0.25f, 0.1f};
        l.opacity_start = 1.0f;
        l.opacity_end = 0.0f;
        l.gravity = 0.15f;
        l.drag = 2.0f;
        l.wobble = 0.5f;
        l.soft = 0.02f;
        l.collide = ParticleCollision::stick; // (settle on roofs, branches and the ground)
        out.push_back(l);
    }
    {
        ParticleLook l = look("rain_splash"); // a raindrop's crown off the ground: tiny drops hopping up
        l.life_min = 0.15f;
        l.life_max = 0.3f;
        l.size_start = 0.015f;
        l.size_end = 0.01f;
        l.color_start = {0.75f, 0.8f, 0.85f};
        l.color_end = {0.75f, 0.8f, 0.85f};
        l.opacity_start = 0.6f;
        l.opacity_end = 0.0f;
        l.form = ParticleForm::streak;
        l.wind = 0.2f;
        l.soft = 0.01f;
        out.push_back(l);
    }
    {
        ParticleLook l = look("grit"); // dust and grit blown along the ground in a storm
        l.life_min = 1.5f;
        l.life_max = 3.0f;
        l.size_start = 0.15f;
        l.size_end = 1.2f;
        l.color_start = {0.36f, 0.31f, 0.24f};
        l.color_end = {0.4f, 0.35f, 0.28f};
        l.opacity_start = 0.2f;
        l.opacity_end = 0.0f;
        l.gravity = 0.05f;
        l.drag = 3.0f;
        l.wobble = 0.3f;
        l.form = ParticleForm::wisp; // (torn to shreds: round puffs read as balls of wool)
        l.soft = 0.3f;
        out.push_back(l);
    }
    return out;
}

Emitter emitter(const char* look_name, float rate, u32 burst, float cone, float speed_min, float speed_max, bool ground) {
    Emitter e;
    e.look = look_name;
    e.rate = rate;
    e.burst = burst;
    e.cone_degrees = cone;
    e.speed_min = speed_min;
    e.speed_max = speed_max;
    e.ground = ground;
    return e;
}

std::vector<Effect> make_effects() {
    std::vector<Effect> out;
    {
        Effect f{"smoke", {}, 10.0f, {}};
        Emitter e = emitter("smoke", 6.0f, 0, 15.0f, 0.5f, 1.0f, false);
        e.shape = EmitterShape::disc;
        e.size = {0.3f, 0.0f, 0.0f};
        f.emitters.push_back(e);
        out.push_back(f);
    }
    {
        Effect f{"fire", {}, 10.0f, {}};
        Emitter flames = emitter("fire", 40.0f, 0, 20.0f, 0.3f, 0.8f, false);
        flames.shape = EmitterShape::disc;
        flames.size = {0.3f, 0.0f, 0.0f};
        Emitter embers = emitter("embers", 3.0f, 0, 25.0f, 0.5f, 1.5f, false);
        embers.shape = EmitterShape::disc;
        embers.size = {0.3f, 0.0f, 0.0f};
        Emitter smoke = emitter("smoke", 3.0f, 0, 15.0f, 0.5f, 1.0f, false);
        smoke.offset = {0.0f, 1.0f, 0.0f};
        smoke.size_scale = 0.6f;
        f.emitters = {flames, embers, smoke};
        f.light.on = true; // its glow, flickering (the defaults: firelight)
        out.push_back(f);
    }
    out.push_back({"sparks", {emitter("sparks", 0.0f, 40, 60.0f, 3.0f, 8.0f, true)}, 0.0f, {}});
    {
        Emitter e = emitter("dust_kick", 0.0f, 12, 70.0f, 0.5f, 2.0f, true);
        e.shape = EmitterShape::sphere;
        e.size = {0.2f, 0.0f, 0.0f};
        out.push_back({"dust_kick", {e}, 0.0f, {}});
    }
    out.push_back({"spray", {emitter("spray", 0.0f, 60, 25.0f, 3.0f, 6.0f, true)}, 0.0f, {}});
    {
        Emitter e = emitter("bubbles", 0.0f, 220, 50.0f, 1.0f, 4.0f, false);
        e.shape = EmitterShape::sphere;
        e.size = {0.15f, 0.0f, 0.0f};
        e.offset = {0.0f, -0.4f, 0.0f}; // (gone before they are back at the surface)
        e.direction = {0.0f, -1.0f, 0.0f};
        out.push_back({"bubbles", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("drips", 0.0f, 3, 30.0f, 0.0f, 0.3f, true);
        e.shape = EmitterShape::sphere;
        e.size = {0.08f, 0.0f, 0.0f};
        e.direction = {0.0f, -1.0f, 0.0f};
        out.push_back({"drips", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("surf_spray", 0.0f, 8, 45.0f, 1.5f, 4.0f, true);
        e.shape = EmitterShape::sphere;
        e.size = {0.5f, 0.0f, 0.0f};
        out.push_back({"surf_spray", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("splash_crown", 0.0f, 16, 30.0f, 1.5f, 3.0f, true);
        e.shape = EmitterShape::disc;
        e.size = {0.4f, 0.0f, 0.0f};
        out.push_back({"splash_crown", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("splash_drops", 0.0f, 50, 35.0f, 1.5f, 4.0f, true);
        e.shape = EmitterShape::disc;
        e.size = {0.4f, 0.0f, 0.0f};
        out.push_back({"splash_drops", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("mist", 8.0f, 0, 180.0f, 0.1f, 0.4f, false);
        e.shape = EmitterShape::box;
        e.size = {2.0f, 0.5f, 2.0f};
        out.push_back({"mist", {e}, 10.0f, {}});
    }
    {
        Emitter e = emitter("splash", 0.0f, 12, 60.0f, 2.0f, 5.0f, true);
        e.shape = EmitterShape::disc;
        e.size = {1.0f, 0.0f, 0.0f};
        out.push_back({"splash", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("embers", 4.0f, 0, 25.0f, 0.5f, 1.5f, false);
        e.shape = EmitterShape::disc;
        e.size = {0.4f, 0.0f, 0.0f};
        out.push_back({"embers", {e}, 10.0f, {}});
    }
    for (const char* name : {"room_smoke", "room_dust"}) {
        Emitter e = emitter(name, 6.0f, 0, 180.0f, 0.0f, 0.15f, false);
        e.shape = EmitterShape::sphere;
        e.size = {1.0f, 0.0f, 0.0f};
        e.size_scale = 1.5f;
        out.push_back({name, {e}, 10.0f, {}});
    }
    out.push_back({"debris_chips", {emitter("debris_chips", 0.0f, 24, 60.0f, 2.0f, 6.0f, true)}, 0.0f, {}});
    out.push_back({"splinters", {emitter("splinters", 0.0f, 16, 50.0f, 2.0f, 6.0f, true)}, 0.0f, {}});
    out.push_back({"brick_chips", {emitter("brick_chips", 0.0f, 24, 60.0f, 2.0f, 6.0f, true)}, 0.0f, {}});
    out.push_back({"plaster_chips", {emitter("plaster_chips", 0.0f, 20, 60.0f, 1.0f, 4.0f, true)}, 0.0f, {}});
    out.push_back({"glass_shards", {emitter("glass_shards", 0.0f, 40, 70.0f, 1.5f, 5.0f, true)}, 0.0f, {}});
    out.push_back({"break_dust", {emitter("break_dust", 0.0f, 10, 90.0f, 0.5f, 2.5f, true)}, 0.0f, {}});
    out.push_back({"brick_dust", {emitter("brick_dust", 0.0f, 10, 90.0f, 0.5f, 2.5f, true)}, 0.0f, {}});
    out.push_back({"plaster_dust", {emitter("plaster_dust", 0.0f, 10, 90.0f, 0.5f, 2.5f, true)}, 0.0f, {}});
    {
        Effect f{"explosion", {}, 0.0f, {}};
        Emitter ball = emitter("explosion", 0.0f, 24, 150.0f, 2.0f, 9.0f, false);
        ball.shape = EmitterShape::sphere;
        ball.size = {0.3f, 0.0f, 0.0f};
        Emitter sparks = emitter("sparks", 0.0f, 40, 120.0f, 6.0f, 18.0f, true);
        Emitter smoke = emitter("blast_smoke", 0.0f, 24, 150.0f, 0.5f, 4.0f, false);
        smoke.shape = EmitterShape::sphere;
        smoke.size = {0.5f, 0.0f, 0.0f};
        f.emitters = {ball, sparks, smoke};
        f.light.on = true; // the flash
        out.push_back(f);
    }
    {
        Emitter e = emitter("blast_smoke", 0.0f, 24, 150.0f, 0.5f, 4.0f, false);
        e.shape = EmitterShape::sphere;
        e.size = {0.5f, 0.0f, 0.0f};
        out.push_back({"blast_smoke", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("leaves", 0.0f, 60, 180.0f, 0.5f, 2.0f, true);
        e.shape = EmitterShape::sphere;
        e.size = {3.0f, 0.0f, 0.0f};
        out.push_back({"leaves", {e}, 0.0f, {}});
    }
    out.push_back({"rain_splash", {emitter("rain_splash", 0.0f, 3, 50.0f, 0.8f, 1.6f, true)}, 0.0f, {}});
    {
        Emitter e = emitter("grit", 20.0f, 0, 60.0f, 0.2f, 1.0f, false);
        e.shape = EmitterShape::disc;
        e.size = {2.0f, 0.0f, 0.0f};
        out.push_back({"grit", {e}, 5.0f, {}});
    }
    {
        Emitter e = emitter("pulse_sparkle", 0.0f, 60, 180.0f, 0.2f, 1.2f, false);
        e.shape = EmitterShape::sphere;
        e.size = {0.6f, 0.0f, 0.0f};
        out.push_back({"pulse_sparkle", {e}, 0.0f, {}});
    }
    {
        Emitter e = emitter("pulse_aura", 0.0f, 16, 180.0f, 0.1f, 0.4f, false);
        e.shape = EmitterShape::sphere;
        e.size = {0.5f, 0.0f, 0.0f};
        out.push_back({"pulse_aura", {e}, 0.0f, {}});
    }
    return out;
}

template <typename T>
const T* find_named(std::span<const T> scene, std::span<const T> built_in, std::string_view name) {
    for (const T& t : scene) {
        if (t.name == name) return &t;
    }
    for (const T& t : built_in) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

} // namespace

const char* to_string(ParticleForm form) {
    switch (form) {
    case ParticleForm::streak: return "streak";
    case ParticleForm::wisp: return "wisp";
    case ParticleForm::flame: return "flame";
    case ParticleForm::fireball: return "fireball";
    case ParticleForm::puff: break;
    }
    return "puff";
}

std::optional<ParticleForm> particle_form_from_string(std::string_view name) {
    if (name == "puff") return ParticleForm::puff;
    if (name == "streak") return ParticleForm::streak;
    if (name == "wisp") return ParticleForm::wisp;
    if (name == "flame") return ParticleForm::flame;
    if (name == "fireball") return ParticleForm::fireball;
    return std::nullopt;
}

const char* to_string(ParticleCollision collide) {
    switch (collide) {
    case ParticleCollision::bounce: return "bounce";
    case ParticleCollision::stick: return "stick";
    case ParticleCollision::die: return "die";
    case ParticleCollision::none: break;
    }
    return "none";
}

std::optional<ParticleCollision> particle_collision_from_string(std::string_view name) {
    if (name == "none") return ParticleCollision::none;
    if (name == "bounce") return ParticleCollision::bounce;
    if (name == "stick") return ParticleCollision::stick;
    if (name == "die") return ParticleCollision::die;
    return std::nullopt;
}

const char* to_string(EmitterShape shape) {
    switch (shape) {
    case EmitterShape::point: return "point";
    case EmitterShape::sphere: return "sphere";
    case EmitterShape::box: return "box";
    case EmitterShape::disc: return "disc";
    }
    return "point";
}

std::optional<EmitterShape> emitter_shape_from_string(std::string_view name) {
    for (const EmitterShape s : {EmitterShape::point, EmitterShape::sphere, EmitterShape::box, EmitterShape::disc}) {
        if (name == to_string(s)) return s;
    }
    return std::nullopt;
}

bool effect_name_ok(std::string_view name) { return !name.empty() && name.size() <= k_max_effect_name_bytes; }

std::optional<std::string> check_particle_look(const ParticleLook& l) {
    if (!effect_name_ok(l.name)) return "name must be 1 to " + std::to_string(k_max_effect_name_bytes) + " bytes";
    if (auto bad = first({number("life_min", l.life_min, 0.0f, k_max_look_life),
                          number("life_max", l.life_max, 0.0f, k_max_look_life)})) {
        return bad;
    }
    if (!(l.life_min > 0.0f) || l.life_max < l.life_min) return "life_min must be over 0 and at most life_max";
    return first({number("size_start", l.size_start, 0.0f, k_max_look_size),
                  number("size_end", l.size_end, 0.0f, k_max_look_size),
                  vec("color_start", l.color_start, 0.0f, 1.0f),
                  vec("color_end", l.color_end, 0.0f, 1.0f),
                  number("opacity_start", l.opacity_start, 0.0f, 1.0f),
                  number("opacity_end", l.opacity_end, 0.0f, 1.0f),
                  vec("emissive", l.emissive, 0.0f, k_max_look_light),
                  number("emissive_end", l.emissive_end, 0.0f, 1.0f),
                  number("gravity", l.gravity, -k_max_look_pull, k_max_look_pull),
                  number("buoyancy", l.buoyancy, -k_max_look_buoyancy, k_max_look_buoyancy),
                  number("drag", l.drag, 0.0f, k_max_look_drag),
                  number("wind", l.wind, -k_max_look_pull, k_max_look_pull),
                  number("wobble", l.wobble, 0.0f, k_max_look_size),
                  number("soft", l.soft, 0.0f, k_max_look_size),
                  number("bounce", l.bounce, 0.0f, 1.0f),
                  number("friction", l.friction, 0.0f, 1.0f),
                  l.bounces >= 1 && l.bounces <= k_max_look_bounces
                      ? std::string{}
                      : "bounces must be from 1 to " + std::to_string(k_max_look_bounces),
                  (l.collide == ParticleCollision::none || l.collide == ParticleCollision::bounce ||
                   l.collide == ParticleCollision::stick || l.collide == ParticleCollision::die)
                      ? std::string{}
                      : std::string("collide must be none, bounce, stick or die"),
                  (l.form == ParticleForm::puff || l.form == ParticleForm::streak || l.form == ParticleForm::wisp || l.form == ParticleForm::flame ||
                   l.form == ParticleForm::fireball)
                      ? std::string{}
                      : std::string("form must be puff, streak, wisp, flame or fireball")});
}

std::optional<std::string> check_emitter(const Emitter& e) {
    if (!effect_name_ok(e.look)) return "look must be 1 to " + std::to_string(k_max_effect_name_bytes) + " bytes";
    if (e.burst > k_max_emitter_burst) return "burst must be from 0 to " + std::to_string(k_max_emitter_burst);
    if (auto bad = first({number("rate", e.rate, 0.0f, k_max_emitter_rate),
                          vec("size", e.size, 0.0f, k_max_emitter_reach),
                          vec("offset", e.offset, -k_max_emitter_reach, k_max_emitter_reach),
                          vec("direction", e.direction, -1.0e6f, 1.0e6f),
                          number("cone_degrees", e.cone_degrees, 0.0f, 180.0f),
                          number("speed_min", e.speed_min, 0.0f, k_max_emitter_speed),
                          number("speed_max", e.speed_max, 0.0f, k_max_emitter_speed),
                          number("size_scale", e.size_scale, 0.0f, 1000.0f)})) {
        return bad;
    }
    if (e.shape != EmitterShape::point && e.shape != EmitterShape::sphere && e.shape != EmitterShape::box &&
        e.shape != EmitterShape::disc) {
        return "shape must be point, sphere, box or disc";
    }
    if (length_squared(e.direction) < 1e-12f) return "direction must not be zero";
    if (e.speed_max < e.speed_min) return "speed_min must be at most speed_max";
    if (!(e.size_scale > 0.0f)) return "size_scale must be over 0";
    return std::nullopt;
}

std::optional<std::string> check_effect_light(const EffectLight& l) {
    return first({vec("color", l.color, 0.0f, 1.0f),
                  number("intensity", l.intensity, 0.0f, k_max_effect_light_intensity),
                  number("range", l.range, 0.1f, k_max_effect_light_range),
                  vec("offset", l.offset, -k_max_emitter_reach, k_max_emitter_reach),
                  number("flicker", l.flicker, 0.0f, 1.0f),
                  number("source_radius", l.source_radius, 0.0f, 10.0f),
                  number("shadow_near", l.shadow_near, 0.01f, 10.0f)});
}

float effect_flicker(float flicker, double seconds, u64 seed) {
    if (!(flicker > 0.0f)) return 1.0f;
    if (!std::isfinite(seconds)) seconds = 0.0;
    // Phases from the seed (splitmix64), frequencies apart so it never repeats soon.
    u64 z = seed + 0x9e3779b97f4a7c15ull;
    const auto next = [&] {
        z += 0x9e3779b97f4a7c15ull;
        u64 x = z;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
        x ^= x >> 31;
        return static_cast<double>(x >> 11) * (6.283185307179586 / 9007199254740992.0);
    };
    const double p1 = next(), p2 = next(), p3 = next();
    constexpr double k_tau = 6.283185307179586;
    // (Each sine's turns kept small before the sine: a long clock keeps its precision.)
    const auto wave = [&](double hz, double phase) { return std::sin(k_tau * std::fmod(seconds * hz, 1.0) + phase); };
    const double w = 0.5 * wave(1.7, p1) + 0.3 * wave(4.3, p2) + 0.2 * wave(9.1, p3); // -1 to 1
    const float waver = static_cast<float>(0.5 + 0.5 * w);
    return std::clamp(1.0f - std::min(flicker, 1.0f) * waver, 0.0f, 1.0f);
}

std::optional<std::string> check_effect(const Effect& f) {
    if (!effect_name_ok(f.name)) return "name must be 1 to " + std::to_string(k_max_effect_name_bytes) + " bytes";
    if (f.emitters.empty() || f.emitters.size() > k_max_emitters) {
        return "emitters must be 1 to " + std::to_string(k_max_emitters);
    }
    if (auto bad = first({number("duration", f.duration, 0.0f, k_max_effect_seconds)})) return bad;
    if (auto bad = check_effect_light(f.light)) return "light." + *bad;
    for (usize i = 0; i < f.emitters.size(); ++i) {
        if (auto bad = check_emitter(f.emitters[i])) return "emitters[" + std::to_string(i) + "]." + *bad;
    }
    return std::nullopt;
}

std::optional<std::string> check_entity_effect(const EntityEffect& e) {
    if (e.effect.size() > k_max_effect_name_bytes) {
        return "effect must be at most " + std::to_string(k_max_effect_name_bytes) + " bytes";
    }
    if (e.on && e.effect.empty()) return "effect must name an effect when on";
    if (auto bad = first({number("rate", e.rate, 0.0f, k_max_effect_rate_scale)})) return bad;
    return std::nullopt;
}

std::span<const ParticleLook> built_in_particle_looks() {
    static const std::vector<ParticleLook> looks = make_looks();
    return looks;
}

std::span<const Effect> built_in_effects() {
    static const std::vector<Effect> effects = make_effects();
    return effects;
}

const ParticleLook* find_particle_look(std::span<const ParticleLook> scene, std::string_view name) {
    return find_named(scene, built_in_particle_looks(), name);
}

const Effect* find_effect(std::span<const Effect> scene, std::string_view name) {
    return find_named(scene, built_in_effects(), name);
}

} // namespace giant::world
