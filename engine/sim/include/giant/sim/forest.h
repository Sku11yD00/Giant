// Trees that fall: the scatter trees (world::ScatterTree) near the camera
// stand in the physics world as trunk bodies (fixed capsules: what falls
// into them stops). Struck hard enough (a contact at least the tree's
// strength, or impact()) a trunk gives at its foot and topples away from
// the blow (struck far harder it snaps in two and leaves a splintered
// stump: TreeSpot::snap), a body of its own falling onto what is there: trees it strikes
// hard enough fall in turn, and a building's pieces break as under any
// other blow (ScenePhysics reads the same hits). Once it comes to rest a
// fallen tree sleeps (costing the steps nothing) and wakes, falling again,
// when what it rests on goes. Fallen trees are drawn where they lie
// (fallen()), until reset() stands them up again. Far off, where trunks
// have no bodies, a blow lays its trees down at once where they would fall
// (impact()); a felled tree throws up dust where it lands (set_dust). A tree
// that lands hard, or is struck hard where it lies, breaks once more, at
// TreeSpot::break_at: its lower trunk and its crown lie and roll as bodies of
// their own (FallenTree::broken, FallenLog::butt).
//
//   Forest forest(physics);
//   forest.set_cell(cell, serial, trees); // a scatter cell's trees, each time it is placed
//   forest.sync(camera);                  // each frame: trunks made near the camera, let go far off
//   physics.step(delta);
//   forest.after_step();                  // trunks struck topple; where falling ones are now
//   draw(forest.fallen(), forest.take_redraw());
//
// Work is bounded (rule 9). A sync makes or removes at most
// trunks_per_sync bodies (bodies of trees let go wait in a queue for it),
// nearest cells first, and at most max_trunks stand at once (a nearer cell
// takes them from the farthest). Only cells within `radius` (plus a cell)
// of the camera get trunks; past a cell more their standing trunks go
// (fallen ones stay), and a cell with none fallen is forgotten (set_cell
// brings it back). At most topples_per_step trees start falling a step
// (the hardest struck first) and max_falling are falling at once; the rest
// a blow is enough for wait their turn, the hardest struck first: they start
// falling over the next steps, and once max_falling do they tip over as a
// rod about its foot instead, with no body (tips_per_step a step), and lie
// as a tree far off does. A wood stamped flat goes down in one sweep.
// max_fallen lie fallen; blows past that are shrugged off. A fallen tree
// belongs to its cell's placement: a cell placed again (another serial)
// stands its trees up afresh, but for those standing where they stood (the
// same point, x and z: the ground dented, another layer changed), which
// stay fallen where they lie.
#pragma once

#include "giant/sim/break_events.h"
#include "giant/sim/dust.h"
#include "giant/sim/physics.h"
#include "giant/world/cell.h"
#include "giant/world/damage.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::sim {

// A tree of a scatter cell, as placed.
struct TreeSpot {
    u32 point = 0;       // its index in the cell's placements (what fallen() names)
    world::Transform at; // its foot: the placement's transform (the scale draws it)
    float trunk_radius = 0.25f; // metres (the scale applied)
    float height = 10.0f;       // metres, foot to top
    float buried = 0.0f;        // metres of it below the ground (the item's sink): left out of the trunk
    float strength = world::k_default_tree_strength; // N s
    // A blow this many times `strength` snaps it at chop_at (which must be over 0) rather than
    // tearing it up whole (world::ScatterTree::snap; 0: never).
    float snap = 0.0f;
    // Where an axe's cut goes, metres over the foot (what draws the tree has its notch and
    // stump made at that height); 0: where the first blow lands, within the chop zone; under 0:
    // what draws it cannot show a cut, so the blow that fells it fells it whole (no stump).
    float chop_at = 0.0f;
    // Chopped down, its top can be cut into logs this long (metres; 0: it cannot).
    float log_length = 0.0f;
    // Down, its trunk breaks at break_at (metres over the foot; 0: it cannot; under 0: asked for
    // when it is about to, Forest::break_height) under a blow `breaks` times what a tree its size
    // gets landing flat, each tree 0.7 to 1.5 of that (0: never).
    float breaks = 0.0f;
    float break_at = 0.0f;
};

// A fallen tree: where it is (its foot's transform, moved as its trunk fell).
struct FallenTree {
    u32 point = 0;
    world::Transform at;
    // Chopped down: what fell is the tree above this height (metres over its foot along its
    // trunk, as it stood); the stump stays where it stood (chopped()). 0: the whole tree.
    float cut = 0.0f;
    // Cut into logs (FallenCell::logs): its top is not drawn; its stump stays.
    bool logged = false;
    // A blow snapped it at `cut` (no axe): both ends are splintered.
    bool snapped = false;
    // On its way down or rolling (its body moved since the last look): drawn somewhere new each
    // frame, so whoever draws it keeps it out of what is costly to change (the voxel world)
    // until it lies still.
    bool moving = false;
    // Its trunk broke again, this high (metres over its foot, as it stood): `at` is the crown's,
    // all of it above that; the lower trunk is the cell's log with `butt` set. 0: in one piece.
    float broken = 0.0f;
};

// A log cut from a chopped-down tree's top (Forest::chop on it where it lies): a cylinder
// along its own +Y, `at` its middle, at.scale its radius, length and radius (metres).
struct FallenLog {
    u32 point = 0; // the tree's
    u8 index = 0;  // which of its logs, from the cut up
    world::Transform at;
    bool moving = false; // as FallenTree::moving
    // Not a log: the lower trunk of a tree broken where it lies (FallenTree::broken), from its foot
    // (`cut` over 0: from there, splintered if `snapped`) up to the break. `at` is then the tree's
    // transform as that part of it lies, the tree's own scale in it.
    bool butt = false;
    float cut = 0.0f;
    bool snapped = false;
};

// A tree with an axe's notch in it (Forest::chop), or the stump of one chopped down. The notch
// is a wedge cut into the trunk at `cut` metres over the foot (along the trunk), opening toward
// `yaw` (radians about the trunk's axis from the tree's own +Z, in its own frame), `stage` of
// ForestSettings::chop_stages deep (the last: through; the tree fell that way).
struct ChoppedTree {
    u32 point = 0;
    float cut = 0.0f;
    float yaw = 0.0f;
    u8 stage = 0;
    bool felled = false;
};
struct ChoppedCell {
    u64 serial = 0;
    std::vector<ChoppedTree> trees; // in point order
};
using ChoppedTrees = std::unordered_map<world::CellCoord, ChoppedCell, world::CellCoordHash>;
// A cell's fallen trees, in point order, for the placement `serial` names.
struct FallenCell {
    u64 serial = 0;
    std::vector<FallenTree> trees;
    std::vector<FallenLog> logs; // by point, then index
};
using FallenTrees = std::unordered_map<world::CellCoord, FallenCell, world::CellCoordHash>;

struct ForestSettings {
    double radius = 384.0;       // metres from the camera to a cell's centre (plus a cell) for its trunks to stand
    u32 trunks_per_sync = 1024;  // bodies made or let go per sync (about a millisecond)
    u32 max_trunks = 1u << 16;   // standing as bodies at once
    u32 topples_per_step = 64;   // trees that may start falling in one after_step or impact
    u32 max_falling = 512;       // moving (awake) at once
    u32 max_fallen = 1u << 14;   // fallen at once (resting ones asleep)
    u32 lays_per_impact = 2048;  // trees with no trunk body an impact lays down at once (or breaks where they lie)
    u32 tips_per_step = 256;     // struck trees past what may fall as bodies, tipped over with none, a step
    u32 breaks_per_step = 32;    // lying trunks (with bodies) that may break in one after_step or impact
    float density = 700.0f;      // kilograms a cubic metre (wood)
    // Falling trees drawn between the last two fixed steps (PhysicsWorld::drawn),
    // smooth at any frame rate; off: where the last step left them.
    bool smooth = true;
    // Chopping (chop): the notch is cut between these heights over the foot (metres), in trunks
    // no thinner than chop_min_radius; a trunk 0.25 m in radius takes chop_health of damage to
    // fell (others by their cross-section), its notch deepening in chop_stages steps.
    float chop_low = 0.7f;
    float chop_high = 1.7f;
    float chop_min_radius = 0.115f;
    float chop_health = 375.0f;
    u32 chop_stages = 12;
    // A chopped-down tree's top, struck where it lies, is cut into logs once it has taken
    // chop_log_health (whatever its size): at most chop_logs of them, each TreeSpot::log_length
    // long, from the cut up to where the trunk thins to chop_log_min_radius. After chop_regrow
    // seconds of steps a chopped-down tree stands again whole (its stump, top and logs go; 0:
    // never; trees kept as the scene's damage stay down).
    float chop_log_health = 75.0f;
    u32 chop_logs = 6;
    float chop_log_min_radius = 0.06f;
    float chop_regrow = 300.0f;
};

struct ForestStats {
    u32 cells = 0;    // known
    u64 trees = 0;    // in them
    u32 trunks = 0;   // standing as bodies
    u32 waiting = 0;  // trees in reach waiting for their trunk
    u32 falling = 0;  // falling (moving)
    // The falling trees' turn about their own length, radians a second: the fastest in the last
    // step (as the step left it, before the crown's drag takes it off) and the fastest ever seen
    // since reset(). A tree spinning like a top as it goes down shows here, where pictures cannot.
    float spin = 0.0f;
    float spin_peak = 0.0f;
    u32 fallen = 0;   // falling or fallen
    u32 refused = 0;  // trunks the physics world refused (bad numbers, or full), in all
    u32 shrugged = 0; // blows enough to fell a tree left out (max_fallen; an axe's: any cap), in all
    u32 queued = 0;   // trees struck hard enough, waiting their turn to fall
    u32 tipping = 0;  // tipping over with no body
    u32 laid = 0;     // fallen with no body (laid down where they fell: far off), now
    u32 kept = 0;     // of those, lying as the scene's kept damage says (they stay down)
    u32 chopped = 0;  // trees with a notch in them, or chopped down, or snapped
    u32 snapped = 0;  // of those, snapped by a blow
    u32 logs = 0;     // logs lying
    u32 broken = 0;   // fallen trees whose trunk broke again
    u32 unbroken = 0; // trunks that would have but for breaks_per_step (or lays_per_impact), in all
    u32 regrown = 0;  // chopped-down trees stood up again by chop_regrow, in all
};

class Forest {
public:
    explicit Forest(PhysicsWorld& physics, const ForestSettings& settings = {});
    ~Forest(); // its bodies go
    Forest(const Forest&) = delete;
    Forest& operator=(const Forest&) = delete;

    // A cell's trees, placed afresh (`serial`: the placement's, never 0;
    // `trees` in point order, maybe none): its old trunks go (in the next
    // syncs) and its fallen trees stand again (drawn again), but for those
    // whose point stands at the same x and z, kept fallen with their bodies.
    // `records`, the scene's kept damage for the cell (world::CellDamage::
    // trees): the trees they name (the same x and z to the centimetre, as
    // big) lie where they say, with no bodies, and stay down through
    // reset(); a tree fallen there now gives its place to its record.
    void set_cell(world::CellCoord cell, u64 serial, std::vector<TreeSpot> trees,
                  std::vector<world::KeptTree> records = {});
    // The records the cell was last given (null: not known).
    const std::vector<world::KeptTree>* records(world::CellCoord cell) const;
    // Every known cell's fallen trees as kept damage (keep_damage), by cell
    // (x then z; a cell with none fallen listed with none), with the records
    // it was given that found no tree (kept for when the tree is placed
    // again). Kept trees never count against max_fallen. A tree on its way down, or about to
    // fall, is given as it will lie.
    std::vector<std::pair<world::CellCoord, std::vector<world::KeptTree>>> damage() const;
    // A cell gone (its placements left): its trunks, fallen or not, go.
    void remove_cell(world::CellCoord cell);
    // The placement a cell's trees are of (0: not known).
    u64 serial(world::CellCoord cell) const;
    // Its trees fallen now, or struck and about to (0: none, or not known).
    u32 fallen_in(world::CellCoord cell) const;
    // Whether set_cell should be given the cell's trees (it is in reach of `camera`).
    bool wants(world::CellCoord cell, const DVec3& camera) const;
    std::vector<world::CellCoord> cells() const;
    // True while trees in reach of the last sync's camera wait for their
    // trunk, or bodies of trees gone still wait to leave the world.
    bool waiting() const;

    // Trunks made near `camera` and let go far from it, within the budget
    // (flush: all of them now; a command's answer, tests).
    void sync(const DVec3& camera);
    void flush(const DVec3& camera);
    // After a step: the trunks struck hard enough topple; falling trees get
    // their pose (their cells to draw again; a resting one woken falls
    // again). Returns how many started falling.
    usize after_step();
    // A blow at `point`: standing trees within `radius` metres take
    // `impulse` (N s; less toward the edge) and those it is enough for
    // topple away from it. Returns how many. A tree whose trunk has no body
    // (far from the camera, or still waiting) is laid down at once where it
    // would fall, its top on what is there, with no body (at most
    // lays_per_impact now, the hardest struck first; near the camera it is seen tipping over). Those past what may
    // start now are not counted: they fall over the next steps.
    usize impact(const DVec3& point, float radius, float impulse);
    // A blow (N s) on the standing tree whose trunk this is, at `point` along `way`: whether it
    // topples (false: too weak for it, not a standing tree, or as many fall as may).
    bool strike(BodyId trunk, const DVec3& point, const Vec3& way, float impulse);
    // An axe's blow on a standing tree at `at` (world), struck along `from` (the way the blade
    // travels): `damage` deepens its notch, cut where the first blow landed (kept between
    // chop_low and chop_high) and opening toward where that blow came from. Once the damage
    // reaches the trunk's health the tree falls toward its notch, the trunk above the cut a
    // body of its own (one with no trunk body is laid down), and its stump stays. `hit` is
    // false for a tree not known, fallen, too thin, struck above its trunk's reach, or with
    // bad numbers; `felled` false with the last stage reached means the caps shrugged it off
    // (the next blow tries again). A blow on a chopped-down tree's fallen top (anywhere: `at`
    // is not looked at) goes toward cutting it into logs (`logged` once it is).
    struct ChopResult {
        bool hit = false;
        bool felled = false;
        bool logged = false;
        u8 stage = 0;        // of chop_stages
        float health = 0.0f; // left
    };
    ChopResult chop(world::CellCoord cell, u32 point, const DVec3& at, const Vec3& from, float damage);
    // Trees notched or chopped down, by cell (take_redraw names the cells that changed).
    const ChoppedTrees& chopped() const { return m_chopped; }
    // A trunk's health when whole (chop_health by its cross-section).
    float chop_health(const TreeSpot& spot) const;
    // Where felled trees throw up dust (none: no dust). Not owned.
    void set_dust(Dust* dust) { m_dust = dust; }
    // Where trunks snapping, roots giving way and trees landing are told (none: nowhere). Not owned.
    void set_breaks(BreakEvents* breaks) { m_breaks = breaks; }
    // How high the trunk of the tree at a cell's point breaks (metres over its foot; 0: it cannot;
    // none: not known yet, it stays whole this time), for spots whose break_at is under 0.
    std::function<std::optional<float>(world::CellCoord, u32 point)> break_height;
    // Every fallen tree stands again (their bodies go; trunks made again by
    // the next syncs). A simulation stopping.
    void reset();
    // Every body let go and every cell forgotten.
    void clear();
    // As clear, the bodies left in the world (a new scene: the world is
    // cleared whole next, so their ids are only forgotten). Returns how many.
    usize forget();
    // Bodies of its own in the world (trunks standing or fallen, and those still to go).
    usize bodies() const { return m_by_body.size() + m_doomed.size() + m_stumps + m_by_log.size(); }

    const FallenTrees& fallen() const { return m_fallen; }
    // Cells whose fallen trees moved, came or went since the last call.
    std::vector<world::CellCoord> take_redraw();
    // The tree a body stands for (a raycast's hit): its cell and point, or none.
    struct TreeRef {
        world::CellCoord cell;
        u32 point = 0;
        bool fallen = false;
    };
    std::optional<TreeRef> tree_of(BodyId body) const;
    // A tree's body (k_no_body: none yet, or not known).
    BodyId body_of(world::CellCoord cell, u32 point) const;
    ForestStats stats() const;
    const ForestSettings& settings() const { return m_settings; }

private:
    struct Tree {
        TreeSpot spot;
        BodyId body = k_no_body;
        bool fallen = false;
        bool laid = false; // fallen with no body: laid down (lay())
        bool kept = false; // laid as the scene's kept damage says: stays down
        bool tipping = false; // laid, on its way down (m_tips)
        float due = 0.0f;  // struck this hard (N s) and waiting its turn to fall (0: not)
        float broken = 0.0f; // fallen, its trunk broken there: `body` is the crown's, the rest a Log (butt)
    };
    struct Chop {
        u32 index = 0; // in the cell's trees
        float taken = 0.0f;
        float cut = 0.0f;
        float yaw = 0.0f;
        bool felled = false;
        BodyId stump = k_no_body; // chopped down: what is left standing collides (made near the camera)
        bool stump_refused = false;
        float log_taken = 0.0f;   // blows its fallen top has taken
        bool logged = false;      // its top cut into logs (Cell::logs)
        bool snapped = false;     // a blow broke it here, not an axe (it does not grow back: no felled tree does)
        u64 felled_at = 0;        // the step it fell at (chop_regrow)
    };
    // Where a tree or log was when it last moved to be seen, and the fixed step then.
    struct Shown {
        DVec3 position{};
        Quat rotation{};
        u64 since = 0;
    };
    struct Log {
        u32 tree = 0; // index in the cell's trees
        u8 index = 0;
        BodyId body = k_no_body; // none: lying where it was cut (far from the camera, or refused)
        world::Transform at;     // scale: radius, length, radius
        bool moving = false;     // FallenLog::moving
        bool butt = false;       // FallenLog::butt (`at`: the tree's transform)
        Shown shown;
    };
    struct Cell {
        u64 serial = 0;
        std::vector<Tree> trees;
        usize next = 0;   // trees before it have their body (or fell)
        u32 trunks = 0;   // standing trunks with bodies
        u32 fallen = 0;
        u32 due = 0;        // waiting their turn to fall
        float reach = 0.0f; // its tallest tree's height and radius (metres)
        std::vector<Chop> chops; // its notched and chopped-down trees, by index
        std::vector<Log> logs;   // by tree, then index
        std::vector<world::KeptTree> records; // as given to set_cell
    };
    struct Owner {
        world::CellCoord cell;
        u32 index = 0; // in the cell's trees
    };
    struct Topple {
        world::CellCoord cell;
        u32 index = 0;
        Vec3 away{};   // which way it falls (across its trunk, after normalizing)
        float taken = 0.0f; // the blow, N s
        float cut = 0.0f;   // chopped or snapped: what falls is the tree above this (0: whole)
        bool snap = false;  // snapped by the blow (topple and lay leave its stump)
    };
    // How fast its two ends went after the last fixed step (`seen`: known), and the hardest blow it
    // took in one since the last after_step (N s on its end; `by_top`: its top's speed changed most).
    struct Falling {
        Vec3 foot{};
        Vec3 top{};
        bool seen = false;
        bool by_top = false;
        float blow = 0.0f;
        Shown shown;
        u64 dusted = 0; // m_fixed_steps when it last threw up dust (0: not yet)
    };
    void feel(BodyId body, Falling& f) const;
    // Takes the spin about their own length off falling trees, and slows rolling logs.
    void hold_rolls();
    // Whether a tree or log drawn at `drawn` is to be drawn at `now` instead; `moving` (as it is shown) changes as
    // it starts to move to be seen, or has not for a while. `round_by`: metres its widest part is off its middle line.
    bool shown_anew(Shown& shown, const world::Transform& drawn, const world::Transform& now, float height, float round_by,
                    bool& moving) const;
    // A lying (or landing) trunk to break.
    struct Break {
        world::CellCoord cell;
        u32 index = 0;
        float over = 0.0f; // the blow, against what it stands
    };

    void sync(const DVec3& camera, u32 budget);
    // Every body of the cell's trees to go (m_doomed), fallen ones standing again.
    void drop_bodies(world::CellCoord coord, Cell& cell);
    // A cell's standing trunks to go (m_doomed: they leave within the syncs' budget).
    void drop_trunks(Cell& cell);
    // (`cut`: only the trunk above that height; `top`: and under that one.)
    BodyDesc trunk(const TreeSpot& spot, Motion motion, float cut = 0.0f, float top = 0.0f) const;
    // How hard a tree lands falling flat (N s), and the blow that breaks its trunk once it is down.
    float landing(const TreeSpot& spot) const;
    float withstands(const TreeSpot& spot) const;
    // Where a felled tree was cut or snapped (0: it fell whole).
    static float cut_of(const Cell& cell, u32 index);
    FallenTree* lying(world::CellCoord coord, const Tree& tree);
    // Trunks that broke where they lie, or landing: each becomes its lower trunk and its crown.
    usize break_up(std::vector<Break>& breaks);
    // The cell's chops as chopped() shows them.
    void show_chops(world::CellCoord coord, const Cell& cell);
    // Whether a blow of `taken` snaps the tree in two rather than tearing it up.
    bool snaps(const Cell& cell, u32 index, float taken) const;
    // The stumps of trees just snapped (`near`: with their bodies).
    void leave_stumps(std::vector<Topple>& snapped, bool near);
    void tell_felled(const TreeSpot& spot, float cut, bool snapped);
    BodyDesc stump_body(const TreeSpot& spot, float cut) const;
    // A chopped-down tree's stump gets its body (false: the world refused it).
    bool make_stump(const Cell& cell, Chop& chop);
    // A tree fallen whole takes its notch with it.
    void forget_notch(world::CellCoord coord, Cell& cell, u32 index);
    // A stump's body to go (within the syncs' budget).
    void drop_stump(Chop& chop);
    u8 stage_of(const Chop& chop, const TreeSpot& spot) const;
    // A chopped-down tree's fallen top cut into logs where it lies.
    void make_logs(world::CellCoord coord, Cell& cell, Chop& chop);
    // The logs of one tree (index; all: k_all_trees) to go: moving bodies into `now` (to be
    // removed at once), resting ones within the syncs' budget.
    static constexpr u32 k_all_trees = 0xFFFFFFFFu;
    // (`keep`: but the lower trunks of trees that stay down as the scene's kept damage says.)
    void drop_logs(Cell& cell, u32 tree, std::vector<BodyId>& now, bool keep = false);
    // The cell's logs as fallen() shows them.
    void show_logs(world::CellCoord coord, const Cell& cell);
    // A chopped-down tree stands again whole (chop_regrow).
    void stand(world::CellCoord coord, Cell& cell, u32 index, std::vector<BodyId>& now);
    void regrow();
    // A tree tipping over about its foot with no body, a step at a time (the angle from how it stood).
    struct Tip {
        world::CellCoord cell;
        u32 index = 0; // in the cell's trees
        Vec3 turn{};   // about this axis
        float angle = 0.0f;
        float was = 0.0f; // a step ago
        float rate = 0.0f;
        float end = 0.0f; // lying
        float height = 1.0f;
        bool landed = false;
        bool told = false; // heard, its dust thrown up
    };
    static void advance(Tip& t);
    // Where the tipping trees are now; those down lie.
    void show_tips();
    // How a tree falling `away` comes to lie: turned so far about an axis through its foot.
    struct Lie {
        Vec3 turn{};
        float angle = 0.0f;
    };
    Lie lies(const TreeSpot& spot, const Vec3& away) const;
    static world::Transform tipped(const world::Transform& foot, const Vec3& turn, float angle);
    // Earth thrown up at a tree's foot (m_dust set).
    void torn_up(const TreeSpot& spot);
    // (`starting`: trees starting to fall now, not counted as fallen yet.)
    void hold(const Topple& t, usize starting);
    void not_due(Cell& cell, Tree& tree);
    // The cell's waiting trees, out of the queues.
    std::vector<Topple> take_due(world::CellCoord coord, Cell& cell);
    // Those whose turn it is this step.
    void next_due(std::vector<Topple>& topples, std::vector<Topple>& tips);
    // (At most `most`; `rest_later`: those past the caps wait their turn; else they are shrugged off.)
    usize topple(std::vector<Topple>& topples, usize most, bool rest_later);
    // Trees with no trunk body laid down where they fall (no body), at most `most`; `tip`: any
    // trees, tipping over to there from where they stand.
    usize lay(std::vector<Topple>& lays, usize most, bool rest_later, bool tip);
    // Which way a tree struck `away` falls: across its trunk.
    static Vec3 across_of(const world::Transform& at, const Vec3& away);
    void settle();
    void redraw(world::CellCoord cell);
    double distance(world::CellCoord cell, const DVec3& camera) const;

    PhysicsWorld& m_physics;
    ForestSettings m_settings;
    std::unordered_map<world::CellCoord, Cell, world::CellCoordHash> m_cells;
    std::unordered_map<BodyId, Owner> m_by_body;
    std::unordered_map<BodyId, Falling> m_falling; // fallen trees moving (awake)
    // Fallen trees drawn on their way between two steps: posed again each
    // after_step until a step leaves them still; in id order.
    std::vector<BodyId> m_blending;
    std::vector<BodyId> m_blend_scratch;
    // The fallen trees' and logs' bodies shown as moving (FallenTree::moving), in order: those
    // after_step no longer sees move are shown at rest, once.
    std::vector<BodyId> m_shown_moving;
    std::vector<BodyId> m_now_moving;
    std::vector<BodyId> m_wet; // (hold_rolls: what has some of it in water, in order)
    std::vector<BodyId> m_doomed; // bodies no tree has now, to go within the syncs' budget
    usize m_stumps = 0;           // stumps' bodies in the world (Chop::stump)
    // Logs' bodies: the cell, and where in its logs (kept by show_logs; looked at again where it
    // is used: a wood of logs in one cell is not searched through for each that rolls).
    struct LogAt {
        world::CellCoord cell;
        u32 index = 0;
    };
    std::unordered_map<BodyId, LogAt> m_by_log;
    Log* log_of(BodyId body, const LogAt& at);
    u64 m_steps = 0;              // after_step calls
    u64 m_fixed_steps = 0;        // of the physics
    // Struck trees waiting their turn, the first m_due_sorted in order (the hardest last). An entry whose blow is not
    // its tree's `due` is stale (struck harder since, or fallen): passed over.
    std::vector<Topple> m_due;
    usize m_due_sorted = 0;
    u32 m_waiting = 0;            // trees with a `due`, in all
    std::vector<Tip> m_tips;
    u64 m_due_step = 0;           // the fixed step they were last let fall at
    u32 m_regrown = 0;
    FallenTrees m_fallen;
    ChoppedTrees m_chopped;
    std::vector<world::CellCoord> m_redraw;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_redraw_set;
    DVec3 m_camera{}; // as last synced
    u32 m_trunks = 0;
    u32 m_fallen_count = 0;
    u32 m_refused = 0;
    u32 m_shrugged = 0;
    u32 m_unbroken = 0;
    std::vector<BodyId> m_told; // trunks whose landing a contact told of, this step
    float m_spin = 0.0f;
    float m_spin_peak = 0.0f;
    u32 m_laid = 0;
    u32 m_kept = 0;
    Dust* m_dust = nullptr;
    BreakEvents* m_breaks = nullptr;
};

} // namespace giant::sim
