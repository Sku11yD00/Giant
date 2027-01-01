// The clock's sky: the sun by the date, the hour and the latitude, the
// moon by its phase, the stars' turn, the time moving on, and the light.
#include "giant/world/clock.h"

#include "giant_test.h"

#include <limits>
#include <algorithm>
#include <cmath>

using namespace giant;
using namespace giant::world;

namespace {

Clock at(double hours, i32 day, float latitude, float north = 0.0f) {
    Clock c;
    c.on = true;
    c.hours = hours;
    c.day = day;
    c.latitude = latitude;
    c.north_degrees = north;
    return c;
}

bool near(float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; }

} // namespace

GIANT_TEST("clock: the sun at noon stands 90 - latitude up at the equinox, solstices tilt it 23.4 degrees") {
    for (const float lat : {0.0f, 30.0f, 51.5f, -33.9f}) {
        const SkyBodies b = sky_bodies(at(12.0, 80, lat));
        GIANT_CHECK(near(b.sun_elevation_degrees, 90.0f - std::fabs(lat), 1.0f));
        // Due south from the north, due north from the south.
        if (lat > 1.0f) GIANT_CHECK(near(b.sun_azimuth_degrees, 180.0f, 1.0f));
        if (lat < -1.0f) GIANT_CHECK(b.sun_azimuth_degrees < 1.0f || b.sun_azimuth_degrees > 359.0f);
    }
    GIANT_CHECK(near(sky_bodies(at(12.0, 172, 40.0f)).sun_elevation_degrees, 73.4f, 1.0f)); // midsummer
    GIANT_CHECK(near(sky_bodies(at(12.0, 355, 40.0f)).sun_elevation_degrees, 26.6f, 1.0f)); // midwinter
    // Midnight: under the horizon (save the midsummer arctic: the midnight sun).
    GIANT_CHECK(sky_bodies(at(0.0, 80, 40.0f)).sun_elevation_degrees < -45.0f);
    GIANT_CHECK(sky_bodies(at(0.0, 172, 75.0f)).sun_elevation_degrees > 0.0f);
}

GIANT_TEST("clock: the sun rises in the east about six and sets in the west, and north_degrees turns the world") {
    const SkyBodies rise = sky_bodies(at(6.0, 80, 45.0f));
    GIANT_CHECK(near(rise.sun_elevation_degrees, 0.0f, 1.5f));
    GIANT_CHECK(near(rise.sun_azimuth_degrees, 90.0f, 1.5f));
    GIANT_CHECK(rise.sun.x > 0.99f); // world +X is east
    const SkyBodies set = sky_bodies(at(18.0, 80, 45.0f));
    GIANT_CHECK(near(set.sun_azimuth_degrees, 270.0f, 1.5f));
    // Summer: rising north of east, up longer.
    GIANT_CHECK(sky_bodies(at(6.0, 172, 45.0f)).sun_elevation_degrees > 5.0f);
    GIANT_CHECK(sky_bodies(at(6.0, 172, 45.0f)).sun_azimuth_degrees < 80.0f);
    // The world's -Z pointing east: the rising sun is straight down -Z.
    const SkyBodies turned = sky_bodies(at(6.0, 80, 45.0f, 90.0f));
    GIANT_CHECK(turned.sun.z < -0.99f);
    GIANT_CHECK(near(turned.sun_elevation_degrees, rise.sun_elevation_degrees, 0.01f));
}

GIANT_TEST("clock: the moon's phase over the month, and where it stands") {
    // New on day 1: by the sun, dark.
    const SkyBodies newm = sky_bodies(at(12.0, 1, 45.0f));
    GIANT_CHECK(newm.moon_lit < 0.01f && dot(newm.moon, newm.sun) > 0.95f);
    // Full about 14.8 days on: opposite the sun, all lit, high at midnight.
    const SkyBodies full = sky_bodies(at(0.0, 16, 45.0f));
    GIANT_CHECK(full.moon_lit > 0.99f && near(full.moon_age, 0.5f, 0.02f));
    // Twelve months a year: the phase carries on over the year's end.
    GIANT_CHECK(std::fabs(sky_bodies(at(23.99, 365, 45.0f)).moon_age - 1.0f) < 0.01f ||
                sky_bodies(at(23.99, 365, 45.0f)).moon_age < 0.01f);
    GIANT_CHECK(dot(full.moon, full.sun) < -0.95f && full.moon_elevation_degrees > 40.0f);
    // A first quarter: half lit, 90 degrees from the sun.
    const SkyBodies quarter = sky_bodies(at(18.0, 8, 45.0f));
    GIANT_CHECK(near(quarter.moon_lit, 0.5f, 0.06f) && std::fabs(dot(quarter.moon, quarter.sun)) < 0.15f);
    // The moon rises about 50 minutes later each day.
    const auto rise_hour = [](i32 day) {
        for (double h = 0.0; h < 24.0; h += 1.0 / 60.0) {
            if (sky_bodies(at(h, day, 0.0f)).moon_elevation_degrees < 0.0f &&
                sky_bodies(at(h + 1.0 / 60.0, day, 0.0f)).moon_elevation_degrees >= 0.0f)
                return h;
        }
        return -1.0;
    };
    const double a = rise_hour(100), b = rise_hour(101);
    GIANT_CHECK(a >= 0.0 && b >= 0.0 && b - a > 0.6 && b - a < 1.1);
}

GIANT_TEST("clock: the stars turn with the hours, the pole star fixed") {
    // The celestial pole stands latitude up, due north.
    const SkyBodies b = sky_bodies(at(22.0, 80, 50.0f));
    const float e = 50.0f * 3.14159265f / 180.0f;
    const Vec3 pole{0.0f, std::sin(e), -std::cos(e)};
    const auto to_sky = [](const SkyBodies& s, const Vec3& d) {
        return Vec3{dot(s.to_celestial[0], d), dot(s.to_celestial[1], d), dot(s.to_celestial[2], d)};
    };
    GIANT_CHECK(to_sky(b, pole).z > 0.9999f);
    const SkyBodies later = sky_bodies(at(23.0, 80, 50.0f));
    GIANT_CHECK(to_sky(later, pole).z > 0.9999f);
    // Overhead turns about 15 degrees in an hour (sidereal: a little more).
    const Vec3 up{0.0f, 1.0f, 0.0f};
    const float turned = std::acos(std::clamp(dot(to_sky(b, up), to_sky(later, up)), -1.0f, 1.0f)) * 180.0f / 3.14159265f;
    GIANT_CHECK(near(turned, 15.04f * std::cos(e), 0.3f)); // the arc at declination 50
    // The rows are a rotation.
    for (int i = 0; i < 3; ++i) GIANT_CHECK(near(length(b.to_celestial[static_cast<usize>(i)]), 1.0f, 1e-4f));
    GIANT_CHECK(std::fabs(dot(b.to_celestial[0], b.to_celestial[1])) < 1e-4f);
}

GIANT_TEST("clock: time moves on through midnight and the year's end; check_clock") {
    Clock c = at(23.0, 365, 45.0f);
    c = advance(c, 7200.0);
    GIANT_CHECK(near(static_cast<float>(c.hours), 1.0f, 1e-6f) && c.day == 1);
    c = advance(c, 86400.0 * 400.0);
    GIANT_CHECK(c.day == 36 && near(static_cast<float>(c.hours), 1.0f, 1e-6f));
    GIANT_CHECK(advance(c, -5.0) == c);
    // Saved and loaded whole; a part day refused.
    Scene scene;
    scene.clock = at(6.3, 200, 12.5f);
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.clock == scene.clock);
    std::string text = save_scene(scene);
    const usize d = text.find("\"day\": 200");
    GIANT_CHECK(d != std::string::npos);
    if (d != std::string::npos) {
        text.replace(d, 11, "\"day\": 200.5");
        GIANT_CHECK(load_scene(text, loaded).has_value());
    }
    Clock late = at(24.0, 365, 45.0f);
    late = midnight_wrapped(late);
    GIANT_CHECK(late.hours == 0.0 && late.day == 1);
    GIANT_CHECK(advance(c, std::nan("")) == c);
    GIANT_CHECK(!check_clock(Clock{}).has_value());
    Clock bad;
    bad.hours = 24.5;
    GIANT_CHECK(check_clock(bad).has_value());
    bad = Clock{};
    bad.speed = -1.0f;
    GIANT_CHECK(check_clock(bad).has_value());
}

GIANT_TEST("clock: the light by day is the sun, by night the moon by its phase; the sky's light falls but not to black") {
    Lighting l;
    l.sun_intensity = 3.0f;
    // Off: unchanged.
    GIANT_CHECK(clock_lighting(l, Clock{}).sun_elevation_degrees == l.sun_elevation_degrees);
    const Lighting day = clock_lighting(l, at(10.0, 172, 45.0f));
    GIANT_CHECK(day.sun_intensity == 3.0f && day.sun_elevation_degrees > 40.0f);
    const SkyBodies noon = sky_bodies(at(12.0, 172, 45.0f));
    GIANT_CHECK(ambient_scale(noon) == 1.0f && !moon_leads(noon) && star_brightness(noon) == 0.0f);
    // A full moon's night against a new moon's.
    const SkyBodies full = sky_bodies(at(0.0, 16, 45.0f));
    const SkyBodies dark = sky_bodies(at(0.0, 1, 45.0f));
    GIANT_CHECK(moon_leads(full) && moon_leads(dark));
    const Lighting moonlit = clock_lighting(l, at(0.0, 16, 45.0f));
    GIANT_CHECK(near(moonlit.sun_intensity, 3.0f * k_moon_light, 0.01f));
    GIANT_CHECK(near(moonlit.sun_elevation_degrees, full.moon_elevation_degrees, 1e-4f));
    GIANT_CHECK(clock_lighting(l, at(0.0, 1, 45.0f)).sun_intensity < 0.001f);
    GIANT_CHECK(ambient_scale(full) > ambient_scale(dark) && ambient_scale(dark) >= k_star_light);
    GIANT_CHECK(ambient_scale(full) < 0.05f);
    GIANT_CHECK(star_brightness(full) > 4.0f && star_brightness(full) <= 5.0f); // (brighter under a full moon)
    GIANT_CHECK(near(star_brightness(dark), 1.0f, 0.05f));
    // The northern lights pale under a moon, against the sky it lights, but never go out.
    GIANT_CHECK(near(aurora_share(dark), 1.0f, 0.05f) && stars_out(dark) == 1.0f && stars_out(full) == 1.0f && stars_out(noon) == 0.0f);
    GIANT_CHECK(near(aurora_share(full) * star_brightness(full), 2.5f, 0.1f));
    // The handover: the moon's light starts at nothing (the sun gave none from 2 degrees under).
    for (double h = 17.0; h < 21.0; h += 1.0 / 120.0) {
        const Clock c = at(h, 16, 45.0f);
        const SkyBodies b = sky_bodies(c);
        if (moon_leads(b) && b.sun_elevation_degrees > k_moon_leads_below - 0.2f)
            GIANT_CHECK(clock_lighting(l, c).sun_intensity < 0.01f);
    }
    // Through the dusk of a moonless night the sky's light never falls to under a third in three
    // minutes (a straight fall to the stars' dropped seven times over in its last three); by
    // k_dusk_ends the sun's share is the stars', and four and a half degrees on next to nothing.
    // And it lasts: with the sun 6 degrees under (the end of a real civil dusk, light enough to
    // see by) the sky's light is still several times the stars' (it was the stars' from 3).
    float before = ambient_scale(sky_bodies(at(16.0, 1, 45.0f)));
    for (double h = 16.05; h < 23.0; h += 0.05) {
        const SkyBodies b = sky_bodies(at(h, 1, 45.0f));
        const float now = ambient_scale(b);
        GIANT_CHECK(now <= before * 1.0001f && now > before * 0.33f);
        if (b.sun_elevation_degrees < k_dusk_ends) GIANT_CHECK(now <= k_star_light * 2.001f);
        if (b.sun_elevation_degrees < k_dusk_ends - 4.5f) GIANT_CHECK(now < k_star_light * 1.15f);
        if (b.sun_elevation_degrees > -6.0f) GIANT_CHECK(now > k_star_light * 4.0f);
        before = now;
    }
    GIANT_CHECK(before >= k_star_light);
    // The moon gives the sky none until it is nearly up (a gibbous moon rising in the night).
    int waited = 0;
    for (double h = 0.0; h < 24.0; h += 0.05) {
        const SkyBodies b = sky_bodies(at(h, 12, 45.0f));
        if (b.sun_elevation_degrees < -15.0f && b.moon_elevation_degrees < -1.0f) {
            ++waited;
            GIANT_CHECK(ambient_scale(b) < k_star_light * 1.5f && near(star_brightness(b), 1.0f, 0.01f));
        }
    }
    GIANT_CHECK(waited > 3);
    // A full moon up at dusk: its light comes in slowly, the evening does not brighten again by
    // more than a fifth in three minutes.
    before = ambient_scale(sky_bodies(at(16.0, 16, 45.0f)));
    for (double h = 16.05; h < 23.0; h += 0.05) {
        const float now = ambient_scale(sky_bodies(at(h, 16, 45.0f)));
        GIANT_CHECK(now < before * 1.2f);
        before = now;
    }
}

GIANT_TEST("clock: the season is green from spring to autumn, turns, withers and greens again without a jump") {
    const auto on = [](i32 day, double hours = 12.0, float latitude = 45.0f) { return season_of(at(hours, day, latitude)); };
    for (const i32 day : {75, 80, 172, 254}) GIANT_CHECK(on(day) == Season{});
    GIANT_CHECK(on(280).turned > 0.4f && on(280).withered == 0.0f);
    GIANT_CHECK(on(300).turned == 1.0f && on(320).withered > 0.4f && on(340).withered == 1.0f);
    GIANT_CHECK(on(10) == (Season{1.0f, 1.0f, 1.0f}));
    // Leaves come down as they brown, after the colours, and grow back green: few on the trees while they are not.
    GIANT_CHECK(on(299).fallen == 0.0f && on(318).fallen > 0.4f && on(335).fallen == 1.0f && on(62).fallen > 0.1f && on(62).fallen < 0.9f);
    for (i32 day = 1; day < 75; ++day) GIANT_CHECK(on(day).turned < 0.12f || on(day).fallen > 0.95f);
    // Round the whole year by the hour, both hemispheres: no step over a hundredth, the year's end included.
    for (const float latitude : {45.0f, -45.0f, 25.0f}) {
        Season before = on(365, 23.0, latitude);
        for (i32 day = 1; day <= 365; ++day) {
            for (int hour = 0; hour < 24; ++hour) {
                const Season now = on(day, hour, latitude);
                GIANT_CHECK(std::fabs(now.turned - before.turned) < 0.01f && std::fabs(now.withered - before.withered) < 0.01f &&
                            std::fabs(now.fallen - before.fallen) < 0.01f);
                GIANT_CHECK(now.withered <= now.turned && now.turned >= 0.0f && now.turned <= 1.0f);
                before = now;
            }
        }
    }
    // Half a year on in the south; never in the tropics.
    GIANT_CHECK(on(172, 12.0, -45.0f).withered > 0.99f && on(355, 12.0, -45.0f) == Season{});
    GIANT_CHECK(on(320, 12.0, 0.0f) == Season{} && on(320, 12.0, -14.0f) == Season{});
    // Off, held by hand (at any latitude, the clock off too), and by half.
    Clock c = at(12.0, 320, 45.0f);
    c.on = false;
    GIANT_CHECK(season_of(c) == Season{});
    c.season_day = 345;
    c.latitude = 0.0f;
    GIANT_CHECK(season_of(c) == (Season{1.0f, 1.0f, 1.0f}));
    c.seasons = 0.5f;
    GIANT_CHECK(season_of(c) == (Season{0.5f, 0.5f, 0.5f}));
    c.seasons = 0.0f;
    GIANT_CHECK(season_of(c) == Season{});
    // What cannot be used is refused, and turns nothing.
    c.seasons = std::nanf("");
    GIANT_CHECK(check_clock(c).has_value() && season_of(c) == Season{});
    c.seasons = 1.0f;
    c.season_day = 366;
    GIANT_CHECK(check_clock(c).has_value() && season_of(c) == Season{});
    c.season_day = -1;
    GIANT_CHECK(check_clock(c).has_value());
}

GIANT_TEST("clock: evergreens are told by their files' names, whole words only, and a material's own word wins") {
    for (const char* name : {"@tree/conifer/3", "@assembly/conifer/tall", "ScotsPine_02.glb", "models/pines/a.glb", "SM_Pine_Tree_04", "Fir.fbx", "dougFir2",
                             "holly bush", "palmtree", "PalmTree01", "Norway_Spruce_LOD0", "textures/ivy_leaves.png", "Pineneedles", "CEDAR", "yew"}) {
        GIANT_CHECK(looks_evergreen(name));
    }
    for (const char* name : {"", "@tree/broadleaf/1", "spine", "firewood", "Fireplace", "pineapple", "palmier", "oak", "Maple_Fall", "birch", "privy", "first",
                             "confirm", "alpine", "napalm", "opinion"}) {
        GIANT_CHECK(!looks_evergreen(name));
    }
    // A folder's name, unless the file's own says another; Latin; joined; after a run of capitals.
    for (const char* name : {"Pine Valley/tree_01.glb", "Pinus_sylvestris", "Picea_abies_01", "pineforest_a", "palmfrond", "SMPine01", "coconut_tree",
                             "trees\\Spruce\\a.fbx", "oaks/pine.glb"}) {
        GIANT_CHECK(looks_evergreen(name));
    }
    for (const char* name : {"Pine Valley/Trees/birch.fbx", "assets/Palm_Springs/oak_01.glb", "trees\\Pine\\SM_Oak.fbx"}) GIANT_CHECK(!looks_evergreen(name));
}

GIANT_TEST("clock: what turns with the year is leaves and grass, unless a name or the material's own word says other") {
    Material m;
    GIANT_CHECK(turns_as(m, "oak.glb") == SeasonTurn::evergreen); // (a wall, a trunk: one-sided)
    m.canopy = 0.5f;
    GIANT_CHECK(turns_as(m, "oak.glb") == SeasonTurn::evergreen); // (a closed crown)
    m.two_sided = true;
    GIANT_CHECK(turns_as(m, "oak.glb") == SeasonTurn::leaves && turns_as(m, "pine.glb") == SeasonTurn::evergreen);
    m.maps.base_color = "fir_needles.png";
    GIANT_CHECK(turns_as(m, "oak.glb") == SeasonTurn::evergreen);
    m.maps = {};
    m.canopy = std::numeric_limits<float>::quiet_NaN();
    m.alpha_cutoff = 0.5f;
    GIANT_CHECK(turns_as(m, "") == SeasonTurn::evergreen); // (a fence of wire)
    m.translucency = 0.5f;
    GIANT_CHECK(turns_as(m, "") == SeasonTurn::grass);
    for (const SeasonTurn t : {SeasonTurn::evergreen, SeasonTurn::leaves, SeasonTurn::grass}) {
        m.season = t;
        GIANT_CHECK(turns_as(m, "pine.glb") == t && season_turn_from_string(to_string(t)) == t);
    }
    m.glass = true;
    GIANT_CHECK(turns_as(m, "") == SeasonTurn::evergreen && !season_turn_from_string("spring"));
}

GIANT_TEST("clock: an eclipse hides the sun's disc by the two circles, dims late, and is total near the end") {
    const EclipseLight none = eclipse_light(0.0f), full = eclipse_light(1.0f);
    GIANT_CHECK(none.seen == 1.0f && none.sun == 1.0f && none.sky == 1.0f && none.dark == 0.0f);
    GIANT_CHECK(full.seen == 0.0f && std::fabs(full.sun - k_corona_light) < 1e-6f && std::fabs(full.sky - k_eclipse_sky) < 1e-6f && full.dark == 1.0f);
    float last = 1.0f;
    for (int i = 0; i <= 1000; ++i) {
        const float e = static_cast<float>(i) / 1000.0f;
        const EclipseLight at = eclipse_light(e), other = eclipse_light(-e);
        GIANT_CHECK(at.seen <= last + 1e-6f && last - at.seen < 0.004f); // (never up, no jump)
        GIANT_CHECK(at.seen == other.seen && at.sun >= at.seen && at.sky >= at.sun && at.sky <= 1.0f);
        GIANT_CHECK((at.seen == 0.0f) == (e >= k_eclipse_total));
        last = at.seen;
    }
    GIANT_CHECK(eclipse_light(0.5f).seen > 0.5f && eclipse_light(0.5f).dark == 0.0f); // half way over it, over half still shines
    for (const float bad : {std::nanf(""), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        GIANT_CHECK(eclipse_light(bad).seen == 1.0f);
    }
    // Going down with the sun: none of it left where the moon takes over the light, and no jump on the way.
    float before = eclipse_light(1.0f, 1.0f).sky;
    GIANT_CHECK(before == full.sky && eclipse_light(1.0f, -6.0f).sky == 1.0f && eclipse_light(1.0f, -20.0f).dark == 0.0f);
    for (float up = 1.0f; up > -8.0f; up -= 0.05f) {
        const float now = eclipse_light(1.0f, up).sky;
        GIANT_CHECK(now >= before && now - before < 0.02f);
        before = now;
    }
    GIANT_CHECK(eclipse_light(7.0f).seen == 0.0f && eclipse_light(-7.0f).seen == 0.0f);
}
