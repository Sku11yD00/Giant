# seam2: dark-line fix, PR #352 head 5d82b2b against main f47546b

Window at its launch size, 1600x900 (no resize); the 3D view is 898x609. Sandbox at 17:00, clock stopped, wind 0, defaults. The tree was warmed first.
A test crate at (-70, 0) and post at (-68, 2) were placed in the grove tree's shade (this scene only).

Files are named <build>_<camera>_<view>: main_ is f47546b, new_ is 5d82b2b. The raw shadow_search pictures are PNG; the others are JPG.
- Cameras: v2, v3, shade_ground (open ground in shade), shade_crate, street_edge (the street's edge), town_1..4.
- SHEET_v3_line_8x_main_vs_new.png: rows 328-356 of v3 (the line was row 342) at 8x, in lit, lighting and shadow_search.
- DIFF_<camera>_lit.png: new against main in lit; red = more than 8 levels darker on new, blue = brighter.
- SHEET_shade_crate_new_and_diff.png: the new picture | the difference. The changes are on the far tree line, not on the crate or the post.
