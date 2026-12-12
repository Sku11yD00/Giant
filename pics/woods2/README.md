# woods2: the sandbox woods at 3840x2054, main 6f92b4b

Run on 12 Dec, 2:08-2:17 PM, with `python woods_probe.py giant_editor.exe 3840 2054 --background` (probe/woods_probe.py at 6442fdb). The window came out 3840x2054.

The timings are NOT clean. The owner's game (FLCGame-Win64-Shipping, about 8 GB of memory) came to the front 10 s after the start and stayed in front until the end, so every timing shares the GPU with the game. The editor never came to the front (5,145 checks, 0.1 s apart).

- woods_probe.log: the full output.
- woods_<place>_<view>.png: the whole editor window.
  - Places: deep, edge, floor, west, down, walk0, walk1.
  - Views: lit, lighting, shadow_search, shadow_filter, softness0/1 (plus _lighting), nomsaa.
