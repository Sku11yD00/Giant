#!/usr/bin/env python3
"""The stomp gate (living ground, piece 8): rivers struck, the water that
moves timed from each blow until it sleeps again.

    python3 tools/stomp_gate.py <path to giant_editor> [editor options...]

Run it on a real GPU (the owner's PC), in a visible window (not --hidden,
which idles between frames). Every N2 and N3 feature on, at 2560x1440
where the screen allows, the simulation running. Three rivers in turn,
each in a channel 12 m wide and 1.5 m deep down falling ground:

A calm river (2 m/s, 0.3 m under its banks, the ground falling 1 in 100):
- timed at rest;
- a crater struck in its bed (the water wakes: a window of simulated
  water round the blow), the splash and the filling timed, the water's
  GPU cost read a second and a half after the blow;
- a second struck beside it while the water still moves (the same window
  takes it), timed until the water has gone still and sleeps;
- timed asleep again, once the river below runs full again;
- its bank struck farther down (a second window), until that sleeps;
- a giant's blow, 10 m in radius and 4 m deep (a window 320 m a side of
  2.5 m cells, the most ground that slides and is written back at once),
  until that sleeps.
Then a river full to its banks' brim (3 cm under them: what the blow
throws out lies thin on the banks), and a fast one (3 m/s down ground
falling 1 in 50, near the speed its own waves run at: it cuts at its
hole), each struck once and timed until it sleeps.

It passes when:
- every stage holds 60 fps without micro stutter (as the other gates:
  average under 16.7 ms, 99th percentile under 20.8 ms, at most one hitch);
- the water woke when struck asleep, and not again when struck awake, and
  slept within three minutes of the last blow in it each time;
- the water that moves adds little GPU time while awake (its passes over
  the river's at rest): under 1 ms on a mainstream card (an RTX 3060 and
  its like: docs/architecture.md's budget), and under a quarter of that on
  any other, taken to be some four times as fast (the owner's test card
  is: the budget cannot be measured where it is meant yet);
- the simulated water kept up with real time (it needed more steps than
  a frame may take at no more than a twentieth of the looks; with cells a
  metre and more wide that takes frames of a third of a second, so this
  only says the frame rate held where the speed check does not run);
- the river below the first crater ran low while the crater filled, and
  ran full again;
- once asleep the river stands as it did up and down stream of the blows
  (to 5 cm: the scene's river, which the window's water became again),
  the craters' ground lies well under the ground as built and under the
  river (so they are full), and no lake is left over the river beside it;
- the ground is written to about once a second at most while the water
  moves and not at all once it sleeps (the dents and dented tiles counted
  do not go on rising), lakes left rising are raised four times a second
  at most, and stopping the simulation puts the ground and the water back.

Not covered yet: a lake left rising slowly behind a sill (none is made
here), and what dented ground keeps loaded in a streamed world.

On CI (the null device) the water's surface is never read back, so it
never goes still: there it checks that the blows wake the water, dent the
ground and are undone by stopping, and nothing of speed, sleep or cost.
"""
import sys
import time

from gate_common import Editor, describe, frame_stats, slow_frames, speed_failures

RESOLUTION = (2560, 1440)
BED_HALF = 6.0              # the channel's half width
BED_DEPTH = 1.5
SLEEP_WITHIN_S = 180.0  # (a fast river's hole takes some 145 s to still: docs/architecture.md)
RIVER_BACK_WITHIN_S = 60.0  # the river below full again this long after the water sleeps, at most
REST_S = 5.0
SPLASH_S = 10.0
COST_AFTER_S = 1.5          # the water's GPU cost read this long after the first blow
SIM_BUDGET_MS = 1.0
# Cards the budget is meant for, by what their names hold; any other is taken to be four times as fast.
MAINSTREAM = ("3060", "3050", "2060", "1660", "1650", "4060", "RX 6600", "RX 7600", "Arc")
FAST_CARD_SHARE = 0.25
ASLEEP_SLACK_MS = 0.15      # the water's passes asleep over the same at rest (the timers' noise, deeper craters)
LEVEL_SLACK = 0.05
BEHIND_SHARE = 0.05
WRITES_A_SECOND = 1.5       # the ground written to this often at most while the water moves (once a second, and slack)
RAISES_A_SECOND = 4.0       # lakes left rising raised this often at most (LakesFilling::k_between)
LEAST_FRAMES = 120          # a stage of fewer frames is judged with the rest only
SAMPLE_EVERY = 50           # frames between looks at the water while timing


class River:
    """A channel down falling ground `size` metres a side, and the river in it."""

    def __init__(self, size=256, fall=0.01, under_bank=0.3, flow=2.0):
        self.size, self.fall, self.under_bank, self.flow = size, fall, under_bank, flow
        self.z = size / 2.0

    def bank(self, x):
        """The banks' height at x."""
        return 20.0 - self.fall * x

    def ground(self, x, z):
        """The ground as built: the banks, and the channel cut in them."""
        return self.bank(x) - (BED_DEPTH if abs(z - self.z) < BED_HALF else 0.0)

    def level(self, x):
        return self.bank(x) - self.under_bank

    def tile_heights(self, tx, tz):
        """A tile's 64 x 64 heights, rows along x."""
        return [self.ground(tx * 64 + i, tz * 64 + j) for j in range(64) for i in range(64)]

    @staticmethod
    def window(blow):
        """The window a blow wakes: (x0, x1), 128 cells a quarter of its radius wide, centred on it."""
        return blow[0] - 16.0 * blow[2], blow[0] + 16.0 * blow[2]


CALM = River(size=512)
BRIMFUL = River(under_bank=0.03)
FAST = River(fall=0.02, flow=3.0)
# The calm river's blows: x, z, radius, depth.
FIRST = (100.0, CALM.z, 4.0, 2.0)          # in the bed
SECOND = (109.0, CALM.z, 3.0, 1.5)         # beside it, in the first's window
BANK = (190.0, CALM.z + 9.0, 4.0, 2.0)     # on the bank, its edge in the river, out of the first's window
GIANT = (340.0, CALM.z, 10.0, 4.0)         # a giant's, in the bed farther down
ONE = (100.0, 128.0, 4.0, 2.0)             # the brim-full and the fast river's
PROBES_X = (20.0, 30.0, 170.0, 505.0)      # the calm river looked at here, clear of the blows


def water_ms(passes):
    """The GPU ms of the water's own passes among `passes` (name: ms), or None with none timed."""
    own = [ms for name, ms in passes.items() if "water" in name.lower()]
    return sum(own) if own else None


def budget_ms(adapter):
    """What the water that moves may add on the card named `adapter`."""
    return SIM_BUDGET_MS if any(part in adapter for part in MAINSTREAM) else SIM_BUDGET_MS * FAST_CARD_SHARE


def cost_failures(adapter, rest_ms, awake_ms, awake_through):
    """What the water's passes at rest and awake (None: not timed) fail of the budget on `adapter`;
    `awake_through`: the water moved before and after they were read."""
    if rest_ms is None or awake_ms is None:
        return ["the GPU did not time the water's passes"]
    if not awake_through:
        return ["the water slept before its GPU cost was read"]
    limit = budget_ms(adapter)
    if awake_ms - rest_ms > limit:
        return [f"the water that moves adds {awake_ms - rest_ms:.2f} ms of GPU time, over {limit:.2f} ms on {adapter}"]
    return []


def river_failures(probes_x, before, after, slack=LEVEL_SLACK):
    """What get_water's `at` for the probes says is wrong with the river after the blows."""
    failures = []
    for x, was, now in zip(probes_x, before, after):
        if not was:
            continue  # (no river there to begin with: told already)
        if not now or now["name"] != "beck":
            failures.append(f"the river is gone at x {x:.0f}: {now}")
        elif abs(now["level"] - was["level"]) > slack:
            failures.append(f"the river stands at {now['level']:.2f} m at x {x:.0f}, not {was['level']:.2f} m as before")
    return failures


def lake_failures(river, waters, slack=LEVEL_SLACK):
    """Lakes left standing over the river beside them (get_water's `water`): over its level at
    their upstream end, where it stands highest."""
    failures = []
    for w in waters:
        if w.get("kind") != "lake" or not w.get("bounds"):
            continue
        x = min(w["bounds"]["from"][0], w["bounds"]["to"][0])  # (the river runs toward +x)
        if w["level"] > river.level(x) + slack:
            failures.append(f"the lake '{w['name']}' stands at {w['level']:.2f} m, over the river beside it "
                            f"({river.level(x):.2f} m)")
    return failures


def crater_failures(river, name, blow, ground_now, water_now, in_river=True):
    """A crater's ground and water once the water sleeps: well under the ground as built, and
    (struck in the river) under the river or a lake, so full."""
    x, z, _, depth = blow
    built = river.ground(x, z)
    failures = []
    if ground_now is None or ground_now > built - 0.4 * depth:
        failures.append(f"the {name} crater's middle is at {ground_now} m: not {0.4 * depth:.1f} m under the "
                        f"ground as built ({built:.2f} m)")
    if in_river and (not water_now or (water_now["depth"] or 0.0) < 0.4 * depth):
        failures.append(f"the {name} crater holds no water {0.4 * depth:.1f} m deep: {water_now}")
    return failures


def watch_failures(name, watch, woke_before, wakes_wanted, timed=True):
    """What a stage's looks at the water (Watch.end) say is wrong: it woke as often as wanted, it
    kept up with real time (`timed`: on a real GPU), it slept in time, and the ground and the
    lakes left were not written to more often than they may be (a write of the ground counts once
    for each tile it reaches)."""
    samples = watch["samples"]
    if not samples:
        return [f"{name}: the water was never looked at"]
    failures = []
    woke = samples[-1]["wakes"] - woke_before
    if woke != wakes_wanted:
        failures.append(f"{name}: the water woke {woke} times, not {wakes_wanted}")
    behind = sum(1 for s in samples if s["behind"])
    if timed and behind > max(1, BEHIND_SHARE * len(samples)):
        failures.append(f"{name}: the water that moves ran behind real time at {behind} of {len(samples)} looks")
    if watch.get("slept_after") is None and watch.get("waited"):
        failures.append(f"{name}: the water did not sleep within {SLEEP_WITHIN_S:.0f} s (still for "
                        f"{samples[-1]['still']:.1f} s, mud {samples[-1]['mud']:.2f}, ground slid "
                        f"{samples[-1]['slumped']:.1f} m^3 and cut {samples[-1]['carved']:.1f} m^3)")
    seconds = samples[-1]["t"] - samples[0]["t"]
    blows = watch.get("blows", 0)
    tiles = max(1, max(s["tiles"] for s in samples))
    for what, key, most, each in (("the ground was written to", "dents", WRITES_A_SECOND, tiles),
                                  ("lakes left were raised", "raises", RAISES_A_SECOND, 1)):
        rose = samples[-1][key] - samples[0][key]
        if rose > each * (blows + 2 + most * seconds):
            failures.append(f"{name}: {what} {rose / each:.0f} times in {seconds:.0f} s, over {most:g} a second")
    return failures


def asleep_failures(name, watch):
    """What a stage's looks say is wrong with water that should sleep: it woke, or the ground was written to."""
    samples = watch["samples"]
    failures = []
    if any(s["awake"] for s in samples):
        failures.append(f"{name}: the water woke by itself")
    for key, what in (("dents", "dents"), ("tiles", "dented tiles")):
        if samples and samples[-1][key] != samples[0][key]:
            failures.append(f"{name}: the ground is written to with the water asleep: {what} "
                            f"{samples[0][key]} to {samples[-1][key]}")
    return failures


class Watch:
    """Frames timed in a stage, the water looked at every SAMPLE_EVERY of them."""

    def __init__(self, editor, clock=time.monotonic):
        self.editor = editor
        self.clock = clock
        self.times = []
        self.samples = []
        self.slept_after = None
        self.waited = False
        self.blows = 0
        self.recorded = editor.begin_frames()

    def look(self):
        physics = self.editor.tool("get_physics")
        frame = self.editor.last_frame()
        moving = physics.get("moving_water")
        if moving is None:  # (no other sign of it is steady: the GPU's "water sim" timer comes and goes)
            raise RuntimeError("this editor's get_physics does not tell of the water that moves (`moving_water`): "
                               "the gate needs an editor from living ground piece 8 on")
        sim = frame["water"].get("sim", {})
        below = moving.get("river_below")
        self.samples.append({"t": self.clock(), "awake": bool(moving["awake"]), "wakes": moving["wakes"],
                             "still": moving["still_seconds"], "mud": moving["mud"],
                             "running": moving["running"], "below": below["flow_below"] if below else None,
                             "behind": bool(sim.get("behind")), "steps": sim.get("steps", 0),
                             "cells": sim.get("cells", 0), "dents": physics["ground"]["dents"],
                             "tiles": physics["ground"]["tiles"], "step_ms": physics["last_step_ms"],
                             "slumped": moving["slumped"], "carved": moving["carved"],
                             "left": moving["lakes_left"], "filling": moving["filling"], "raises": moving["raises"]})
        self.times, self.recorded = self.editor.read_frames(self.times, self.recorded, len(self.samples))
        return self.samples[-1]

    def run(self, seconds):
        """Runs on for `seconds` (a look first, and one at the end)."""
        start = self.clock()
        self.look()
        while self.clock() - start < seconds:
            self.editor.hover(SAMPLE_EVERY)
            self.look()

    def until(self, done, seconds):
        """Runs on until done(look) holds, `seconds` at most. Returns how long it took (None: it did not)."""
        start = self.clock()
        while True:
            if done(self.look()):
                return self.clock() - start
            if self.clock() - start >= seconds:
                return None
            self.editor.hover(SAMPLE_EVERY)

    def until_asleep(self, seconds=SLEEP_WITHIN_S):
        self.waited = True
        self.slept_after = self.until(lambda s: not s["awake"], seconds)
        return self.slept_after

    def end(self):
        self.editor.end_frames(self.times)
        return {"samples": self.samples, "slept_after": self.slept_after, "waited": self.waited,
                "blows": self.blows, "slow": self.editor.slow, "typicals": self.editor.typicals}


def build(tool, river):
    tool("new_scene")
    tool("create_terrain", {"from": [0, 0], "to": [river.size - 1, river.size - 1], "height": 10, "samples": 64})
    tool("set_terrain_material", {"base_color": [0.30, 0.27, 0.18], "roughness": 0.9})
    for tz in range(river.size // 64):
        for tx in range(river.size // 64):
            tool("set_terrain_heights", {"cell": [tx, tz], "heights": river.tile_heights(tx, tz)})
    tool("create_water", {"name": "beck", "kind": "river", "flow": river.flow,
                          "path": [{"x": 4, "z": river.z, "width": 2 * BED_HALF, "level": river.level(4)},
                                   {"x": river.size - 6, "z": river.z, "width": 2 * BED_HALF,
                                    "level": river.level(river.size - 6)}]})


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    failures = []
    real_gpu = False
    editor = None
    try:
        on_null = "null" in sys.argv[2:]
        editor = Editor(sys.argv[1], sys.argv[2:], "stomp_gate", timeout=850 if on_null else 2400)
        tool = editor.tool
        info = tool("get_engine_info")
        real_gpu = editor.real_gpu()
        adapter = info["adapter"]
        print(f"stomp_gate: {adapter} ({info['backend']}); the water that moves may add "
              f"{budget_ms(adapter):.2f} ms of GPU time here")
        if real_gpu:
            from n2_gate import ALL_ON, set_resolution
            width, height = set_resolution(editor, *RESOLUTION)
            print(f"stomp_gate: drawing {width}x{height}")
            tool("set_render_settings", ALL_ON)
        pace = 1.0 if real_gpu else 0.2  # (the null device: a few looks a stage are enough)
        stage_times = {}
        every = []

        def timed(name, watch):
            told = watch.end()
            stats = frame_stats(watch.times)
            stage_times[name] = stats
            every.extend(watch.times)
            samples = told["samples"]
            last = samples[-1]
            print(f"stomp_gate: {name}: {describe(stats)} over {stats['frames']} frames; ground dents "
                  f"{last['dents']} on {last['tiles']} tiles, physics step "
                  f"{max(s['step_ms'] for s in samples):.2f} ms at most, the window {max(s['cells'] for s in samples)} "
                  f"cells and {max(s['steps'] for s in samples)} steps a frame at most; ground slid "
                  f"{last['slumped']:.1f} m^3, cut {last['carved']:.1f} m^3; lakes left {last['left']}, raised "
                  f"{last['raises']} times" + (f"; asleep after {told['slept_after']:.1f} s" if told["slept_after"] is not None else ""))
            slow = slow_frames(watch.times, told["slow"], told["typicals"], editor.slow_over_ms)
            if slow and real_gpu:
                print(f"stomp_gate: {slow}")
            return told

        def water_cost(name):
            passes = editor.gpu_passes(20)
            cost = water_ms(passes)
            own = ", ".join(f"{n} {ms:.3f}" for n, ms in sorted(passes.items()) if "water" in n.lower())
            print(f"stomp_gate: the water's passes {name}: " + (f"{cost:.3f} ms ({own})" if cost is not None else "not timed"))
            return cost

        def awake_now():
            return bool((tool("get_physics").get("moving_water") or {}).get("awake"))

        def wakes_now():
            return (tool("get_physics").get("moving_water") or {}).get("wakes", 0)

        def strike(watch, blow):
            x, z, radius, depth = blow
            struck = tool("dent_ground", {"point": [x, 0, z], "radius": radius, "depth": depth})
            watch.blows += 1
            if not struck.get("tiles"):
                failures.append(f"the blow at ({x:.0f}, {z:.0f}) dented no ground")

        def struck_until_asleep(name, blow):
            """A blow in sleeping water (on a real GPU), timed until it sleeps again."""
            woke, awake = wakes_now(), awake_now()
            watch = Watch(editor)
            strike(watch, blow)
            if real_gpu:
                watch.until_asleep()
            else:
                watch.run(2.0)
            told = timed(name, watch)
            failures.extend(watch_failures(name, told, woke, 0 if awake else 1, real_gpu))
            return told

        def start(river, camera, look_at):
            build(tool, river)
            tool("set_camera", {"position": camera, "look_at": look_at})
            tool("simulate", {"on": True})
            editor.hover(240)

        def stop(river, blows):
            """Stopping puts the ground back and the water to sleep."""
            tool("simulate", {"on": False})
            editor.hover(10)
            physics = tool("get_physics")
            back = tool("get_terrain", {"points": [[b[0], b[1]] for b in blows]})["heights"]
            for blow, height in zip(blows, back):
                if height is None or abs(height - river.ground(blow[0], blow[1])) > 0.01:
                    failures.append(f"stopping left the ground at ({blow[0]:.0f}, {blow[1]:.0f}) at {height} m, "
                                    f"not {river.ground(blow[0], blow[1]):.2f} m as built")
            if (physics.get("moving_water") or {}).get("awake") or physics["ground"]["dents"]:
                failures.append(f"stopping left the water awake or dents in the ground: {physics.get('moving_water')}, "
                                f"{physics['ground']}")
            left = [w["name"] for w in tool("get_water")["water"] if w["name"] != "beck"]
            if left:
                failures.append(f"stopping left water in the scene: {left}")

        # The calm river.
        start(CALM, [70, 36, CALM.z + 28], [118, 18, CALM.z])
        probes = [[x, CALM.z] for x in PROBES_X]
        before = tool("get_water", {"points": probes})["at"]
        if any(not w or w["name"] != "beck" or (w["depth"] or 0.0) < 0.5 for w in before):
            failures.append(f"the river holds no water half a metre deep along its length: {before}")
        watch = Watch(editor)
        watch.run(REST_S * pace)
        rest = timed("the river at rest", watch)
        failures += asleep_failures("the river at rest", rest)
        woke = rest["samples"][-1]["wakes"]
        rest_ms = water_cost("at rest")

        # The first blow, in the bed: the splash and the filling, the water's cost on the way.
        watch = Watch(editor)
        strike(watch, FIRST)
        watch.run(COST_AFTER_S * pace)
        awake_through = watch.samples[-1]["awake"]
        awake_ms = water_cost("awake")
        awake_through = awake_through and watch.look()["awake"]
        watch.run((SPLASH_S - COST_AFTER_S) * pace)
        splash = timed("the first blow, splash and filling", watch)
        failures += watch_failures("the first blow", splash, woke, 1, real_gpu)
        if not splash["samples"][0]["awake"]:
            failures.append("the first blow did not wake the water")
        if real_gpu:
            failures += cost_failures(adapter, rest_ms, awake_ms, awake_through)
            lows = [v for s in splash["samples"] for v in (s["running"], s["below"]) if v is not None]
            print(f"stomp_gate: the river past the crater ran at {min(lows, default=1.0):.2f} of its flow at the least")
            if min(lows, default=1.0) > 0.98:
                failures.append("the river below the first crater never ran low while the crater filled")

        # The second, beside it while the water moves: the same window; then until it sleeps.
        woke, awake = wakes_now(), awake_now()
        if real_gpu and not awake:
            print("stomp_gate: the water slept before the second blow: it wakes anew")
        watch = Watch(editor)
        strike(watch, SECOND)
        if real_gpu:
            watch.until_asleep()
        else:
            watch.run(2.0)
        second = timed("the second blow, until the water sleeps", watch)
        failures += watch_failures("the second blow", second, woke, 0 if awake else 1, real_gpu)

        def look_over(name, blows):
            """Asleep: the river as it was once it runs full again, the craters full, the ground left be."""
            watch = Watch(editor)
            back = watch.until(lambda s: s["below"] is None, RIVER_BACK_WITHIN_S)
            if back is None:
                failures.append(f"{name}: the river below does not run full again within {RIVER_BACK_WITHIN_S:.0f} s "
                                f"of the water sleeping")
            timed(f"{name}: the river below running full again", watch)
            watch = Watch(editor)
            watch.run(REST_S)
            asleep = timed(f"{name}: asleep", watch)
            failures.extend(asleep_failures(name, asleep))
            points = [[b[0], b[1]] for b, _ in blows]
            found = tool("get_water", {"points": probes + points})
            failures.extend(river_failures(PROBES_X, before, found["at"][:len(probes)]))
            failures.extend(lake_failures(CALM, found["water"]))
            heights = tool("get_terrain", {"points": points})["heights"]
            for (blow, in_river), height, water in zip(blows, heights, found["at"][len(probes):]):
                failures.extend(crater_failures(CALM, f"({blow[0]:.0f}, {blow[1]:.0f})", blow, height, water, in_river))
                print(f"stomp_gate: the crater at ({blow[0]:.0f}, {blow[1]:.0f}): ground {height} m, water {water}")
            print(f"stomp_gate: waters now: {[w['name'] for w in found['water']]}")

        if real_gpu:
            look_over("after the two blows", [(FIRST, True), (SECOND, True)])
            asleep_ms = water_cost("asleep again")
            if rest_ms is not None and asleep_ms is not None and asleep_ms - rest_ms > ASLEEP_SLACK_MS:
                failures.append(f"the water asleep takes {asleep_ms - rest_ms:.2f} ms more than at rest")

        # The third, on the bank farther down: a window of its own.
        tool("set_camera", {"position": [160, 36, CALM.z + 30], "look_at": [BANK[0], 18, CALM.z]})
        editor.hover(240)
        struck_until_asleep("the blow on the bank", BANK)
        if real_gpu:
            look_over("after the blow on the bank", [(BANK, False)])
            # A giant's.
            tool("set_camera", {"position": [290, 60, CALM.z + 70], "look_at": [GIANT[0], 16, CALM.z]})
            editor.hover(240)
            struck_until_asleep("the giant's blow", GIANT)
            look_over("after the giant's blow", [(GIANT, True)])
        stop(CALM, (FIRST, SECOND, BANK) + ((GIANT,) if real_gpu else ()))

        # The river full to the brim, and the fast one: struck once each (a real GPU's to judge: do they sleep).
        if real_gpu:
            for name, river in (("the brim-full river", BRIMFUL), ("the fast river", FAST)):
                start(river, [70, 36, river.z + 28], [118, 18, river.z])
                watch = Watch(editor)
                watch.run(REST_S)
                failures += asleep_failures(f"{name} at rest", timed(f"{name} at rest", watch))
                struck_until_asleep(f"{name} struck", ONE)
                stop(river, (ONE,))
        overall = frame_stats(every)
        print(f"stomp_gate: every stage together ({overall['frames']} frames): {describe(overall)}")
        if real_gpu:
            for name, stats in stage_times.items():
                if stats["frames"] >= LEAST_FRAMES:  # (a wait over at its first look is too few frames to judge)
                    failures += [f"{name}: {f}" for f in speed_failures(stats)]
            failures += [f"every stage together: {f}" for f in speed_failures(overall)]
        editor.close()
    except Exception as error:
        failures.append(str(error))
        if editor is not None:
            editor.kill()
    for failure in failures:
        print(f"stomp_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("stomp_gate: PASS" if real_gpu else "stomp_gate: PASS (the blows and their undoing: speed, sleep and cost need a real GPU)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
