# woods5: woods bounce light at 3840x2054, main 97aa095 against PR d1df18a

Run on 13 Dec: main 7:55-8:02 PM, PR 8:02-8:09 PM. Each ran `python woods_probe.py giant_editor.exe 3840 2054 --background` (probe c4b3c40, all default places), with no game running and the GPU at 0% before each run.
No half_size_bounce=false pass: the probe has no way to change that setting.

| Place | Main shading | PR shading | PR bounce light | PR shading+bounce | GI off saves (main / PR) |
|---|---|---|---|---|---|
| deep | 12.14 | 10.63 | 1.08 | 11.71 | 2.78 / 1.20 |
| edge | 10.52 | 9.43 | 0.68 | 10.11 | 2.11 / 1.03 |
| floor | 15.05 | 13.74 | 1.16 | 14.90 | 2.17 / 0.84 |
| west | 14.27 | 12.53 | 1.45 | 13.98 | 2.85 / 1.07 |
| down | 10.67 | 9.88 | 0.76 | 10.64 | 1.17 / 0.28 |
| high | 11.05 | 9.48 | 1.14 | 10.62 | 1.82 / 0.20 |
| high_west | 11.50 | 9.90 | 1.27 | 11.17 | 1.94 / 0.33 |

- SHEET_<place>_main_pr.png: rows, top to bottom: main lit, PR lit, main lighting, PR lighting (crop x 800-2600, y 300-700).
- main/, pr/: woods_probe.log and woods_<place>_<view>.png.
