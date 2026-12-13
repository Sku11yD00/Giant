# woods4: woods shading at 3840x2054, main 97aa095 against PR #389 5ec0b11

Run on 13 Dec: main 3:15-3:23 PM, PR 3:23-3:29 PM. Each ran `python woods_probe.py giant_editor.exe 3840 2054 --background` (probe c4b3c40, default places).
No game was running, and the GPU was at 1-7% before each run.

The owner opened their own editor at 3:29:50 PM. My watcher then stopped the PR run during its "down" place, so the PR has no high or high_west pictures, and its down settings are incomplete.
The four places asked for (deep, edge, floor, west) and the walk are complete on both builds.

- SHEET_<place>_main_pr.png: rows, top to bottom: main lit, PR lit, main shadow_filter, PR shadow_filter (crop x 1200-2800, y 900-1350).
- main/, pr/: woods_probe.log and woods_<place>_<view>.png (the whole editor window).
