#include "giant/world/crush_map.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>

using namespace giant;
using namespace giant::world;

namespace {

Dent foot(double radius, float depth, float stretch = 1.0f, float yaw = 0.0f) {
    Dent d;
    d.radius = radius;
    d.depth = depth;
    d.stretch = stretch;
    d.yaw = yaw;
    return d;
}

} // namespace

GIANT_TEST("crush map: a footprint bends the foliage under it flat, fading at its rim; a deep one tears it out") {
    CrushMap crush;
    std::vector<CellCoord> changed;
    // A shallow print: bent, never gone.
    crush.press(foot(2.0, 0.05f), 10.0, 10.0, changed);
    GIANT_CHECK(changed.size() == 1 && (changed[0] == CellCoord{0, 0}) && crush.tiles() == 1);
    GIANT_CHECK(crush.bent_at(10.0, 10.0) == 1.0f && crush.bent_at(12.4, 10.0) == 1.0f); // to 1.25 radius
    const float rim = crush.bent_at(12.6, 10.0); // (its texel's middle 1.3125 radii out)
    GIANT_CHECK(std::fabs(rim - 0.75f) < 0.01f);
    GIANT_CHECK(crush.bent_at(13.2, 10.0) == 0.0f && crush.bent_at(20.0, 20.0) == 0.0f);
    GIANT_CHECK(!crush.gone_at(10.0, 10.0));
    // A giantess's heel, a metre deep: torn out in the bowl, bent on the rim.
    changed.clear();
    crush.press(foot(6.0, 1.0f), 40.0, 30.0, changed);
    GIANT_CHECK(crush.gone_at(40.0, 30.0) && crush.gone_at(43.0, 30.0));
    GIANT_CHECK(!crush.gone_at(40.0 + 6.0 * 1.2, 30.0) && crush.bent_at(40.0 + 6.0 * 1.2, 30.0) == 1.0f);
    // Stretched along its yaw (+z here): longer that way than across.
    changed.clear();
    crush.press(foot(1.0, 0.05f, 3.0f, 1.5707963f), 30.0, 50.0, changed);
    GIANT_CHECK(crush.bent_at(30.0, 53.0) == 1.0f && crush.bent_at(32.0, 50.0) == 0.0f);
}

GIANT_TEST("crush map: a press across cell edges and below zero lands in each cell, the same as one at a time") {
    CrushMap crush;
    std::vector<CellCoord> changed;
    crush.press(foot(3.0, 0.5f), 0.0, 64.0, changed);
    std::sort(changed.begin(), changed.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    GIANT_CHECK((changed == std::vector<CellCoord>{{-1, 0}, {0, 0}, {-1, 1}, {0, 1}}));
    for (const double dx : {-1.4, -0.1, 0.1, 1.4}) {
        for (const double dz : {-1.4, -0.1, 0.1, 1.4}) GIANT_CHECK(crush.gone_at(dx, 64.0 + dz) && crush.bent_at(dx, 64.0 + dz) == 1.0f);
    }
    // Symmetric about its centre, texel for texel.
    for (int k = 0; k < 16; ++k) {
        const double d = 0.125 + 0.25 * k;
        GIANT_CHECK(crush.bent_at(d, 64.0 + 0.125) == crush.bent_at(-d, 64.0 + 0.125));
    }
}

GIANT_TEST("crush map: bent foliage stands back up by the clock alone; all up, a tile changes once; torn foliage stays gone") {
    CrushMap crush;
    std::vector<CellCoord> changed;
    crush.press(foot(6.0, 1.0f), 32.0, 32.0, changed); // torn in the middle
    crush.press(foot(2.0, 0.05f), 32.0 + 64.0, 32.0, changed); // only bent
    GIANT_CHECK(crush.bent_at(32.0 + 7.0, 32.0) == 1.0f && crush.tiles() == 2);
    const u64 version = crush.find({0, 0})->version;
    // Half the time: half way up, with no tile changed (the texels hold when they are up).
    changed.clear();
    for (int k = 0; k < 100; ++k) crush.stand(k_stand_seconds / 200.0f, changed);
    GIANT_CHECK(changed.empty() && crush.find({0, 0})->version == version);
    const float half = crush.bent_at(39.0, 32.0);
    GIANT_CHECK(std::fabs(half - 0.5f) < 0.01f);
    GIANT_CHECK(std::fabs(crush_bent(crush.find({0, 0})->texels[0x7F * k_crush_side + 0x9C], crush.now()) - half) < 1e-6f);
    // Pressed again where half up: flat again; where flatter than the new press bends it, as it was.
    crush.press(foot(1.0, 0.01f), 39.0, 32.0, changed);
    GIANT_CHECK(crush.bent_at(39.0, 32.0) == 1.0f);
    // All up: each tile changes once; the one with nothing torn is let go, the other's torn stays.
    changed.clear();
    crush.stand(k_stand_seconds, changed);
    GIANT_CHECK(changed.size() == 2 && crush.tiles() == 1 && crush.find({1, 0}) == nullptr);
    GIANT_CHECK(crush.bent_at(39.0, 32.0) == 0.0f && crush.gone_at(32.0, 32.0) && crush.find({0, 0})->version != version);
    for (const u32 texel : crush.find({0, 0})->texels) GIANT_CHECK((texel & 0xFFFFu) == 0);
    changed.clear();
    crush.stand(10.0f, changed);
    GIANT_CHECK(changed.empty());
    // The clock wraps: a press then still reads right.
    for (int k = 0; k < 6; ++k) crush.stand(3600.0f, changed); // 86400 ticks: past one wrap
    crush.press(foot(2.0, 0.05f), 32.0 + 64.0, 32.0, changed);
    crush.stand(k_stand_seconds * 0.25f, changed);
    GIANT_CHECK(std::fabs(crush.bent_at(32.0 + 64.0, 32.0) - 0.75f) < 0.01f);
    // Cleared: every tile let go.
    changed.clear();
    crush.clear(changed);
    GIANT_CHECK(changed.size() == 2 && crush.tiles() == 0 && !crush.gone_at(32.0, 32.0));
    // How bent: from up's tick and now's, round the wrap.
    GIANT_CHECK(crush_bent(0, 5) == 0.0f && crush_bent(10, 0) == 0.0f);
    GIANT_CHECK(crush_bent(k_stand_ticks + 1, 1) == 1.0f && crush_bent(5, k_crush_ticks - 4) > 0.0f);
    GIANT_CHECK(crush_bent(5, 6) == 0.0f); // just past
    GIANT_CHECK(crush_bent(5 | (1u << 16), 5) == 0.0f); // the gone bit is not a tick
}

GIANT_TEST("crush map: odd dents do nothing; too wide a dent crushes nothing; too many tiles let the oldest go") {
    CrushMap crush;
    std::vector<CellCoord> changed;
    crush.press(foot(0.0, 1.0f), 0.0, 0.0, changed);
    crush.press(foot(std::nan(""), 1.0f), 0.0, 0.0, changed);
    crush.press(foot(1.0, 1.0f), std::nan(""), 0.0, changed);
    crush.press(foot(1.0, 1.0f), 1.0e12, 0.0, changed);
    crush.press(foot(1000.0, 1.0f), 0.0, 0.0, changed); // 3 km across
    GIANT_CHECK(changed.empty() && crush.tiles() == 0);
    // A crater 200 m across (300 m with its rim): every cell it reaches (-3 to 2 each way, less the four corners).
    crush.press(foot(100.0, 5.0f), 0.0, 0.0, changed);
    GIANT_CHECK(crush.tiles() == 32 && crush.gone_at(0.0, 0.0) && crush.gone_at(-60.0, 50.0));
    // Past the most kept: the first pressed goes first.
    changed.clear();
    for (usize k = 0; k < k_max_crush_tiles; ++k) {
        crush.press(foot(1.0, 0.05f), 1000.0 + 64.0 * static_cast<double>(k % 64) + 32.0,
                    1000.0 + 64.0 * static_cast<double>(k / 64) + 32.0, changed);
    }
    GIANT_CHECK(crush.tiles() == k_max_crush_tiles && !crush.gone_at(0.0, 0.0));
}

GIANT_TEST("crush map: a tile pressed again and again for hours never reads old texels as fresh when the clock wraps") {
    CrushMap crush;
    std::vector<CellCoord> changed;
    crush.press(foot(1.0, 0.05f), 10.0, 10.0, changed);
    GIANT_CHECK(crush.bent_at(10.0, 10.0) > 0.9f);
    // Somebody keeps walking in the same cell, far from that first step, for five hours.
    for (int minute = 0; minute < 300; ++minute) {
        crush.press(foot(1.0, 0.05f), 50.0, 50.0, changed);
        crush.stand(60.0f, changed);
        if (minute >= 1) GIANT_CHECK(crush.bent_at(10.0, 10.0) == 0.0f); // (up after 90 s)
    }
    GIANT_CHECK(crush.bent_at(50.0, 50.0) > 0.0f);
}

GIANT_TEST("crush map: a giant's crater on workers marks every texel as worked out one by one, and only the tiles it reaches") {
    // The reference: each texel of the dent's square, as dent_offset and the bend's fade say.
    const auto expect = [](const Dent& d, double x, double z, double tx, double tz, u32& bend, bool& torn) {
        const double cu = std::cos(static_cast<double>(d.yaw)), su = std::sin(static_cast<double>(d.yaw));
        const double stretch = std::max(1.0, static_cast<double>(d.stretch));
        const double du = (tx - x) * cu + (tz - z) * su, dv = (tz - z) * cu - (tx - x) * su;
        const double ea = du / (d.radius * stretch), eb = dv / d.radius;
        const double e = std::sqrt(ea * ea + eb * eb);
        bend = 0;
        torn = false;
        if (e >= 1.5) return;
        bend = static_cast<u32>(std::lround(k_stand_ticks * (e <= 1.25 ? 1.0 : (1.5 - e) / 0.25)));
        torn = -dent_offset(d, du, dv) >= k_crush_gone_depth;
    };
    JobSystem jobs(3);
    const Dent dents[] = {foot(200.0, 100.0f), foot(20.0, 2.0f, 3.0f, 0.7f), foot(3.0, 0.3f, 2.4f, -2.1f),
                          foot(57.0, 0.5f, 1.5f, 1.2f)};
    const double at[][2] = {{10.0, 10.0}, {-70.3, 31.9}, {63.9, -0.1}, {-1.0, -128.0}};
    for (usize k = 0; k < 4; ++k) {
        const Dent& d = dents[k];
        CrushMap on_workers, alone;
        std::vector<CellCoord> a, b;
        on_workers.press(d, at[k][0], at[k][1], a, &jobs);
        alone.press(d, at[k][0], at[k][1], b);
        GIANT_CHECK(a == b && on_workers.tiles() == alone.tiles() && !a.empty());
        usize wrong = 0, checked = 0, missed = 0;
        const double reach = dent_reach(d) + 2.0 * k_crush_texel;
        for (double tz = std::floor((at[k][1] - reach) / k_crush_texel) + 0.5;
             tz * k_crush_texel <= at[k][1] + reach; tz += 1.0) {
            for (double tx = std::floor((at[k][0] - reach) / k_crush_texel) + 0.5;
                 tx * k_crush_texel <= at[k][0] + reach; tx += 1.0) {
                const double px = tx * k_crush_texel, pz = tz * k_crush_texel;
                u32 bend = 0;
                bool torn = false;
                expect(d, at[k][0], at[k][1], px, pz, bend, torn);
                const float bent = on_workers.bent_at(px, pz);
                const bool gone = on_workers.gone_at(px, pz);
                GIANT_CHECK(bent == alone.bent_at(px, pz) && gone == alone.gone_at(px, pz));
                const float want = static_cast<float>(bend) / static_cast<float>(k_stand_ticks);
                if (std::fabs(bent - want) > 1e-6f || gone != torn) ++wrong;
                if (bend > 0 && on_workers.find(world::cell_of({px, 0.0, pz})) == nullptr) ++missed;
                ++checked;
            }
        }
        // (A texel right on a boundary may round the other way: e squared, not e, decides it.)
        GIANT_CHECK(missed == 0 && wrong * 100000 <= checked);
        // No tile is made that nothing bends in.
        for (const CellCoord c : a) {
            const CrushTile* t = on_workers.find(c);
            GIANT_CHECK(t != nullptr && std::any_of(t->texels.begin(), t->texels.end(), [](u32 v) { return v != 0; }));
        }
        // Pressed again a while later, beside where it was: tiles already there take it the same.
        std::vector<CellCoord> up;
        on_workers.stand(40.0f, up);
        alone.stand(40.0f, up);
        a.clear();
        b.clear();
        on_workers.press(d, at[k][0] + 0.3 * d.radius, at[k][1] - 7.0, a, &jobs);
        alone.press(d, at[k][0] + 0.3 * d.radius, at[k][1] - 7.0, b);
        GIANT_CHECK(a == b);
        for (const CellCoord c : a) {
            const CrushTile* t = on_workers.find(c);
            const CrushTile* u = alone.find(c);
            GIANT_CHECK(t != nullptr && u != nullptr && t->texels == u->texels && t->version == u->version &&
                        t->up_until == u->up_until && t->any_gone == u->any_gone);
        }
    }
    // A dent whose reach only brushes a cell's corner, no texel's middle in it, makes no tile there
    // (the stress review's: one was made, empty, and at the most tiles it pushed a real one out).
    CrushMap corner;
    std::vector<CellCoord> changed;
    corner.press(foot(33.9 / 1.5, 1.0f), 40.0, 40.0, changed);
    GIANT_CHECK(corner.find({1, 1}) == nullptr && corner.find({0, 0}) != nullptr);
    // A mound (depth below zero) lowers the ground at its rim: torn there, not in its middle.
    CrushMap mound;
    Dent m = foot(10.0, -2.0f);
    m.rim = 0.5f;
    mound.press(m, 0.0, 0.0, changed, &jobs);
    GIANT_CHECK(mound.gone_at(12.5, 0.1) && !mound.gone_at(0.1, 0.1) && mound.bent_at(0.1, 0.1) == 1.0f);
}
