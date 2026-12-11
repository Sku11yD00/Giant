# shadow5: tree shadow fix PR #340 head e475c4f against main e5834d0

Sandbox at 17:00, clock stopped, wind 0, 3840x2054, fov 60, default settings. Pictures are cropped to the 3D view.
Cameras v1/v2/v3 and boxes A-K are the same as shadow1/shadow4.

- cold_v1/v2/v3.jpg: new build, fresh start, camera never near the tree.
- warm_v1/v2/v3.jpg: new build, after 5 s beside the tree's crown.
- soft0/soft05/soft10.jpg: new build at v2, warm, softness 0 / 0.5 / 1.0 (shadows redrawn after each change).
- SHEET_crops_2x_main_s4warm_newcold_newwarm.png: 2x crops of A-K: main | shadow4 warm (3038ba7) | new cold | new warm.
- SHEET_v2_main_newcold_newwarm.png, SHEET_v3_main_newcold_newwarm.png: whole views, main | new cold | new warm.
- town_1_house_foot, town_2_crate_foot, town_3_stall_post, town_4_lantern_road, each _main.jpg and _new.jpg; SHEET_town_main_vs_new.png.
  Same four cameras as shadow4 (listed in pics/shadow4/README.md).
