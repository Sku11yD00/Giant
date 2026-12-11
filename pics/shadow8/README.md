# shadow8: pale-diamond fix, draft PR #347 head 6f6ee51 against main d2f54db

The editor window was left at its launch size, 1600x900 (no resize after launch). The 3D view is 898x609 pixels: the window minus its side panels and log.
Sandbox at 17:00, day clock stopped, wind 0, fov 60, defaults. The tree was warmed first, then v2 and v3.
Both builds were taken at this same size. The pictures are cropped to the 3D view.

- v2_/v3_ lit and lighting (new: no prefix; main: main_ prefix), JPG. New only: v2_/v3_ filter and search (PNG, raw debug views).
- SHEET_v2_main_new_diff.png, SHEET_v3_main_new_diff.png: main | new | difference (red = more than 8 levels darker on new, blue = brighter).
- DIFF_v2/v3_main_vs_new.png: the difference pictures at full size.
- SHEET_v3_changed_spots_4x.png: 4x crops of spots that changed at v3, main | new.
- v2_wind_1..3 (new) and main_v2_wind_1..3: wind 10, 1 s apart.
- v3_off_<setting>.jpg: v3 with one setting off (each restored after); v3_side02 (camera 0.2 m sideways), v3_up02 (0.2 m up); v3_lit_again (after all were restored).
- town_1..4 and shade_crate, _main/_new; SHEET_town_crate_main_vs_new.png.
  shade_crate is a test crate and post placed in the grove tree's shade at (-70, 0) and (-68, 2), in this test scene only.
- Gates: not run. They resize the window after launch, which this round forbids.
