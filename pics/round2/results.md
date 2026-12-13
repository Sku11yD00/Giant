# Round 2: feet (#384), jiggle (#386), giant shadows (#387 vs #384), on the owner's PC, 2026-12-13

Builds (CI artifacts `giant-editor-windows`): #384 head 5d61581 (run 49129484724), #386 head df2fe32
(run 49132451264), #387 head a617940 (run 49134673595). All runs used `--background`, RTX 5090, d3d12.
Character: the owner's local CC character with the idle and walk FBX motions. No pictures of her are in
this repo: they stay on the owner's PC. Scripts and raw logs are in this folder.

## 1. Feet, #384 at 30x and 100x (feet2_pr384.json, feet_probe_pr384.json)

She stands at the origin facing +z. The player walks toward -z at 4 m/s. The +x foot: toe tip at
z 6.69 (30x) and 22.17 (100x).

**Walking into her toes is not solid (fail).** Climb was off, the player started 8 m in front, at the foot
centre and 0.3 m to either side, for 8 s:

| size | lane | what happened | end |
|---|---|---|---|
| 30x | centre | stepped onto the toe ramp at once (y 0.7 â†’ 1.96), fell off at z 1.8 and walked on along the ground through where her heel is | z -15.8, on the ground |
| 30x | -0.3 m | onto the ramp (y 0.56), dropped off at z 3.9, walked on at y 0 | z -17.7 |
| 30x | +0.3 m | the same, up to y 1.2 | z -16.9 |
| 100x | centre | held at the toe front for about 3 s, creeping 1.4 m into it (z 22.53 â†’ 21.16, tip 22.17), then stepped onto the ramp, up to y 1.9, fell off at z 13.4 and walked on at y 0 | z 10.3 inside her foot's footprint, still walking |
| 100x | -0.3 m | slowed for 0.5 s at the tip, then walked on at y 0, sliding inward (x 14.7 â†’ 12.3) | z 2.1, never left the ground |
| 100x | +0.3 m | like the centre lane | z 8.3 |

**Climbing from the toe front onto the foot top fails at both sizes.** Climb was on, starting 3 m in front of
the tip, pushing forward for 25 s:
- 100x: up the toe ramp to y 6.3 at z 11.2 (the ramp top), then `sliding` true, then it fell to the
  ground at z 6.9 and walked out under/through the back of her foot (z -70 after 25 s). It never stood on
  the top of the foot. `climbing`/`mantling` were true only for an instant at the toe lip.
- 30x: up to y 1.18, `sliding`, fell off at z 2, walked through and away.

**Standing still on the foot (placed there), 10 s, no input.** Always stayed `standing_on` her, never `sliding`:

| size | spot | drift | m/s |
|---|---|---|---|
| 30x | instep (8.5% of size behind the tip) | 0.037 m | 0.0037 |
| 30x | mid-ramp (5% behind the tip) | 0.50 m (dy -0.28, dz +0.41: down the ramp toward the toes) | 0.050 |
| 100x | instep | 0.040 m | 0.0040 |
| 100x | mid-ramp | 0.006 m | 0.0006 |

The stand after a climb was not measured, because no climb ended on her.

**Why (ray map of her collision, x at the foot centre, feet_probe_pr384.json).** At 100x:
- Level rays from the front: the toe front is solid from 0.3 to 1.2 m up at z 22.2-22.3, leaning back above that.
- Level rays from behind (+z): at 0.3 m up the first hit is z 12.5; at 0.9 m z 9.05; at 1.5 m z 5.6;
  at 2.1 m z 2.1. **The hull's underside rises from the toes to the heel**: behind about 10 m from the tip
  there is nothing under about 2 m height. The heel and arch are hollow at ground level.
- From the side at 1 m up, the foot spans z 9 to 22 only; z 8 to -5 (her heel) is empty.
- Down rays: the top of the foot hull is a straight ramp from y 1.4 at the tip to y 6.1 at z 15 (about 34
  degrees). Behind z 14 the down ray from 60 m starts inside her leg collider, so the instep's top surface
  behind the ramp is not reached from above. The player climbing the ramp falls off its back end there.
- 30x is the same shape scaled: ground-level hits from behind start at z 3.8 (tip 6.7); the heel is open
  below about 0.6 m, and from the side at 0.3 m, z 2.4 to -1.5 is empty.

So the toe front stops the player only briefly. The player then rides up the toe ramp and drops into the
open space under the instep and heel, or walks straight through that space. The foot top past the ramp is
not something the player can reach or stand on.

## 2. Jiggle, #386 at 1x and 30x (jiggle_pr386.json)

`get_jiggle` lists, for her: joints `CC_Base_L_Breast`, `CC_Base_R_Breast`, and parts without bones `glute_l`,
`glute_r`, `belly`, `thigh_l`, `thigh_r`. Defaults: on, 2.2 Hz, damping 0.2, amount 1. Her walk clip is in
place (her position stayed 0, 0, 0). Samples at about 10 per second: 3 s idle, 10 s walk, then switch to idle
and 10 s more.

`out` in metres (max during the walk / mean in the first 2 s after the stop / mean in the last 3 s), with `reach`, the most a part may stray:

| part | 1x | 1x reach | 30x | 30x reach |
|---|---|---|---|---|
| breast L | 0.040 / 0.017 / 0.0001 | 0.044 | 1.32 / 1.25 / 0.104 | 1.319 |
| breast R | 0.035 / 0.017 / 0.0001 | 0.044 | 1.31 / 1.26 / 0.098 | 1.319 |
| glute L | 0.029 / 0.009 / 0.0001 | 0.029 | 0.88 / 0.84 / 0.038 | 0.879 |
| glute R | 0.029 / 0.011 / 0.0001 | 0.029 | 0.88 / 0.84 / 0.069 | 0.879 |
| belly | 0.020 / 0.006 / 0.0000 | 0.020 | 0.59 / 0.57 / 0.080 | 0.586 |
| thigh L | 0.015 / 0.004 / 0.0000 | 0.015 | 0.44 / 0.42 / 0.008 | 0.440 |
| thigh R | 0.015 / 0.003 / 0.0000 | 0.015 | 0.44 / 0.43 / 0.009 | 0.440 |

- Every part moves while she walks and settles after she stops. None ever passed its `reach`, so nothing
  blew up. At idle before walking all parts sit under 7 mm (30x) / 0.2 mm (1x).
- 1x: settles to under 1 mm within about 2 s of the stop.
- 30x: slower, as designed (swing period about 5.5x longer). 10 s after the stop, breasts are still at
  0.15-0.19 m, belly 0.10 m, glutes 0.04-0.07 m, thighs 0.01 m.
- **Snap at the stop:** the clip switch from walk to idle kicks every part straight to its `reach` and holds
  it there. At 30x the breasts sit at exactly 1.319 m from about 0.7 s to 3 s after the switch, belly and
  thighs about as long. At 1x they hit `reach` only briefly. While walking at 30x they also hit `reach` in the first second.
  In the owner-only pictures, at that moment the breasts look pushed down and out of shape, but nothing tears.
  This looks like the idle clip starting without a blend (a pose jump), with the clamp catching it.

## 3. Giant shadows, #387 vs #384 at 100x and 300x (shadow_pr387.json, shadow_pr384.json)

Same script for both. Window 3840x2054 (`background` true). Sun 30 degrees up. The `ground` view is 1.7 m up near
her feet; the `high` view is 25 m up. She walks (in place) at 100x and 300x, 8 captures 0.5 s apart; then
a 10 s grow from 100x to 300x, idle and walking, 21 captures 0.5 s apart. `behind` was 0 everywhere in both
builds. The GPU `shadows` pass time is from `get_engine_info` after each capture, so one frame each.

| sequence | #384 drawn | #387 drawn (giant) | #384 waiting med / max / last | #387 waiting med / max / last | joints moved | GPU shadows ms med / max #384 â†’ #387 |
|---|---|---|---|---|---|---|
| 100x walk, ground | 64 | 133-160 (69-96) | 82 / 111 / 111 | 0 / 15 / 15 | 166 | 0.340 / 0.454 â†’ 0.004 / 0.383 |
| 100x walk, high | 54-64 | 55-86 (0-22) | 20 / 22 / 21 | 0 / 0 / 0 | 146-166 | 0.154 / 0.320 â†’ 0.004 / 0.378 |
| 300x walk, ground | 64 | 160 (96) | 271 / 277 / 277 | 174 / 179 / 175 | 166 | 0.441 / 0.507 â†’ 0.440 / 0.506 |
| 300x walk, high | 31-64 | 18-94 (0-30) | 0 / 122 / 37 | 0 / 0 / 0 | 165-166 | 0.330 / 0.336 â†’ 0.341 / 0.347 |
| grow idle, ground | 64 | 65-160 (1-96) | 177 / 322 / 111 | 118 / 228 / 39 | 0-166 | 0.318 / 0.938 â†’ 0.210 / 0.594 |
| grow idle, high | 0-64 | 0-160 (0-96) | 13 / 121 / 0 | 0 / 169 / 0 | 1-166 | 0.100 / 0.295 â†’ 0.036 / 0.304 |
| grow walk, ground | 64 | 72-160 (8-96) | 287 / 329 / 304 | 171 / 236 / 171 | 154-166 | 0.293 / 0.812 â†’ 0.286 / 0.775 |
| grow walk, high | 31-64 | 31-160 (31-96) | 21 / 120 / 0 | 0 / 100 / 0 | 118-166 | 0.150 / 0.361 â†’ 0.034 / 0.447 |

- #387 raises the page budget from 64 a frame to 160, of which up to 96 go to the giant (`giant` field).
  At 100x the backlog is gone (`waiting` 0, at most 15, instead of 82-111). From the high views it is 0
  at 300x too.
- **At 300x from the ground near her feet it still does not keep up:** `drawn` sits at the 160 cap (giant
  96) every frame, and `waiting` holds at about 175 (was about 275). During the grows from the ground,
  `waiting` peaks at 228-236 (was 322-329) and is still 171 at the end of the walking grow.
- GPU shadows pass: the same or lower in every case, never above 0.78 ms in a sampled frame (#384 0.94).
  Frame GPU time median 6.2-7.7 ms in both builds. The extra pages cost no visible GPU time here.
- Pictures (owner's PC only), compared side by side: no tearing, blocky edges or patchy updates of her
  ground shadow showed in either build at 4K. Her long ground shadow looks steady and whole in every grow
  frame in both. Because the ground views graze the ground, any late pages are hard to see there.
- Still there in both builds: the grey-blue haze floating in the air beside her feet and shins (seen in
  round 1). And at 300x in the ground view her legs and feet draw pale grey, untextured, in all 8 captures, in both builds.
