# shadow4: tree shadow fix PR #340 head 3038ba7 against main e5834d0

Sandbox at 17:00, clock stopped, wind 0, 3840x2054, default settings. Pictures are cropped to the 3D view.

- cold_v1/v2/v3.jpg: new build, fresh start, camera never near the tree.
- warm_v1/v2/v3.jpg: new build, after 5 s beside the tree's crown.
- soft0/soft05/soft10.jpg: new build at v2, warm, softness 0 / 0.5 / 1.0 (shadows redrawn after each change).
- SHEET_v2_before_cold_warm.png, SHEET_v3_before_cold_warm.png: main (shadow1) | new cold | new warm.
- SHEET_crops_2x_before_cold_warm.png: 2x crops of shards A, B, C, G, H, blurs D, E, F, I, J and box K: main | new cold | new warm.
- town_1_house_foot, town_2_crate_foot, town_3_stall_post, town_4_lantern_road, each _main.jpg and _new.jpg; SHEET_town_main_vs_new.png.
  Cameras (position -> look at, fov 60, town ground height h):
  1: (0, h+1.5, 2) -> (-4.5, h, 6); 2: (11.5, h+1.2, 41) -> (9.3, h, 44.3); 3: (-7.5, h+1.2, 40.5) -> (-10.2, h, 43.8); 4: (2, h+1.4, 15) -> (5.2, h, 19).
- v1/v2/v3 cameras are the ones from shadow1.
