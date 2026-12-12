# bg1: the --background launch option, PR #356 head a0c20d9

Run on 12 Dec, 5:26-5:30 AM. The foreground app was Opera throughout.
`python game_gate.py giant_editor.exe --background`, then `python forest_gate.py giant_editor.exe --background`, with the gates' own resize left in.
watch.py logged every 100 ms: the foreground process and title, every top-level giant_editor.exe window (visible, minimized, z position from the top), and the foreground window's z position. It would have closed my editor at once if the editor were in front or above the window in front.

- watch_summary.txt: counts, plus every 50th sample.
- game_gate.txt, forest_gate.txt: the gates' full output.

Result: 2270 samples, 0 with the editor in front, 0 with the editor above the window in front. The editor window was visible, not minimized, at z index 411; Opera was at 53.
The watcher did not track the packaged game (Valley.exe) that game_gate runs in its second half, only the foreground; Opera stayed in front the whole time.
