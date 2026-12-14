# woods6: shading + bounce light at 3840x2054, main 97aa095 against PR 40a80bd

Run on 13 Dec: main 9:47-9:54 PM, PR 9:54-10:02 PM. Each ran `python woods_probe.py giant_editor.exe 3840 2054 --background`, with probe 40a80bd (tools/woods_probe.py) on both builds and all default places. No game was running, and the GPU was at 0-1% before each run.

| Place | Main shading | PR shading+bounce | PR bounce light | Frame avg main -> PR | PR "bounce pass off": shading vs all on |
|---|---|---|---|---|---|
| deep | 12.04 | 11.57 | 1.03 | 16.54 -> 16.01 | 12.14 vs 11.60 / 11.59 |
| edge | 10.53 | 10.06 | 0.63 | 14.77 -> 14.32 | 10.57 vs 10.04 / 10.00 |
| floor | 15.06 | 14.79 | 1.09 | 20.10 -> 19.74 | 15.05 vs 14.75 / 14.74 |
| west | 14.21 | 13.89 | 1.38 | 19.23 -> 18.92 | 14.33 vs 13.88 / 13.87 |
| down | 10.64 | 10.42 | 0.67 | 14.94 -> 14.68 | 10.77 vs 10.48 / 10.47 |
| high | 11.05 | 10.60 | 1.12 | 15.41 -> 14.98 | 11.12 vs 10.62 / 10.61 |
| high_west | 11.45 | 11.10 | 1.25 | 15.99 -> 15.65 | 11.54 vs 11.16 / 11.09 |

- DIFF_<place>_bounce_on_minus_off.png: PR lighting minus PR nobounce_lighting, x4 around grey. Brighter means the pass makes it brighter.
- SHEET_<place>_bounce_on_off.png: PR lighting (top) and nobounce_lighting (bottom), crop x 1000-2800, y 1100-1500.
- main/, pr/: woods_probe.log and every picture, including the PR's woods_<place>_nobounce_lighting / _nobounce_lit.
