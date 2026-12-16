# line2: big lake reflections at the basin inlet (pool 2)

- Build folder: C:\Users\gagem\Downloads\giant-editor-main-c9ef192 (main c9ef192)
- Probe: probe/line_probe.py at 243da58, run 2026-12-16 7:47 AM with `--background`, 1920x1080, finished with no errors
- 21 pictures: 3 views (inlet, inlet_low, basin_low) x 7 settings; full last_frame data in line_probe.txt

Quick read: the blocky green patches mirroring the hills show in all, planar_off, far0, far600 and screen_off, looking the same each time.
They go away only with gi_off or reflections_off, so they come from the voxel GI reflections, not the planar pass.
planar_off looks the same as all, so planar water adds nothing visible here.
Frame times from the status bar (whole frame, ms; last_frame has no GPU timing): inlet all 8.76 / far0 8.58 / far600 8.16; inlet_low 8.97 / 8.93 / 7.98; basin_low 8.18 / 8.71 / 8.92. That is noise, with no real difference.
