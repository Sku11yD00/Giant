# river428: river-mouth fix (PR #428), before / after

Probe: `probe/river_pictures.py` (same as river420), run once per build with the full exe path,
editor `--background`, kept off-screen with hide_run4 (0 foreground checks, focus handed back 0 times).
Run on 2026-12-16, about 5:07 AM local.

| folder | build | Actions run / artifact | pictures | time |
|---|---|---|---|---|
| `before/` | main a22041a6 (before the river-mouth fix) | run 49741563298 / artifact 16974606881 | 38 | 105 s |
| `after/`  | main 426159ae (with PR #428) | run 49761968188 / artifact 16982174843 | 38 | 105 s |

Errors: none in either run (exit 0, no FAILED line). Each folder has `river_pictures.txt`
(camera for every picture) and `river_run_output.txt` (what the script printed).
Same file names in both folders, so pictures pair up one to one; the `river_mouth_*` ones are the river mouths.
