# far2: the far woods from up high, main 45bdcd9 against PR #368 9af1925

Run on 12 Dec: main 9:01-9:02 PM, PR 9:02-9:04 PM. Each ran `WOODS_PLACES=high,high_west WOODS_QUICK=1 python woods_probe.py giant_editor.exe 3840 2054 --background` (probe c4b3c40).
No game and no other editor were running; the GPU was at 0% before each run.

- SHEET_<place>_horizon.png: the horizon band at full size (x 1300-3200, y 980-1260). Rows, top to bottom: main lit, PR lit, main far_woods, PR far_woods.
- main/, pr/: each has the five views for high and high_west (the whole editor window) and woods_probe.log.
