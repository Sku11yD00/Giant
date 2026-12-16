# line4: 15 m posts in the big lake, why the planar mirror looks blank

- Build folder: C:\Users\gagem\Downloads\giant-editor-main-c9ef192 (main c9ef192)
- Probe: probe/line_probe.py (posts 15 m out of the water), run 2026-12-16 8:16 AM with `--background`, 1920x1080, finished with no errors
- 7 pictures, one view; post positions and last_frame data in line_probe.txt; editor/probe console output in editor_log.txt (no error, warning or failure lines)

Quick read: the red post is about 15 m from the camera and covers the middle of the frame, so the yellow and magenta posts behind it are mostly hidden.
- all: green blocky hill patches; under the red post a dark-red patch, a yellow-green smear and a magenta ring to the right.
- planar_only: only a faint, short, wobbly dark-red/purple blob at the post's foot. No long mirror image of the post, no hills.
- planar_only_vertex: about the same as planar_only, a slightly larger dark patch.
- planar_only_scale1: dark-red plus a yellow smear just under the post.
- planar_only_lod: a yellow smear under the post, no red.
- planar_only_nofoliage_far0: dark-red and yellow smears, plus the far shoreline and trees mirrored as speckled, noisy strips (the only mirror picture that shows the shore).
- nothing: no reflection, just the post's shadow wedge.
None of the mirror pictures shows a proper, sharp, full-height reflection of a 15 m post.
