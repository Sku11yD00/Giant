# Game plan: the growth horror test game (title to be picked)

The first game on Giant (owner's choice, 2026-11-28). A small, single-player,
first-person, grimdark horror game whose real job is to prove out giantess
growth: one succubus who grows, live and on screen, from a little taller
than you to the size of a mountain, and a ruined world that reacts at every
size. The big giantess survival game (thralls, base building, Conan
Exiles-style) comes later and reuses everything this one proves.

Feel reference: the owner named PILGRIM (first-person, dark, trips out from a
safe place into ruins and woods, light against the dark, a creature you avoid
more than fight). We take only genre and mechanics from that kind of game.
Nothing is copied: no names, characters, places, story, wagon, time dial or
look. Everything below is our own.

Status: owner's answers of 2026-11-28 are in (marked "Owner" below). The
rest is a draft until he says otherwise. Design only; the engine thread
builds.

## The pitch

The world has already ended. What is left is ash, drowned fields, empty
villages and one chapel whose candles still burn. Its old priest tells you
what ended it: a succubus who rose from under the cathedral, fed on the
world and has not stopped growing. Every night she wakes stronger and
bigger. The priest knows the rite that bound her once. You are the one
left to carry it out before she is too big to stop.

## Owner decisions (2026-11-28)

- **Story with checkpoints, limited lives** (not roguelite runs).
- **Her outfit stretches, rips and finally tears off completely** as she
  grows.
- **The owner has her model**; the animations still need to be made.
- **The 500 m+ finale is in the first playable.**
- **Setting: grimdark fantasy after the end of the world**, a chapel with
  a priest who warns you about the succubus who has taken over the world;
  each night she gets stronger and bigger; you are trying to defeat her.
- Title: new options to pick from (OUTGROWN no longer fits).

## Pillars

1. **Her size is the clock.** Each night she wakes a stage bigger, and
   feeding makes her grow during the night too. The player reads time by
   looking up.
2. **Every size is a different monster.** Small, she follows you through
   doors. Large, she cannot get in, so she takes the roof off. Huge, she
   is the weather: earthquakes, a shadow over the forest, an eye in the
   clouds.
3. **Growth is a tool, not only a threat.** The player can deny her food
   to slow her, or feed her on purpose (bigger is slower, louder and too
   big for the crypt). Choosing when she grows is a core decision.
4. **Dread over gore.** Sound, darkness, scale, her attention and her
   voice. She is a character, not a beast: she taunts, tempts and plays.
5. **Runs on a mainstream PC.** Every piece is designed and budgeted for an
   RTX 3060 class card with 16 GB at native resolution, then checked on the
   owner's 5090. No upscalers, no TAA (engine rules 2 and 9).

## Story structure

Six nights, six chapters. Each night: dusk at the chapel, one venture out
into a part of the ruined land, a relic of the rite to bring back, dawn.

| Night | Her size | Where you go | What you bring back |
| --- | --- | --- | --- |
| 1 | 2.4 m | the dead village | the priest's lost reliquary (tutorial: hide, lantern, sound) |
| 2 | 6 m | the manor and its cellars | the bell rope, braided from saints' hair |
| 3 | 20 m | the drowned fields and the mill | the first piece of the broken bell tongue |
| 4 | 70 m | the forest and the quarry | the second piece |
| 5 | 200 m | the crypt under the cathedral | the third piece, and the truth about her |
| 6 | 500 m+ | the cathedral tower | finale: ring the Great Bell |

**The finale (owner: in the first playable).** She is the size of a
mountain, her hands on the cathedral, her face in the storm clouds. You
climb the tower while she tears pieces of it away, re-hang the mended
tongue and ring the bell three times. Each toll staggers her and the
storm breaks; she shrinks, screaming, back into the earth. Whether the
ending is clean (or the priest has his own reason) is a later story
choice.

**The priest** stays at the chapel: warnings before each night, lore on
the relics, her history, and a voice that changes as the nights go on.
Chapel candles show your lives (below).

## Core loop of a night

1. **Chapel.** Listen to the priest, take supplies (oil, salt, chalk,
   lures), check the candles.
2. **Venture.** Explore by lantern light, light wayside shrines
   (checkpoints), solve small physical puzzles (raise a gate, drain a
   cellar, ring a lesser bell to draw her away), free survivors, find
   the relic and notes.
3. **Evade.** She is out there. Hear her, see her, hide, steer her with
   sound, light and food. Use her size against her.
4. **Return.** Bring the relic to the chapel before dawn.

**Lives (owner: limited lives).** Three candles burn on the chapel altar
each night. Killed (crushed, stepped on, drained) snuffs a candle and puts
you back at the last shrine you lit. Caught alive, she carries you to her
lair; escape it and you lose nothing, die there and a candle goes out.
All three out: the night starts again from dusk at the chapel. Earlier
nights are kept; save at the chapel and at shrines.

## The growth stages

Growth is continuous on screen (a spurt plays over 5 to 20 seconds with
sound and a world reaction).

| Stage | Height | What she can do | What the player does |
| --- | --- | --- | --- |
| 1 Waking | 2.4 m | walks through doors (ducks), searches rooms, opens wardrobes, hears footsteps | hide in small spaces, crawlways, salt lines stop her |
| 2 Looming | 6 m | cannot enter houses; looks in windows, reaches an arm through doors and windows, lifts carts | stay away from openings, use interiors as safety |
| 3 Towering | 20 m | lifts roofs off, breaks walls, steps flatten fences and carts, trees bend as she passes | go underground (cellars, mill race), move under cover |
| 4 Colossal | 70 m | footprints leave craters, steps shake the ground, sees over the forest, scoops up a house | read her by sound and shadow, move while she looks away |
| 5 Titanic | 200 m | head in the fog and clouds, a hand comes down from above, the land shakes | she is slow and nearly blind to small things, but one step is lethal |
| 6 Finale | 500 m+ | the scale of a mountain, wrapped round the cathedral | climb the tower and ring the bell |

What drives growth (all tunable data, AGENTS.md rule 8):

- **Nights.** Each dusk she wakes one stage bigger.
- **Feeding.** As a succubus she feeds on life: survivors she catches,
  livestock, and you. Each feed grows her during the night, up to half
  way to the next stage. Freeing survivors before she reaches them
  denies her; luring her to a herd feeds her on purpose.
- **Your light.** She is drawn to the lantern's warmth; close to her, an
  unshaded lantern feeds her a little. Shade it to deny her.
- **Relics.** Each relic brought home slows her feeding the next night.

The deliberate trade-off: a bigger succubus is more dangerous in the open
but cannot follow you underground, turns slowly, cannot see a small
crouched figure in the grass, and is heard from far away.

**Her outfit (owner).** It is part of the growth: whole on night 1, seams
straining on night 2, ripping on 3, torn open on 4, in shreds on 5, gone
completely by the finale. Tears happen during spurts, on screen, with
pieces of cloth falling away. Rating note: full nudity means the Steam
page needs the mature content survey and a matching age rating.

## How she behaves (the succubus brain)

States: sleeping, waking (spurt), wandering, curious (heard or saw
something), searching (last known place), hunting (sees you), reaching
(hand into a building or down from above), carrying (you are caught),
feeding.

- **Senses** scale with her: eyes at her eye height see farther but miss
  small things close to her feet; hearing works on footsteps, dropped
  items, doors, your breathing when hidden close by.
- **Moods** (data): playful, hungry, cruel, tempting. Playful toys with
  buildings and peeks in; hungry heads for food; cruel breaks things;
  tempting calls to you by name, sweet and wrong, to draw you out.
- **Voice.** She talks to you: taunts, laughs, hums, whispers that seem
  close when she is far. Silence means she is listening.
- **Story beats** are scripted moments laid over the brain: the first
  sighting through a window, the first eye at the window, the first roof
  lifted, the first time she steps over the chapel, the finale.

## Horror toolkit

- **Light and dark.** The lantern is your life. Oil is limited; shading
  the lantern hides you but blinds you. Darkness is real (local lights
  only, no fake ambient at night).
- **Sound.** Her footsteps get deeper and slower as she grows (audible
  from farther away), the ground shakes, wood creaks under her hand. A
  heartbeat rises when she looks your way.
- **Scale shots.** The eye filling a window. Fingers curling round a
  door frame. The roof gone and her face above. The shadow of a hand
  sliding over the field. These are the shots the engine must render well.
- **Hiding.** Wardrobes, beds, crawlways, cellars, tall grass, under carts.
  She checks some of them; hiding is a choice with a risk.
- **Jump scares sparingly**, earned by build-up, never cheap.
- **Unreliable safety.** The chapel holds only while its candles burn.

## The player

First person. Walk, sprint (stamina), crouch, crawl, climb and mantle
(engine has climbing), lean round corners. Holds the lantern in one hand
and one item in the other. Small inventory (gameplay module has
inventories). No weapons: you cannot hurt her until the bell.

Items: lantern oil, chalk (mark paths), salt (a line she will not cross
at stage 1), bottles and hand bells (noise lures), bait (food that makes
her grow), holy water (a moment's escape from her grip, rare), relics,
keys, notes. The map is a paper item you hold up, not a HUD map.

## First playable scope

- All six nights, short ones (10 to 15 minutes each, about 75 minutes in
  all), in one hand-built region about 1 x 1 km: chapel, dead village
  (8 to 12 enterable houses), manor (two floors and cellars), drowned
  fields and mill, forest and quarry, crypt, cathedral tower.
- One succubus, stages 1 to 6 with live spurts and outfit stages.
- Brain: all states above, two moods (playful, hungry) plus her voice.
- The priest (placeholder voice), candles, shrines, caught and lair escape.
- The finale at 500 m+.
- Main menu, settings, saves, packaged game folder (all existing engine
  pieces), a game gate run on the owner's PC.
- The owner's model for her; placeholder art elsewhere where needed.

Out of the first playable: more moods, longer nights, final voice work,
VR.

## Performance budget

- Target: RTX 3060 class, 16 GB, 1080p native, 60 fps, judged by the 99th
  percentile frame time and hitches, not the average (rule 9). This is a
  goal, not a known result: nothing has been measured on a 3060 class
  card yet. The 5090 test bench at 1440p: 120 fps.
- Night makes this cheaper and harder: almost no sun shadows, but the
  lantern and chapel candles are moving shadowed local lights. Budget: the
  lantern plus up to 6 shadowed lamps in view.
- She is one skinned character drawn from 0.3 m (her finger at your
  face) to 2 km, and at 500 m she fills the sky in the finale. Skinned
  LOD, her shadow and her light blocking at 200 to 500 m are the risks to
  measure first.
- Growth spurts, outfit tears and roof breaking must not hitch: no
  allocation or pipeline creation during a spurt; pieces made at load.

## VR-friendly from the start (VR itself is later)

- First person only; the camera is always the player's head. Caught and
  carried: no forced camera turns or rolls; the player keeps looking
  where they want, the horizon stays level, and the comfort fade is an
  option (needed later for VR anyway).
- No HUD. Oil shows in the lantern, lives are the chapel candles, the map
  is held up, health shows as breathing and vision edges.
- The lantern and items are held objects with a hand, so they map to
  motion controllers later (the owner has Index controllers).
- Camera shake from her steps is a setting and is carried mostly by sound
  and the world shaking, not the camera, so VR can drop it.
- Every rendering piece must work drawn once per eye.
- Scale is the point, and scale reads best in VR: keep real-world sizes
  (doors 2 m, her eyes at real proportions) everywhere.

## Her animations

The owner has the model; the animations are to be made. The set the
first playable needs, each working at every size (the engine slows
playback and scales stride by size, so one set serves all stages):

- Locomotion: idle, walk, slow stalk, turn, crouch through a door (stage
  1), kneel and crawl (to peer low).
- Searching: look around, lean to a window and peer in, open a wardrobe,
  lift a roof or cart, sniff and listen.
- Hands: reach through an opening, reach down from above, grab, hold the
  player, bring the player to her face, drop, scoop a house.
- Feeding and voice: feed, laugh, taunt, beckon (tempting mood).
- Growth: the spurt itself (a few variants), outfit tear reactions.
- Finale: gripping the tower, tearing at it, staggering at each toll,
  sinking away.

Motion matching (C7) needs a motion database of these. Ways to make them:
by hand in Blender, from bought motion capture packs retargeted onto her
skeleton, or captured. The engine thread can add a retargeting step so
bought or captured motion lands on her skeleton.

## Engine pieces it needs

What exists is from `docs/architecture.md`. "New" pieces go to the engine
thread, one PR each. Rough size: S under half a day, M about a day, L
two days or more.

| Need | Engine has | New work | Size |
| --- | --- | --- | --- |
| First-person player, climb, mantle | character controller, climbing and mantling (N4 part 2, part 9) | crouch, crawl, lean | S |
| Lantern | moving shadowed spot and point lights (L2a) | a light held by the player, shading it, oil | S |
| Night | day/night clock, moon, stars, height fog (L1) | none for first playable; local light-shaft fog later if the 3060 budget allows | none |
| Her model | skinned meshes with LOD, skin, eyes, strand hair, cloth (N5) | none; the owner has the model | none |
| **Her animations** | glTF import, motion database and matcher (C7) | import her clips; retarget bought or captured motion onto her skeleton | M |
| **Outfit stages** | cloth, entity pieces, physics debris | outfit pieces that strain (stretch), tear away (fall as cloth or debris) and hide, stage by stage, timed to spurts, no hitch | M |
| **Live growth** | entity scale; hair and cloth follow entity scale | animate a character's scale smoothly at runtime with hit shapes, physics, hair, cloth, shadows and LOD all following, no hitch; strand width, cloth step and LOD thresholds re-tuned by size (built at human scale) | L |
| **Motion at scale** | motion matching (C7), ragdoll (C8) | playback slows with size, stride scales, foot locking (C7d, deferred until now), footstep events | M |
| Footsteps hit the world | craters and footprints, kept damage, falling trees, breakable buildings (N4 parts 4 to 8) | footstep events drive craters, shake and audio by her size | S |
| **Reach and grab** | carry a character by a body (N4 part 9) | arm reach (IK) to a point: through a window, down from above; hand as kinematic body; struggle hook | M |
| Roof lift, scoop a house, tear the tower | breakable buildings | a grabbed piece lifted as one by her hand | S |
| **Senses at her size** | people hear and see (LW5a, LW5b), behaviours as data (LW6) | senses from her own eye height and reach, by size; she ignores tiny things close by | S |
| **Navigation at her size** | navigation, walkers | per-size routes: small uses doors and nav mesh, large walks over or breaks small things, huge uses a coarse map | M |
| Succubus brain, priest | behaviours as data, C# scripts | states, moods, growth drivers, feeding as data; the priest's lines (game side) | M (game) |
| Hiding spots, doors, salt lines | physics bodies, hinges (ragdoll joints) | door bodies, hide spots she checks, lines she will not cross | S |
| Her voice, footsteps, horror mix | audio mixer, propagation, sounds (Sound) | scale-aware footstep sounds, her voice placed near or far, music and stingers, mix states (calm, hunted) | M |
| Scripted beats, nights, lives | C# scripts, game saves | trigger volumes, a simple beat sequencer, nights as chapters, candles and shrines | S |
| Caught and carried | carry character | carry the player in her hand, lair, comfort-safe camera | S |
| Menu, settings, saves, package, gate | game mode, settings, saves, `package_game`, loading screen, game gate (N7) | the test game's world and data | none |
| Huge character far away | skinned LOD | check her LOD at 200 m, 500 m and 2 km; fix what the gate finds | S |
| **Huge character in the light** | voxel world holds static things only; skinned meshes bounce no light | a coarse voxel pose for huge characters, so a 50 to 500 m succubus blocks sky light, bounce light and voxel reflections | M to L |
| **Her shadow** | virtual shadow pages, 64 pages per frame budget | a skinned instance dirties every page under it each time it moves; at 200 to 500 m that is far over budget, so huge casters need their own shadow path | M |
| Occlusion by her | bone capsules for the nearest 1024 characters within 150 m, sized for people | range and capsule sizes scale with her (or the voxel pose replaces it) | S |
| Night interiors | voxel GI | check and fix light leaking through thin house walls at night | S |

Engine work total: about 18 to 21 PRs (four rows were added by the engine
thread's review of this table; animations and outfit stages by the
owner's answers). A piece takes about half a day end to end (two
reviewers, about 80 minutes of PR checks, then a main build of about
2 h 45 min for the owner's download), so two to three merged pieces a
day: roughly 8 to 10 days once it starts. The game side (world, brain
data, nights, priest) runs alongside, and her animations run alongside on
the owner's side. Earliest first playable: around Wednesday 2026-12-09,
Chicago time, if a first set of her animations is in by midweek. This is
an estimate; the engine thread sets its own ETAs per piece.

Suggested build order (each a playable step):

1. Her model and animations in, live growth, motion at scale (spawn her,
   grow her by command, watch her walk at every size).
2. Outfit stages; footsteps hit the world; senses and navigation at her
   size; her shadow and voxel pose (she must look right at 70 to 500 m).
3. Reach and grab, carried, roof lift.
4. Player crouch, lantern, hiding, doors.
5. Audio, scripted beats, nights, lives.
6. The region, the brain, the priest, the finale: first playable, then
   the game gate.

## Open questions for the owner

1. Title: pick from the options offered on 2026-11-28, or name it.
2. Her model: what format is it in (FBX, glTF, Blender file), and does it
   already have a skeleton? How do you plan to make the animations (by
   hand, bought packs, or capture)?
