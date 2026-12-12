# woods1: the sandbox woods, main 6f92b4b

Run on 12 Dec, 1:25-1:28 PM, with `python woods_probe.py giant_editor.exe 2560 1440 --background` (probe/woods_probe.py at 8403d70 on this branch).
The Claude app was in front the whole time; the editor never came to the front (1,509 checks, 0.1 s apart).
No game was running.

- woods_probe.log: the full output.
- woods_<place>_<view>.png, the whole editor window at 2560x1440.
  - Places: deep, edge, floor, west.
  - Views: lit, lighting, shadow_search, shadow_filter, softness0 (shadow_softness 0), nomsaa (multisampling off).
