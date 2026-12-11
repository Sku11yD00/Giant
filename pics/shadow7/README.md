# shadow7: new shadow debug views, draft PR #347 head 6042263

Sandbox at 17:00, day clock stopped, wind 0, 3840x2054, fov 60, defaults. The tree was warmed first (no cold views).

**The two new views do not work on this build.** set_render_settings accepts debug_view "shadow_search" and "shadow_filter" and reads them back, but the picture is the "triangles" view (random-coloured triangles). In the probe pictures, 97% of pixels are identical to probe_triangles.png. So nothing in them can be read for the soft-edge data.

- v2_/v3_ lit and lighting (JPG); v2_/v3_ search and filter (PNG, showing triangles); v2_lit_wind.jpg and v2_search_wind.png (wind 10).
- SHEET_v2_four_views.png, SHEET_v3_four_views.png: lit | lighting / search | filter.
- SHEET_K_v2_4x_four_views.png: box K at 4x in all four views.
- probe_shadow_search.png, probe_shadow_filter.png, probe_triangles.png: the check that the new names give the triangles view.
