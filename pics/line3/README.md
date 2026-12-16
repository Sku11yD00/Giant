# line3: posts across the big lake, does the planar mirror show anything?

- Build folder: C:\Users\gagem\Downloads\giant-editor-main-c9ef192 (main c9ef192)
- Probe: probe/line_probe.py at 14ea1d0, run 2026-12-16 8:07 AM with `--background`, 1920x1080, finished with no errors
- 10 pictures: 2 views (posts, posts_high) x 5 settings; post positions and last_frame data in line_probe.txt

Quick read:
- planar_only looks the same as nothing: no reflection of the posts, hills, trees or shoreline, only sky colour and ripples. planar_only_far0 is the same.
- all and planar_off look alike: the posts' reflections show, but torn into horizontal blocky strips, and the hills show as the flat blocky green patches.
  Turning planar off changes nothing, so those reflections come from the screen and voxel passes; the planar mirror contributes nothing visible on this lake.
- The posts only stick about 2-3 m out of the water (centred at y=15, the lake surface is near 28), so they look like short blocks.
