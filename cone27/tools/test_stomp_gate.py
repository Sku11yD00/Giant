"""Checks the stomp gate's own arithmetic (no editor needed): python test_stomp_gate.py"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stomp_gate import (BANK, BED_DEPTH, BED_HALF, BRIMFUL, CALM, FAST, FIRST, GIANT, ONE, PROBES_X, SECOND, SIM_BUDGET_MS,  # noqa: E402
                        SLEEP_WITHIN_S, River, Watch, asleep_failures, budget_ms, cost_failures, crater_failures,
                        lake_failures, river_failures, watch_failures, water_ms)


class FakeEditor:
    """An editor whose water sleeps `sleeps_at` seconds in (None: never), a look taking a second."""

    def __init__(self, sleeps_at=None, moving=True):
        self.now, self.sleeps_at, self.moving = 0.0, sleeps_at, moving
        self.slow, self.typicals = [], []

    def clock(self):
        return self.now

    def begin_frames(self):
        return 0

    def read_frames(self, times, recorded, stop=0):
        return times + [8.0], recorded + 1

    def end_frames(self, times):
        pass

    def hover(self, frames):
        self.now += 1.0

    def last_frame(self):
        return {"water": {"sim": {"steps": 1, "cells": 16384, "behind": False}}}

    def tool(self, name, arguments=None):
        awake = self.sleeps_at is None or self.now < self.sleeps_at
        physics = {"ground": {"dents": 3, "tiles": 2}, "last_step_ms": 0.1}
        if self.moving:
            physics["moving_water"] = {"awake": awake, "wakes": 1, "still_seconds": 0.0, "mud": 0.1, "running": 0.5,
                                       "river_below": {"name": "beck", "flow_below": 0.4, "flow_at_end": 1.0} if awake else None,
                                       "slumped": 1.0, "carved": 0.0, "lakes_left": 0, "filling": 0, "raises": 0}
        return physics


def main():
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    # The ground: banks falling downstream, the channel cut in them, the river under its banks.
    r = River()
    check(r.bank(0) > r.bank(r.size) and abs(r.bank(0) - r.bank(100) - 1.0) < 1e-9, "the banks fall a centimetre a metre")
    check(abs(r.ground(50, r.z) - (r.bank(50) - BED_DEPTH)) < 1e-9, "the bed lies under the banks")
    check(r.ground(50, r.z + BED_HALF + 0.5) == r.bank(50) and r.ground(50, r.z - BED_HALF + 0.5) < r.bank(50),
          "the channel is as wide as the river")
    check(abs(r.level(50) - r.ground(50, r.z) - (BED_DEPTH - r.under_bank)) < 1e-9, "the river's depth")
    heights = r.tile_heights(1, 2)
    check(len(heights) == 64 * 64 and heights[0] == r.ground(64, 128) and heights[63] == r.ground(127, 128) and
          heights[64 * 10] == r.ground(64, 138), "a tile's heights, rows along x")
    for river in (CALM, BRIMFUL, FAST):
        check(river.size % 64 == 0 and river.ground(river.size, river.z) > 0.0, "whole tiles, over nought")
        check(0.0 < river.under_bank < BED_DEPTH, "the river in its channel")
    check(BRIMFUL.under_bank < 0.05 and FAST.flow > CALM.flow and FAST.fall > CALM.fall, "the brim-full and the fast river")
    # The blows: the first two in the bed and near each other, the bank's reaching the river out of
    # their window, the giant's in the bed with its window on the ground; the probes clear of them.
    check(abs(FIRST[1] - CALM.z) < BED_HALF and abs(SECOND[1] - CALM.z) < BED_HALF and GIANT[1] == CALM.z, "blows in the bed")
    w = River.window(FIRST)
    check(w[0] < SECOND[0] - SECOND[2] and SECOND[0] + SECOND[2] < w[1], "the second in the first's window")
    check(abs(BANK[1] - CALM.z) > BED_HALF and abs(BANK[1] - CALM.z) - BANK[2] < BED_HALF, "the third on the bank, reaching the river")
    check(BANK[0] - 1.5 * BANK[2] > w[1], "and out of the first's window, rim and all")
    g = River.window(GIANT)
    check(g[0] > 0 and g[1] < CALM.size and GIANT[2] >= 10.0, "the giant's window on the ground")
    check(abs(ONE[1] - BRIMFUL.z) < BED_HALF and River.window(ONE)[1] < BRIMFUL.size, "the one blow in the other rivers' beds")
    for x in PROBES_X:
        check(all(abs(x - b[0]) > 3 * b[2] for b in (FIRST, SECOND, BANK, GIANT)) and 0 < x < CALM.size,
              f"the probe at {x} is clear of the blows")
    check(any(x < w[0] for x in PROBES_X) and any(x > g[1] for x in PROBES_X), "probes above and below every window")
    # The water's passes and the budget.
    check(water_ms({"shading": 3.0}) is None, "no water pass: not timed")
    check(abs(water_ms({"water": 0.3, "water sim": 0.02, "shading": 3.0}) - 0.32) < 1e-9, "the water's passes summed")
    check(budget_ms("NVIDIA GeForce RTX 3060") == SIM_BUDGET_MS and budget_ms("NVIDIA GeForce RTX 5090") == 0.25 * SIM_BUDGET_MS,
          "the whole budget on a mainstream card, a quarter on a fast one")
    check(cost_failures("NVIDIA GeForce RTX 5090", 0.37, 0.49, True) == [], "a little over the river at rest passes")
    check(len(cost_failures("NVIDIA GeForce RTX 5090", 0.37, 0.70, True)) == 1, "a third of a millisecond on a fast card fails")
    check(cost_failures("NVIDIA GeForce RTX 3060", 0.37, 0.70, True) == [], "but not on a mainstream one")
    check(len(cost_failures("NVIDIA GeForce RTX 3060", 0.37, 1.5, True)) == 1, "over a millisecond fails there")
    check(len(cost_failures("NVIDIA GeForce RTX 5090", 0.37, 0.40, False)) == 1, "read on sleeping water fails")
    check(len(cost_failures("NVIDIA GeForce RTX 5090", None, 0.4, True)) == 1, "not timed fails")
    # The river after the blows.
    before = [{"name": "beck", "level": CALM.level(x), "depth": 1.2} for x in PROBES_X]
    check(river_failures(PROBES_X, before, before) == [], "a river as before passes")
    low = [dict(w) for w in before]
    low[2]["level"] -= 0.2
    check(len(river_failures(PROBES_X, before, low)) == 1, "a river standing lower fails")
    gone = list(before)
    gone[0] = None
    check(len(river_failures(PROBES_X, before, gone)) == 1, "a river gone at a place fails")
    other = [dict(w) for w in before]
    other[1]["name"] = "beck pool 1"
    check(len(river_failures(PROBES_X, before, other)) == 1, "other water in the river's place fails")

    # Lakes left.
    def lake(level, x):
        return {"name": "beck pool 1", "kind": "lake", "level": level, "bounds": {"from": [x - 4, 120], "to": [x + 20, 136]}}
    river = {"name": "beck", "kind": "river", "bounds": {"from": [0, 122], "to": [256, 134]}}
    check(lake_failures(CALM, [river]) == [] and lake_failures(CALM, [river, lake(CALM.level(96), 100)]) == [],
          "a lake at the river's level at its upstream end passes")
    check(len(lake_failures(CALM, [river, lake(CALM.level(96) + 0.25, 100)])) == 1, "a lake standing over the river fails")
    # The craters.
    wet = {"name": "beck", "level": CALM.level(100), "depth": 3.0}
    built = CALM.ground(FIRST[0], FIRST[1])
    check(crater_failures(CALM, "first", FIRST, built - 1.8, wet) == [], "a deep crater full of water passes")
    check(len(crater_failures(CALM, "first", FIRST, built - 0.2, wet)) == 1, "a crater filled in fails")
    check(len(crater_failures(CALM, "first", FIRST, built - 1.8, None)) == 1, "a dry crater fails")
    check(crater_failures(CALM, "bank", BANK, CALM.ground(BANK[0], BANK[1]) - 1.8, None, in_river=False) == [], "but the bank's may be dry")
    check(len(crater_failures(CALM, "first", FIRST, None, wet)) == 1, "no ground fails")

    # The looks at the water.
    def look(t=0.0, awake=True, wakes=1, behind=False, dents=1, tiles=1, raises=0):
        return {"t": t, "awake": awake, "wakes": wakes, "behind": behind, "still": 1.0, "mud": 0.2, "slumped": 0.0,
                "carved": 0.0, "dents": dents, "tiles": tiles, "raises": raises}

    def watch(samples, slept=None, waited=False, blows=1):
        return {"samples": samples, "slept_after": slept, "waited": waited, "blows": blows}
    ten = [look(t=i) for i in range(10)]
    check(watch_failures("a", watch(ten), 0, 1) == [], "woken once, as wanted")
    check(len(watch_failures("a", watch(ten), 1, 1)) == 1, "not woken fails")
    check(len(watch_failures("a", watch([look(wakes=2)] * 10), 1, 0)) == 1, "woken unasked fails")
    check(len(watch_failures("a", watch([look(behind=True)] * 2 + [look()] * 8), 0, 1)) == 1, "behind real time fails")
    check(watch_failures("a", watch([look()] * 9 + [look(behind=True)]), 0, 1) == [], "but for a stray look, however few")
    check(len(watch_failures("a", watch(ten, None, True), 0, 1)) == 1, "never asleep fails")
    check(watch_failures("a", watch(ten[:9] + [look(t=9, awake=False)], 31.0, True), 0, 1) == [], "asleep in time passes")
    check(len(watch_failures("a", watch([]), 0, 1)) == 1, "never looked at fails")
    check(watch_failures("a", watch([look(t=0, dents=1), look(t=20, dents=25)]), 0, 1) == [], "the ground written to once a second passes")
    check(len(watch_failures("a", watch([look(t=0, dents=1), look(t=20, dents=80)]), 0, 1)) == 1, "four times a second fails")
    check(watch_failures("a", watch([look(t=0, dents=1, tiles=4), look(t=20, dents=81, tiles=4)]), 0, 1) == [], "but not over four tiles")
    check(watch_failures("a", watch([look(behind=True)] * 4), 0, 1, timed=False) == [], "behind is not judged untimed")
    check(river_failures(PROBES_X, [None] + before[1:], before) == [], "a probe with no river to begin with is passed over")
    check(len(watch_failures("a", watch([look(t=0), look(t=10, raises=60)]), 0, 1)) == 1, "lakes raised six times a second fail")
    asleep = [look(t=i, awake=False) for i in range(5)]
    check(asleep_failures("a", watch(asleep)) == [], "asleep and left be passes")
    check(len(asleep_failures("a", watch(asleep[:4] + [look(awake=True)]))) == 1, "woken by itself fails")
    check(len(asleep_failures("a", watch(asleep[:4] + [look(awake=False, dents=2)]))) == 1, "the ground written to asleep fails")
    check(len(asleep_failures("a", watch(asleep[:4] + [look(awake=False, tiles=2)]))) == 1, "and a tile more dented")
    # The watch itself, on an editor that sleeps, one that never does, and one that tells nothing.
    editor = FakeEditor(sleeps_at=30.0)
    w = Watch(editor, editor.clock)
    check(w.until_asleep() == 30.0 and w.end()["slept_after"] == 30.0 and not w.samples[-1]["awake"] and len(w.times) == len(w.samples),
          "the watch waits until the water sleeps")
    check(w.samples[0]["below"] == 0.4 and w.samples[-1]["below"] is None, "and tells of the river below")
    editor = FakeEditor()
    w = Watch(editor, editor.clock)
    check(w.until_asleep() is None and SLEEP_WITHIN_S <= editor.now <= SLEEP_WITHIN_S + 1.0 and w.end()["waited"],
          "and no longer than it may")
    w = Watch(editor, editor.clock)
    w.run(5.0)
    check(len(w.samples) == 6, "a stage run by the clock, a look at each end")
    editor = FakeEditor(moving=False)
    try:
        Watch(editor, editor.clock).look()
        check(False, "an editor that tells nothing of the water that moves is refused")
    except RuntimeError:
        pass
    for failure in failures:
        print(f"test_stomp_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("test_stomp_gate: all checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
