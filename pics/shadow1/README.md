# Feet (PR #384) and giant shadows: test on the owner's PC, 2026-12-13

Builds: PR #384 at 305e5b4 (CI artifact, run 49118591291), compared with main at c9fd6cb.
Character: the owner's local CC character with the idle and walk motion FBX files. Her pictures
are not in this folder; they stay on the owner's PC because this repo is public.
Scene: flat ground, she stands at the origin facing +z, player capsule from MCP (`travel_player`,
`set_player_input`, `step_player`, `get_player`). The toe tip and foot top come from raycasts
against her collision bodies. `get_hit_zones` gives nothing for an FBX character.

## Feet (feet_main.json, feet_pr384.json)

Front of her right-side (+x) foot, measured with level rays (z of the first hit, by height over the ground):

| size | build | 0.1 m | 0.3 m | 0.6 m | 1.0 m | 1.5 m | 2.0 m |
|---|---|---|---|---|---|---|---|
| 100x | main | 17.31 | 17.45 | 18.91 | 21.87 | 22.25 | 22.31 |
| 100x | pr384 | 22.08 | 22.18 | 22.33 | 22.31 | 21.89 | 21.16 |
| 30x | main | 5.12 | 6.55 | 6.68 | 5.23 | 4.77 | 3.92 |
| 30x | pr384 | 6.65 | 6.68 | 6.34 | 5.75 | 5.00 | 4.25 |

On main at 100x the toe bodies leave a hollow under the toes, about 5 m deep and 0.6 m high.
On the PR the hull meets the toe tip from the ground up.

a) Walking at the toes with climb off (7 s):
- main 30x: the player slid sideways along the inside of the foot from x 4.5 to 3.2 and walked on past her, ending at z -5.6. It did not stop at the toes.
- pr384 30x: the player stepped up onto the toe ramp (y 0.9, standing on her), came off the inner side and walked on past her, ending at z -5.6.
- main 100x: the player stopped at z 21.82 with x pushed from 15.5 to 16.5. The collider front is 21.9 to 22.3 at that height.
- pr384 100x: the player stopped at the toe front (z about 22.6, tip 22.22), then slid sideways along it for 3 s, stepped onto her toes and was standing on her at y 0.80 and z 19.6 when the run ended.

b) Standing on the instep and on the toes for 5 s with no input. Every run stayed `on_ground` and standing on her (owner 1), with `sliding` false. The player creeps toward the toe tip:
- pr384: velocity (0.01, -0.05, 0.07) in every case, giving dz +0.41 m and dy -0.24 m in 5 s on the instep and the toes at 30x and 100x. The 100x instep run moved only 0.16 m, because it held still for 3 s first.
- main: 30x instep +0.31 m, 30x toes -0.12 m, 100x instep +0.12 m, 100x toes -0.16 m.
- On the PR the hull top is a straight convex ramp from the toe tip to the instep: 1.2 m high at the tip, rising 0.68 m per metre, which is about 34 degrees at 100x.

c) Starting 10 m in front with climb on, walking forward for 20 s:
- main 30x and pr384 30x: the player went round or over the toes and on past her, and never ended on the foot top.
- main 100x: stuck at the toe front, never climbing.
- pr384 100x: stuck on the toe's front lip (standing on her, y 0.38, z 22.73) for the whole 20 s. It never climbed and never reached the foot top.

## Shadows (pics: on the owner's PC; numbers in shadow_log.json and shadow_table.tsv)

The PR #384 build, sun at 30 degrees elevation. Views: "ground" is 1.7 m up near her feet; "high" is 25 m up looking at her body.
Sequences: 8 captures at 0.5 s steps for 100x and 300x, idle and walk; 21 captures at 0.5 s steps during a 10 s grow from 100x to 300x.

- `drawn` stays at the 64-page budget in almost every walk or grow frame. `waiting` builds up instead of draining. From the ground near her feet it stays at 50 to 80 while she walks (100x and 300x). During the grow it climbs to 290 to 314 from the ground and to about 114 from the high view, and it drains only after growth stops. `behind` and `missing` stay 0, and `giant_joints_moved` is 140 to 166 whenever she animates. `soft_reach` grows with her: 1.02 at 100x, 3.07 at 300x. Her shadow pages are redrawn every frame because her joints move, and the 64-page budget cannot keep up. Shadows near the camera are drawn late while she moves or grows.
- Visible in the pictures: a grey-blue haze floats in the air round her shins and feet. It is drawn over the sky beside her legs, greys out the near foot, and has faint concentric rings when two frames are differenced. It appears at 100x and 300x, idle and walk.
- A faint lighter ring shows on the ground in front of her feet in the 300x high view.
- In the 100x walk high view the first two captures drew her torso untextured, pale grey; it was textured by the third capture.
- No acne, blocky shadow edges or swimming of her ground shadow showed at 4K in these views. Her long ground shadow looks steady between captures, apart from what the walk itself moves.
