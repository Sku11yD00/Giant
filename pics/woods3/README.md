# woods3: the sandbox woods at 3840x2054, main 6f92b4b against PR #364 ba88bc3

Run on 12 Dec: main 5:39-5:45 PM, then the PR 5:45-5:51 PM. Each ran `python woods_probe.py giant_editor.exe 3840 2054 --background` with probe/woods_probe.py at 6442fdb.

Clean run: no game and no other editor. The GPU was at 0% before each run (3.8 / 4.0 GB in use).
The Claude app was in front, then Explorer from 5:43 PM. The editor never came to the front (7,077 checks, 0.1 s apart).

- main/ and pr/: each has woods_probe.log (full output) and woods_<place>_<view>.png (the whole editor window).
