# Game plan: OUTGROWN, the growth horror test game

The first game on Giant (owner's choice, 2026-11-28). A single-player,
first-person, grimdark horror pilgrimage whose real job is to prove out
giantess growth: your wife, cursed by a succubus, grows live and on screen
from human size to the size of a mountain, while you walk the trail that
might save her. The big giantess survival game (thralls, base building)
comes later and reuses everything this one proves.

Feel reference (owner): runs like PILGRIM on Steam, travelling a
pilgrimage trail through dangerous, cursed land. We take genre and
mechanics only. Nothing is copied: no names, characters, places, wagon,
time dial or look. OUTGROWN's own hook is that your companion on the
trail is the giantess herself, and she is also the threat.

Status: story and structure are the owner's (2026-11-28, 2:45 PM CT,
marked "Owner" below). Details marked "Draft" are proposals until he
says otherwise. Design only; the engine thread builds.

## Owner decisions (2026-11-28)

- **Title: OUTGROWN.**
- **Pilgrimage trail** like PILGRIM's runs, single player.
- **Prologue, two cutscenes.** One shows you and your wife at home and
  how you are together. The second: a succubus mark appears above her
  crotch, she begins to grow at once and her clothes rip off completely.
  You go to the church; they send you on a pilgrimage to the inverted
  spire in the forbidden lands, where nobody goes because of the
  monsters and the cursed ground.
- **Day: your wife** follows you along the trail, scared of growing too
  big and hurting you or anyone. As the days pass her corruption gets
  worse: more agitated, more aroused, uncontrollable growth spurts.
- **Night: the succubus** takes control. She wants to grow big enough to
  end the world, which breaks your wife's will and frees her body to the
  succubus; then she can kill you, and her soul goes home to rule her
  own realm. Until then your wife's will to keep you alive is too strong:
  the succubus cannot kill you outright.
- **Day and night cycle**, the day always gloomy and creepy (cursed land).
  By day you scavenge relics and things to sell, and ways to reduce your
  wife's size.
- **At night** you avoid her, or satisfy her to slow her growth: climb on
  her, massage her, do what she commands. She is mischievous; having fun
  with you distracts her and wastes her time. Other times she complains
  her body is too hot, ignores you and hunts the land for ways to grow.
  You can use relics and other things to stop her growing, or sneak past
  and push on, but then she grows much larger.
- **Her size is useful.** Bigger, she carries bigger things to sell to the
  trader along the way for more money. She can carry you, or you climb
  on her and command her to walk the trail.
- **The inverted spire finale.** Climb it from the bottom, hitting
  switches in order from lowest to highest; each opens new ways. She
  cannot enter; she reaches in to help you up certain parts. Her
  corruption is so high that wife and succubus keep switching. You must
  tell which one offers her hand: accept your wife's, decline the
  succubus pretending to be her. Take the succubus's hand and she
  crushes you: back to a checkpoint.
- **Ending: she is saved and back to normal.**
- **Animations: the owner makes them in Blender (or other software
  brought into Blender) and exports them in her .glb.**
- Earlier answers that still hold: checkpoints with limited lives; the
  owner has her model (Blender, exported as .glb); a 500 m+ size in the
  finale.

## Pillars

1. **She is your companion and your doom.** Every system is about her:
   help her, use her, survive her. The player should care about her.
2. **Her size is the clock and the economy.** Bigger means she carries
   more and moves you faster, and brings the end of the world closer.
   Shrinking her costs money and time.
3. **Every size plays differently.** At 4 m she walks beside you; at 30 m
   you ride her shoulder; at 150 m you climb her like a mountain; at 500 m
   she reaches into the spire.
4. **Dread and temptation.** Gloom, sound, scale, the monsters of the
   cursed land, and a succubus who plays with you rather than chases you.
5. **Runs on a mainstream PC.** Designed and budgeted for an RTX 3060 class
   card with 16 GB at native resolution, then checked on the owner's 5090.
   No upscalers, no TAA (engine rules 2 and 9).

## Structure

**Prologue (Owner).** Cutscene at home; cutscene of the mark and the
first growth; the church, where the priest names the inverted spire and
the trail to it. Playable from the church door.

**The trail (Draft).** A chain of legs through the forbidden lands. Each
leg is one day and one night, ending at one of the priest's churches (a
checkpoint, a place to rest, the trader nearby). Legs are hand built for the first playable;
later games of OUTGROWN could generate some, as PILGRIM-style runs do.

| Leg | Land (Draft) | Her size by day / night peak |
| --- | --- | --- |
| Prologue | home, village, church | 2 m to 4 m |
| 1 | the pilgrims' road out of the last town | 4 m / up to 10 m |
| 2 | the drowned marsh | 10 m / up to 30 m |
| 3 | the ash forest | 30 m / up to 80 m |
| 4 | the bone hills | 80 m / up to 200 m |
| Finale | the inverted spire | 500 m+ |

Sizes are a baseline: how the nights go moves them a lot (below).

**Landmarks along the road (Owner, 2026-11-28).** As you travel the
trail, landmarks come into view beside the road:

- **Abandoned villages and cities**, and the dungeons under them: where
  you scavenge relics, valuables and the means to shrink her. Bigger
  ruins hold bigger loot (and bigger dangers), so her size decides what
  you can carry off.
- **Churches the priest set up ahead of you.** Places to rest, for you
  and for her even when she is huge, and where the relics and items you
  found can reduce her size and her corruption. What they can do depends
  on what you bring.

Draft details: each church has consecrated ground around it (a ring of
standing stones, wide enough for her to lie down at any size) so she can
rest outside while you go in. Inside, the altar takes offerings: a relic
for a rite that shrinks her, holy items that lower corruption, rarer ones
that do both. Resting there passes the night safely once, as a
checkpoint, and calms her spurts for a while. The priest himself is never
there, only his signs (Draft: candles still warm, notes left for you),
which keeps a small mystery about how he stays ahead of you. The
trader travels between churches.

**Doom (Draft).** If she reaches world-ending size (about 1,500 m, data)
before the spire, the world ends: game over, back to the start of the
leg. That is the succubus's win and the reason every night matters.

**Lives (Draft).** Death comes from the cursed land, not from her
directly: monsters, falls, traps, being caught underfoot by accident,
and the false hand at the spire. Three lives per leg; a death costs one
and returns you to the last checkpoint (the priest's churches and shrines along a
leg). Losing all three restarts the leg.

## Day: your wife

- She follows you along the trail, keeps her distance, watches where she
  steps. Command her: follow, wait, carry this, carry me, walk the trail
  (you riding).
- **Carrying.** At every size she can pick up loot too big for you:
  a cart, a bell, a statue, at 80 m a whole ruined chapel. Bigger loot
  sells for more to the trader.
- **Riding and climbing.** She carries you in her hand or on her
  shoulder; or you climb up on her yourself and command her to walk.
  Riding covers ground fast; on foot you find more.
- **Corruption** (a hidden meter, shown through her) rises each day and
  with each night's growth. Higher corruption: she snaps at you, flirts
  more, has spurts she cannot stop, and the night comes on harder.
- **She is afraid.** Her lines and behaviour show it: she apologises, she
  pulls back when she nearly steps on you, she cries after a spurt. She
  should feel like someone, not something.
- **Scavenging.** You search ruins for relics, valuables, and the means
  to reduce her size (Draft: penitent's ash, binding chains, holy water,
  a rare shrinking rite at some shrines). Sell to the trader, buy what
  shrinks her or holds her back.

## Night: the succubus

The same body, a different person: her eyes and the mark glow, her
voice changes, she moves like a predator at play. Her goal is to grow.
She cannot kill you; she can use, tease, carry off, and outgrow you.

Her moods (Draft, data):

- **Playful** (most nights early on). She wants to play with you: she
  commands you to climb her, massage her, fetch things, stay in her hand.
  Every minute she spends playing is a minute she is not growing. Obey
  well and she stays distracted; refuse and she gets bored and goes to
  grow.
- **Hot.** She complains her body is burning, ignores you and hunts the
  land for growth: cursed pools, corrupted shrines, the souls of the
  cursed land's monsters (Draft). You can race her there and seal a
  source with a relic, lure her away, or let it go.
- **Cruel** (high corruption). She destroys the land as she grows, which
  is closer to the end of the world.

Player choices at night:

1. **Satisfy her** (slows growth, costs the night's progress on the
   trail).
2. **Stop her** with relics: seal growth sources, bind her for a while
   (slows growth, costs relics you could sell).
3. **Sneak on** while she is busy (makes trail progress, she grows much
   more).

The draft balance aims for a mix being best: no single choice wins.

## Growth and her outfit

- Growth is continuous on screen (a spurt plays over 5 to 20 seconds
  with sound and a world reaction).
- **Spurts get less predictable with corruption (Owner, 2026-11-28).**
  Early on spurts are regular: similar size, at a steady rhythm, with
  warning signs (she goes quiet, flushes, the mark pulses), so the player
  learns to plan around them. As corruption rises, each spurt rolls
  wider: it can be the same as before or far bigger, and they come more
  often, with less warning. Draft numbers (data): corruption 0 to 30%,
  spurt +5 to 10% of her height every 6 to 8 minutes; 30 to 70%, +5 to
  25% every 3 to 8 minutes; 70% and up, +5 to 60% every 1 to 8
  minutes, sometimes two in a row. Slowing her (satisfying her, relics,
  rest) narrows the roll again for a while.
- **Growth feels good (Owner, 2026-11-28).** OUTGROWN is a growth fetish
  game, so spurts are sensual: she moans and breathes through them, her
  body reacts with pleasure, and the scene lingers on it. By day that
  pleasure fights her fear (she is ashamed and scared of hurting you,
  and still cannot help how it feels), which grows with corruption. By
  night the succubus revels in it openly. Each spurt has its own voice
  lines, body animation and sound, scaled to her size.
- Drivers (data): corruption over the days, growth sources at night,
  time left unchecked at night, uncontrolled spurts by day at high
  corruption. Slowed by satisfying her, relics, rest at the priest's churches.
  Reduced by shrinking means bought or found.
- **Her clothes** rip off completely in the prologue (Owner). On the trail
  she wears what you can find or make her (Draft: sheets, sailcloth, a
  tent); each spurt strains and tears it, and bigger coverings are
  something to scavenge. Rating: the game has nudity and sexual content;
  the Steam page needs the mature content survey, and it will likely be
  marked adult-only sexual content.

## The inverted spire (finale)

- A vast spire hanging point down over a chasm (Draft look), 600 m or
  more, too narrow inside for her to enter.
- You climb from the bottom up, hitting switches in order from lowest to
  highest; each powers the spire's next level and opens new ways
  (Owner).
- Some gaps you can only cross with her help: her hand reaches in
  through openings to lift you. Wife and succubus switch back and forth.
  Accept your wife's hand; decline the succubus's. The wrong hand
  crushes you: back to the last checkpoint (Owner).
- **Telling them apart (Draft).** The prologue's first cutscene sets up
  small true details of your wife, and the spire tests them: her
  wedding ring on the right finger, the way she says your name, a habit
  (two taps before she lifts you), the mark's glow seen through the
  opening, her breathing. Early on the tells are clear; near the top
  the succubus copies more of them.
- **The top.** The last switch wakes the spire; its rite tears the
  succubus out of her. **Ending (Owner): she is saved and back to her
  normal size.**

## Monsters of the cursed land (Draft)

PILGRIM-style danger on the trail: creatures that hunt by sound and
dark, worse at night. No weapons in the first playable: light, relics,
noise lures and hiding repel them, and your wife defends you by day
(at 30 m she simply steps on them). Two kinds for the first playable:
a pack hunter and a lurker in ruins.

## The player

First person. Walk, sprint (stamina), crouch, climb and mantle (engine
has climbing), climb on her body, lean. Lantern in one hand, an item in
the other. Small inventory; money for the trader. No HUD: lantern oil
shows in the lantern, her corruption shows on her, the map is a paper
item you hold up.

## First playable scope

- The prologue: two cutscenes (the owner animates them), the church.
- Legs 1 to 3 (three days and nights), a priest's church at the end of each,
  the trader, two abandoned villages and one dungeon per leg.
- Leg 4 and the full spire finale. Finale climb: 6 switches.
- Her: day and night personas, follow and commands, carrying loot,
  riding and climbing on her, playful and hot moods, growth sources,
  shrinking means, uncontrolled spurts, the hand test at the spire.
- Two monster kinds, relics, lantern, trader, checkpoints and lives.
- Main menu, settings, saves, packaged game folder, a game gate run on
  the owner's PC (existing engine pieces).
- Her model is the owner's; placeholder art elsewhere where needed.

Out of the first playable: procedural legs, more moods, more monsters,
final voice work, VR.

## Performance budget

- Target: RTX 3060 class, 16 GB, 1080p native, 60 fps, judged by the
  99th percentile frame time and hitches, not the average (rule 9). A
  goal, not a known result: nothing has been measured on a 3060 class
  card yet. The 5090 test bench at 1440p: 120 fps.
- Gloomy days: overcast sky, fog, few hard shadows; nights: the lantern
  and a few lamps as moving shadowed local lights.
- She is one skinned character drawn from 0.3 m (her hand around you) to
  2 km, and at 500 m she fills the view at the spire. Skinned LOD, her
  shadow and light blocking at 200 to 500 m are the first risks to
  measure. Climbing on her means close-up detail on a huge skinned body.
- Growth, tearing, carrying and destruction must not hitch.

## VR-friendly from the start (VR itself is later)

- First person only; the camera is always the player's head. Carried or
  riding: no forced camera turns or rolls, horizon level, comfort
  options (vignette, fade).
- Cutscenes are staged around the player's own view where possible (the
  player is the husband), so they work on a headset.
- No HUD; held lantern, items and map; her hand and the spire's hand test
  map naturally to reaching out with a motion controller (the owner has
  Index controllers).
- Camera shake is a setting, carried mostly by sound and the world.
- Every rendering piece must work drawn once per eye.
- Real-world sizes everywhere so scale reads.

## Her animations (owner makes them)

Each set works at every size (the engine slows playback and scales
stride by size):

- Day: idle, walk, careful walk near you, kneel, sit, pick up (small and
  large things), carry, hold you in a hand, set you on her shoulder,
  offer a hand, flinch back, cry, spurt (pleasure fighting fear, stronger with corruption).
- Night: predatory walk, crouch and peer, playful idle, lie down (for
  massage), command gestures, reach into openings, grab, toy with you,
  "too hot" restlessness, feed at a growth source, spurt (pleasure),
  destroy.
- Spire: reach in, open hand offered (wife), the same faked (succubus),
  crush.
- Prologue cutscenes: hand-animated by the owner; facial shapes for
  speech and expressions (shape keys come in with the .glb).

## Engine pieces it needs

What exists is from `docs/architecture.md`. "New" pieces go to the engine
thread, one PR each. Rough size: S under half a day, M about a day, L
two days or more.

| Need | Engine has | New work | Size |
| --- | --- | --- | --- |
| First-person player, climb, mantle | character controller, climbing and mantling (N4 part 2, part 9) | crouch, lean | S |
| Lantern | moving shadowed spot and point lights (L2a) | a light held by the player, oil | S |
| Gloomy days, nights | day/night clock, weather presets, height fog, clouds (L1) | a "cursed" weather that never clears | S |
| Her model | skinned meshes with LOD, skin, eyes, strand hair, cloth (N5) | none; the owner has the model | none |
| **Her animations** | glTF import with skin, clips and shape keys; motion database and matcher (C7) | her clips come in her .glb from Blender (no retargeting needed); tag clips for motion matching | S |
| **Cutscenes** | animation player, audio, cameras | a timeline: camera path, character clips, shape keys, sounds, subtitles; plays in game, skippable | M |
| **Live growth** | entity scale; hair and cloth follow entity scale | animate a character's scale smoothly at runtime with hit shapes, physics, hair, cloth, shadows and LOD following, no hitch; strand width, cloth step and LOD thresholds by size | L |
| **Motion at scale** | motion matching (C7), ragdoll (C8) | playback slows with size, stride scales, foot locking (C7d), footstep events | M |
| **Climbing on her** | climbing walls, moving walls' surface speed (N4 part 9) | climb a moving, growing skinned body: holds on her surface follow the pose; ride, hold on, fall off | L |
| **Carried, riding, commanding** | carry a character by a body (N4 part 9) | sit in her hand or on her shoulder while she walks, comfort-safe camera; command her to walk the trail | M |
| **Companion at her size** | navigation, follow (nav/follow.h), walkers | follows on the trail at any size, keeps clear of you, never steps on you; per-size routes (small uses paths, huge walks over things) | M |
| **Reach, grab, offer a hand** | carry a character | arm reach (IK) to a point: into openings, down to you; a hand you can step on; grab and crush | M |
| **She carries loot** | physics bodies, breakable buildings | pick up a prop or building piece and hold it in her hand as she walks | S |
| Persona looks | materials as data | animate a material value (mark and eyes glow) and swap her voice set | S |
| Footsteps hit the world | craters, footprints, kept damage, falling trees, breakable buildings (N4) | footstep events drive craters, shake and audio by size | S |
| Senses | people hear and see (LW5), behaviours as data (LW6) | her senses from her own eye height by size; monsters hunting by sound and dark | S |
| Monsters | people, walkers, perception, ragdolls | two creature kinds, chase and attack (game side behaviour data) | M (game) |
| Wife, succubus, corruption, growth drivers, trader | behaviours as data, C# scripts, gameplay inventory, UI screens from data | game side: personas, moods, commands, growth sources, trade screen, money | M (game) |
| Her voice, footsteps, horror mix | audio mixer, propagation, sounds | scale-aware footsteps, her voice near or far (moans and breathing during spurts, deeper and fuller as she grows), music and stingers, mix states | M |
| Scripted beats, legs, lives | C# scripts, game saves | trigger volumes, a beat sequencer, legs as chapters, checkpoints and lives | S |
| Inverted spire | static meshes, local lights | switches that open ways (game side), the spire as a huge interior | S (game) |
| Menu, settings, saves, package, gate | game mode, settings, saves, `package_game`, loading screen, game gate (N7) | the game's world and data | none |
| Huge character far away | skinned LOD | check her LOD at 200 m, 500 m and 2 km | S |
| **Huge character in the light** | voxel world holds static things only | a coarse voxel pose for huge characters, so she blocks sky light, bounce light and voxel reflections | M to L |
| **Her shadow** | virtual shadow pages, 64 pages per frame | huge skinned casters need their own shadow path | M |
| Occlusion by her | bone capsules within 150 m, sized for people | range and sizes scale with her | S |
| Interiors | voxel GI | check and fix light leaking through thin walls | S |

Engine work total: about 24 to 26 PRs. A piece takes about half a day end
to end (two reviewers, about 80 minutes of PR checks, then a main build of
about 2 h 45 min for the owner's download): two to three merged pieces a
day, so roughly 10 to 13 days once it starts. The game side (her brain,
legs, trader, spire, monsters) runs alongside, and her animations run on
the owner's side. Earliest first playable: around Monday 2026-12-14,
Chicago time, if a first set of her animations is in by midweek. An
estimate; the engine thread sets its own ETAs per piece.

Suggested build order (each a playable step):

1. Her model and animations in, live growth, motion at scale (spawn her,
   grow her by command, watch her walk at every size).
2. Companion at her size, carried and riding, she carries loot.
3. Climbing on her; reach, grab, offer a hand.
4. Her shadow and voxel pose, footsteps hit the world (she must look
   right at 30 to 500 m).
5. Player crouch, lantern, monsters, senses, audio.
6. Cutscenes, beats, legs, lives; the trader; the spire: first playable,
   then the game gate.

## Open questions for the owner

None right now (all answered 2026-11-28). Drafts above stand until the owner changes them.
