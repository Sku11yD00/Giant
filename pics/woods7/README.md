# woods7: sun shadows pass at 3840x2054, main 551e472 against PR bf03ba5

Run on 14 Dec: main 10:31-10:39 PM, PR 10:39-10:47 PM. Each ran `python woods_probe.py giant_editor.exe 3840 2054 --background`, with probe bf03ba5 (tools/woods_probe.py) on both builds and all default places. No game was running, and the GPU was at 0-2% before each run.

GPU ms. Main total is shading + bounce light; PR total is shading + bounce light + sun shadows.

| Place | Main total | PR total | PR sun shadows pass | Frame avg main -> PR | PR "sun pass off": shading vs all on |
|---|---|---|---|---|---|
| deep | 12.01 | 10.57 | 0.87 | 16.11 -> 14.62 | 12.30 vs 10.62 / 10.62 |
| edge | 10.40 | 9.69 | 0.59 | 14.26 -> 13.56 | 10.65 vs 9.66 / 9.68 |
| floor | 15.29 | 11.86 | 1.58 | 19.91 -> 16.52 | 15.61 vs 11.87 / 11.90 |
| west | 14.42 | 11.93 | 1.31 | 19.06 -> 16.61 | 14.79 vs 11.96 / 11.96 |
| down | 10.91 | 7.63 | 1.37 | 14.75 -> 11.49 | 11.08 vs 7.64 / 7.62 |
| high | 11.03 | 10.80 | 0.54 | 15.04 -> 14.77 | 11.35 vs 10.76 / 10.76 |
| high_west | 11.51 | 11.35 | 0.53 | 15.68 -> 15.51 | 11.95 vs 11.33 / 11.35 |

- SHEET_<place>_main_pr.png: rows, top to bottom: main lit, PR lit, main shadow_filter, PR shadow_filter (crop x 1000-2800, y 1000-1400).
- main/, pr/: woods_probe.log and every picture.
