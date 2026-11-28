# Game plan: OUTGROWN (working title), the growth horror test game

The first game on Giant (owner's choice, 2026-11-28). A small, single-player,
first-person horror game whose real job is to prove out giantess growth:
one giantess who grows, live and on screen, from a little taller than you
to the size of a hill, and a world that reacts at every size. The big
giantess survival game (thrall, base building, Conan Exiles-style) comes
later and reuses everything this one proves.

Feel reference: the owner named PILGRIM (first-person, dark, short runs out
from a safe place into ruins and woods, light against the dark, a creature
you avoid more than fight). We take only genre and mechanics from that kind
of game. Nothing is copied: no names, characters, places, story, wagon,
time dial or look. Everything below is our own.

Status: design draft, waiting on the owner's answers (end of this file).
Design only; the engine thread builds.

## The pitch

Every night in the drowned valley of Hallowmere, the Sleeper wakes, and
every time she wakes she is bigger. You are the last bell-warden. Light
your lantern, leave the chapel, find the three lost clappers of the old
bell before she outgrows every wall that can still hide you.

## Pillars

1. **Her size is the clock.** No timer on screen: she is the timer. Each
   growth stage changes how she hunts, where she can follow you and what
   she can break. The player reads time by looking up.
2. **Every size is a different monster.** Small, she follows you through
   doors. Large, she cannot get in, so she takes the roof off. Huge, she
   is weather: earthquakes, a shadow over the forest, an eye in the clouds.
3. **Growth is a tool, not only a threat.** The player can make her grow
   on purpose (bigger means slower, louder and too big for the crypt) and
   can slow her down. Choosing when she grows is the core decision.
4. **Dread over gore.** Sound, darkness, scale and her attention. No
   gore focus; being caught means being carried off, not torn apart.
5. **Runs on a mainstream PC.** Every piece is designed and budgeted for an
   RTX 3060 class card with 16 GB at native resolution, then checked on the
   owner's 5090. No upscalers, no TAA (engine rules 2 and 9).

## Core loop

One run is one night cycle, 45 to 60 minutes for the first playable.

1. **Haven.** Start at the chapel: lit, safe while its lamps burn. Stock
   up from what you carried back (oil, chalk, salt, lures), read notes,
   choose where to go.
2. **Venture.** Head out into the valley: village, wood, manor, crypt,
   quarry. Explore by lantern light, solve small physical puzzles (raise a
   gate, drain a cellar, ring a bell to draw her away), find clappers,
   supplies and notes about who she was.
3. **Evade.** She is out there and growing. Hear her, see her, hide from
   her, steer her with sound, light and lures. Use her size against her.
4. **Return or push on.** Bring a clapper home to the haven (the haven's
   bell gets louder with each, which slows her next growth), or risk
   pushing deeper while she is still small enough to slip past.
5. **The last stage.** With three clappers, ring the old bell in the
   tower at the valley's centre, while she is at her largest.

Getting caught: she picks you up. You struggle (a short, readable input
check). Fail and she carries you to her nest. You wake there with no
lantern and must escape back to the haven: a run inside the run. Caught a
second time in one night ends the run.

## The growth stages

Growth is continuous on screen (a spurt plays over 5 to 20 seconds with
sound and a world reaction), but the design works in stages. Heights are
standing height; first playable ships stages 1 to 5, stage 6 is the finale.

| Stage | Height | What she can do | What the player does |
| --- | --- | --- | --- |
| 1 Waking | 2.4 m | walks through doors (ducks), searches rooms, opens wardrobes, hears footsteps | hide in small spaces, crawlways, salt lines stop her |
| 2 Looming | 6 m | cannot enter houses; looks in windows, reaches an arm through doors and windows, lifts carts | stay away from openings, use interiors as safety |
| 3 Towering | 20 m | lifts roofs off, breaks walls, steps flatten fences and carts, trees bend as she passes | go underground (crypt, cellars), move under cover |
| 4 Colossal | 70 m | footprints leave craters, steps shake the ground, sees over the forest, scoops up a house | read her by sound and shadow, move while she looks away |
| 5 Titanic | 200 m | head in the fog and clouds, a hand comes down from above, the valley shakes | she is slow and nearly blind to small things, but one step is lethal |
| 6 Finale | 500 m+ | the scale of a mountain, seen from the bell tower | ring the bell (finale; may slip past the first playable) |

What drives growth (all tunable data, AGENTS.md rule 8):

- **Time.** She grows a stage every 8 to 12 minutes awake.
- **Feeding.** She eats livestock, spilled grain, swellroot. Each feed
  pushes her closer to the next spurt. The player can lure her to food.
- **Your light.** Staring at your lantern from close by feeds her too
  (she is drawn to warmth). Shade the lantern to deny it.
- **The bell.** Each clapper rung at the haven slows her next spurt.
- **Stilling draught** (rare item): skip or delay one spurt.

The deliberate trade-off: a bigger giantess is more dangerous out in the
open but cannot follow you underground, turns slowly, cannot see a small
crouched figure in the grass, and is heard from far away. A player stuck
in the crypt with a 2.4 m giantess at the door may want her to grow.

## How she behaves (the giantess brain)

States: sleeping, waking (spurt), wandering, curious (heard or saw
something), searching (last known place), hunting (sees you), reaching
(hand into a building or down from above), carrying (you are caught),
feeding.

- **Senses** scale with her: eyes at her eye height see farther but miss
  small things close to her feet; hearing works on footsteps, dropped
  items, doors, your breathing when hidden close by.
- **Moods** (data): playful, hungry, sad, angry. Mood colours her hunt:
  playful toys with buildings and peeks in, hungry heads for food, angry
  breaks things. She is someone, not something: she hums, talks in an old
  language, reacts to what you do (the same "unknown ancient language"
  idea as the survival game, so the voice work carries over).
- **Story beats** are scripted moments laid over the brain: first sighting
  through a window, the first eye at the window, the first roof lifted,
  the first time she steps over the chapel.

## Horror toolkit

- **Light and dark.** The lantern is your life. Oil is limited; shading
  the lantern hides you but blinds you. Darkness is real (local lights
  only, no fake ambient at night).
- **Sound.** Her footsteps get deeper and slower as she grows (audible
  from farther away), the ground shakes, wood creaks under her hand. Her
  humming is how you know she is close and calm; silence means she is
  listening. A heartbeat rises when she looks your way.
- **Scale shots.** The eye filling a window. Fingers curling round a
  door frame. The roof gone and her face above. The shadow of a hand
  sliding over the field. These are the shots the engine must render
  well.
- **Hiding.** Wardrobes, beds, crawlways, cellars, tall grass, under carts.
  She checks some of them; hiding is a choice with a risk.
- **Jump scares sparingly**, earned by build-up, never cheap.
- **Unreliable safety.** The haven holds only while its lamps are lit.

## The player

First person. Walk, sprint (stamina), crouch, crawl, climb and mantle
(engine has climbing), lean round corners. Holds the lantern in one hand
and one item in the other. Small inventory (gameplay module has
inventories). No weapons in the first playable: you cannot hurt her.

Items: lantern oil, chalk (mark paths), salt (a line she will not cross
at stage 1), bottles and bells (noise lures), swellroot (food lure that
makes her grow), stilling draught, clappers, keys, notes. Map is a paper
item you hold up, not a HUD map.

## First playable scope

- One valley, about 1 x 1 km, hand built: chapel haven, village (8 to 12
  houses, enterable), a wood, a manor (two floors and a cellar), a crypt
  (underground), the bell tower. One region of the valley at a time is
  enough to prove it.
- One giantess, stages 1 to 5 with live spurts between them.
- Brain: all states above, two moods (curious, hungry), hearing and sight.
- Caught: pickup, carry, nest, escape.
- Items above, three clappers, the haven bell.
- Main menu, settings, save at the haven, packaged game folder (all
  existing engine pieces), a game gate run on the owner's PC.
- Placeholder art where needed, except the giantess herself, who needs a
  real model (see the questions).

Out of the first playable: stage 6 finale (stretch), more moods, more
regions, story voice lines beyond placeholders, VR.

## Performance budget

- Target: RTX 3060 class, 16 GB, 1080p native, 60 fps, judged by the 99th
  percentile frame time and hitches, not the average (rule 9). This is a
  goal, not a known result: nothing has been measured on a 3060 class
  card yet. The 5090
  test bench at 1440p: 120 fps.
- Night makes this cheaper and harder: almost no sun shadows, but the
  lantern and haven lamps are moving shadowed local lights. Budget: the
  lantern plus up to 6 shadowed lamps in view.
- The giantess is one skinned character drawn from 0.3 m (her finger at
  your face) to 2 km. Skinned LOD and her shadow at 200 m are the risks
  to measure early.
- Growth spurts and roof breaking must not hitch: no allocation or
  pipeline creation during a spurt; destruction pieces made at load.

## VR-friendly from the start (VR itself is later)

- First person only; the camera is always the player's head. Caught and
  carried: no forced camera turns or rolls; the player keeps looking
  where they want, the horizon stays level, and the comfort fade is an
  option (needed later for VR anyway).
- No HUD. Oil shows in the lantern, the map is held up, health shows as
  breathing and vision edges. All of that works on a headset.
- The lantern and items are held objects with a hand, so they map to
  motion controllers later (the owner has Index controllers).
- Camera shake from her steps is a setting and is carried mostly by sound
  and the world shaking, not the camera, so VR can drop it.
- Every rendering piece must work drawn once per eye.
- Scale is the point, and scale reads best in VR: keep real-world sizes
  (doors 2 m, her eyes at real proportions) everywhere.

## Engine pieces it needs

What exists is from `docs/architecture.md`. "New" pieces go to the engine
thread, one PR each. Rough size: S under half a day, M about a day, L
two days or more.

| Need | Engine has | New work | Size |
| --- | --- | --- | --- |
| First-person player, climb, mantle | character controller, climbing and mantling (N4 part 2, part 9) | crouch, crawl, lean | S |
| Lantern | moving shadowed spot and point lights (L2a) | a light held by the player, shading it, oil | S |
| Night | day/night clock, moon, stars, height fog (L1) | none for first playable; local light-shaft fog later if the 3060 budget allows | none |
| Giantess model | skinned meshes with LOD, skin, eyes, strand hair, cloth (N5) | none; needs the asset | none |
| **Live growth** | entity scale; hair and cloth follow entity scale | animate a character's scale smoothly at runtime with hit shapes, physics, hair, cloth, shadows and LOD all following, no hitch; strand width, cloth step and LOD thresholds re-tuned by size (built at human scale) | L |
| **Motion at scale** | motion matching (C7), ragdoll (C8) | playback slows with size, stride scales, foot locking (C7d, deferred until now), footstep events | M |
| Footsteps hit the world | craters and footprints, kept damage, falling trees, breakable buildings (N4 parts 4 to 8) | footstep events drive craters, shake and audio by her size | S |
| **Reach and grab** | carry a character by a body (N4 part 9) | arm reach (IK) to a point: through a window, down from above; hand as kinematic body; struggle hook | M |
| Roof lift, scoop a house | breakable buildings | a grabbed piece lifted as one by her hand | S |
| **Senses at her size** | people hear and see (LW5a, LW5b), behaviours as data (LW6) | senses from her own eye height and reach, by size; she ignores tiny things close by | S |
| **Navigation at her size** | navigation, walkers | per-size routes: small uses doors and nav mesh, large walks over or breaks small things, huge uses a coarse map | M |
| Giantess brain | behaviours as data, C# scripts | states, moods, growth drivers as data (game side) | M (game) |
| Hiding spots, doors, salt lines | physics bodies, hinges (ragdoll joints) | door bodies, hide spots she checks, lines she will not cross | S |
| Her voice, footsteps, horror mix | audio mixer, propagation, sounds (Sound) | scale-aware footstep sounds, music and stingers, mix states (calm, hunted) | M |
| Scripted beats | C# scripts | trigger volumes and a simple beat sequencer | S |
| Caught and carried | carry character | carry the player in her hand, nest, comfort-safe camera | S |
| Menu, settings, saves, package, gate | game mode, settings, saves, `package_game`, loading screen, game gate (N7) | the test game's world and data | none |
| Huge character far away | skinned LOD | check her LOD at 200 m and 2 km; fix what the gate finds | S |
| **Huge character in the light** | voxel world holds static things only; skinned meshes bounce no light | a coarse voxel pose for huge characters, so a 50 to 200 m giantess blocks sky light, bounce light and voxel reflections | M to L |
| **Her shadow** | virtual shadow pages, 64 pages per frame budget | a skinned instance dirties every page under it each time it moves; at 200 m that is far over budget, so huge casters need their own shadow path | M |
| Occlusion by her | bone capsules for the nearest 1024 characters within 150 m, sized for people | range and capsule sizes scale with her (or the voxel pose replaces it) | S |
| Night interiors | voxel GI | check and fix light leaking through thin house walls at night | S |

Engine work total: about 16 to 19 PRs (the last four rows were added by
the engine thread's review of this table). A piece takes about half a day
end to end (two reviewers, about 80 minutes of PR checks, then a main
build of about 2 h 45 min for the owner's download), so two to three
merged pieces a day: roughly 7 to 9 days once it starts. The game side
(world, brain data, items, beats) runs alongside. Earliest first
playable: around Tuesday 2026-12-08, Chicago time, if the giantess model
is in hand by midweek. This is an estimate; the engine thread sets its
own ETAs per piece.

Suggested build order (each a playable step):

1. Live growth + motion at scale (spawn her, grow her by command, watch).
2. Footsteps hit the world, senses and navigation at her size, her shadow
   and voxel pose (she must look right at 70 to 200 m).
3. Reach and grab, carried, roof lift.
4. Player crouch, lantern, hiding, doors.
5. Audio, scripted beats.
6. The valley, the brain, items: first playable, then the game gate.

## Open questions for the owner

1. Run structure: a short, replayable run (lose and start the night
   again, roguelite-style) or a story game with checkpoints? Draft
   assumes runs with a save at the haven.
2. How much fan-service with the horror: pure horror, or the outfit
   strains and tears in spurts? Draft assumes it strains and tears,
   tasteful, no nudity.
3. The giantess model: buy one, commission one, or start with a
   placeholder? Do you have a model from the earlier giant work?
4. Her biggest size in the first playable: stop at 200 m, or include the
   500 m+ finale?
5. Setting: the draft's dark highland valley with a chapel and bell, or
   something else (modern town, forest cabin, sci-fi)?
6. Working title OUTGROWN, or a name of your own?
