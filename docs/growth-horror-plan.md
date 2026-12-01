# Game plan: OUTGROWN, the giantess growth test game

The first game on Giant. A single-player, first-person journey through a
frozen, cursed land: you, a human cut off from your tribe, and a giantess
with uncontrollable growth spurts, escaping south ahead of a creeping ice
age. Its job is to prove out giantess growth and everything that comes
with it (live growth, movement at her size, paired animations at every
size, climbing and riding her). The big giantess survival game
(thralls, base building) comes later and reuses everything this one proves.

Feel references (genre and mechanics only, nothing copied):
- PILGRIM: a journey along a trail through dangerous land, short trips
  off the road to scavenge, light against the dark.
- ICO and The Last Guardian: a companion who is not a tool; the bond
  between the two is what moves the game and the story forward.
- The giantess survival game's design goal: "she should feel like
  someone, not something."

Status: setting and core of 2026-12-01 are the owner's (marked "Owner").
Details marked "Draft" are proposals until he says otherwise. Design only;
the engine thread builds.

History: the 2026-11-28 version (cursed wife, succubus by night, the
priest's churches, the inverted spire) is replaced by this one. Kept from
it: the trail loop, scavenging, hunger and a lust meter that makes spurts
unpredictable, erotic growth spurts, carrying loot, riding and climbing
on her, checkpoints and limited lives, the .glb from Blender.

## Owner decisions

2026-12-01:
- **Setting:** an unnamed, cursed, frozen land deep in an unknown fantasy
  world, in an ice age. You are separated from your tribe.
- **The journey:** a pilgrimage to escape the northern continent, with
  the ice age creeping forward behind you.
- **The ice moves with your progress, not a timer.** It advances only at
  mileage checkpoints, which stops you going back, and it stops at
  certain points so you can explore an area: scavenge for supplies and
  hunt with your spear.
- **The heart of the game is a human and a giantess** with uncontrollable
  growth spurts. You start out not trusting each other: the tribes have
  always been at war with the giantesses.
- **Survive the valley together,** managing her hunger and her lust
  (lust replaces the succubus: it is her own, and it rises as she grows),
  much as in the earlier plan.
- **The relationship develops** as you go further and hit story moments.
  She falls in love with you, and fears outgrowing you or hurting you.
  She must feel like a person, not an object. The relationship drives
  progression and story, as in ICO and The Last Guardian, with many
  paired animations at different sizes.
- **The path** has procedural tribe settlements and ancient ruins, with
  the same loop as before. **No churches:** ancient giant ruins instead,
  which you use to manage her corruption.

Earlier decisions that still hold (2026-11-28): title OUTGROWN; single
player; story with checkpoints and limited lives; growth spurts feel good
and come with moans (a growth fetish game); spurts predictable at first
and wilder (same or far bigger, more often) as her lust/corruption rises;
bigger she carries bigger things, carries you, or you climb her and
command her to walk; her model comes from Blender as .glb, the owner
makes the animations.

## Pillars

1. **Two people, one journey.** Every system is about the two of you:
   trust, need, fear, love. She is a person with her own moods, wants
   and fears.
2. **Her size is the clock and the tool.** Bigger she carries more, moves
   you faster and keeps you safer from the cold and beasts; bigger she is
   hungrier, harder to hide from the tribes and further from you.
3. **The ice is behind you.** No timer: the ice front closes in only as
   you pass markers, so pressure comes from the journey, not the clock.
4. **Paired moments at every size.** Lifting you, warming you, carrying
   you, you tending her: the same moment played at 3 m and at 100 m.
5. **Runs on a mainstream PC.** Designed for an RTX 3060 class card with
   16 GB at native resolution, then checked on the owner's 5090. No
   upscalers, no TAA (engine rules 2 and 9).

## The world

- **The north is dying.** A glacier wall and its storm (Draft name: the
  White) creep south. Behind it nothing lives.
- **The valley** is the way south: tundra, frozen rivers and lakes,
  pine forest, ice caves, a mountain pass, and at the end the sea, with
  the southern continent beyond it (Owner).
- **Tribes** of humans live scattered along the valley, all at war with
  the giantesses for as long as anyone remembers. Settlements are
  procedural (below). They will trade with you and hunt her.
- **The giantesses** are almost gone in this part of the world. Ancient
  giant ruins (stone halls, gates and stairs built for people a hundred
  metres tall) say they were once a great people. Why they grow, and why
  the tribes fear them, is the story's mystery (Draft).
- **Ice age life** to hunt and to fear (Draft): reindeer, woolly
  rhinoceros, mammoth, cave bears, dire wolves, and a few strange
  beasts of the cursed land.

## Her

- **Meeting (Draft).** Separated from your tribe in a storm, you are
  caught by the White's edge. A young giantess, a little over 3 m and
  alone, pulls you out, half curious, half afraid. Neither trusts the
  other; both need the other to survive the walk south.
- **She speaks a language you do not** at first (Draft; ties to the
  survival game's ancient language). Words come slowly through the
  journey: understanding her is part of the bond.
- **Growth.** Uncontrollable spurts, on screen, erotic (Owner). Early
  spurts are regular and announced (she goes quiet, flushes, breathes
  hard); as her lust rises they come more often and can be far bigger
  (Owner). She is ashamed and scared of them in front of you at first;
  later she lets you see how they feel.
- **Her fear** (Owner): outgrowing you, hurting you, being too big to be
  near you. Story moments return to it as she grows.
- **She falls in love with you** (Owner) as trust deepens: shown through
  how she holds you, where she puts you (closer to her face, against her
  chest for warmth), what she says once you understand her.

### Three needs (meters shown on her, not on a HUD)

| Need | Rises with | Lowered by | If ignored |
| --- | --- | --- | --- |
| Hunger | time, size (steeply), spurts | food you hunt, beasts she hunts, tribe stores (trade or raid) | she leaves to hunt, stops listening, raids settlements |
| Lust | time, size, spurts, closeness | you: paired intimate moments (massage, climbing on her, being held, what she asks of you); giant ruins | wilder spurts, more often, bigger |
| Trust | everything you do for her (feeding, tending, standing between her and a tribe, keeping promises) | lies, leaving her, betraying her to a tribe | she will not carry you, follow commands or protect you |

Trust is the progression: it unlocks what you can do together (Draft,
in order): follow, wait, carry this, lift me, carry me, let me climb
you, walk the trail with me riding, fight beside me, sleep in her hands.

### Her moods (Draft, data)

Wary (early), curious, playful, hungry, restless (lust), afraid (after a
spurt, near tribes), tender (high trust). Mood colours everything: how
close she walks, what she says, how she reacts to commands.

## The journey (the loop)

The valley is split into **stretches**. Each stretch:

1. **On the road.** Travel south together. She follows, carries you, or
   you ride her. Events on the road: a beast, a frozen river to cross
   (thin ice that will not hold her), a tribe hunting party, a storm,
   a spurt.
2. **A mileage marker.** Passing it moves the ice front up to it
   (Owner). No going back past the front.
3. **A stop.** The front halts (Owner) at a place to explore: a tribe
   settlement, ancient ruins, a hunting ground, an ice cave. Scavenge,
   hunt with your spear, trade, find what helps her. Leave when ready.
4. **Night camp.** Make fire, eat, tend each other. Nights are where
   lust peaks and most story moments happen (Draft).

**The ice front (Owner + Draft).** A wall of ice and storm on the
horizon behind you. It moves only when you pass a marker, sweeping up to
it over a minute or two (a set piece: forest snapping, the storm
rolling in). Being caught in it on the move means death by cold. At a
stop it holds still until you pass the next marker. The player is never
rushed by a hidden timer; pressure is in hunger, lust and the cold.

**Cold (Draft).** You freeze; she does not. Warmth comes from fire, furs
you scavenge or trade, and from her: carried against her body, sleeping
in her hands. The colder the stretch, the more you need her.

## Stops: settlements and ruins

**Tribe settlements (Owner: procedural).** Built from kits and placed by
rules along the valley: camps, hide tents, palisaded villages, a
mammoth-bone hall. Each has a temperament (Draft): traders, wary,
hostile, raiders. Tribes trade furs, food, tools, spear heads, and
herbs that calm her. They attack her on sight: she must hide outside
(small) or you must talk them down, sneak, or let her scare them off
(large). At her largest, tribes flee from her path, which has a cost
(lost trade, their stores left behind).

**Ancient giant ruins (Owner: replace the churches; manage her
corruption).** Ruins of the giantesses' old world, built at their scale.
Draft details:
- A sealed hall she can lie in at any size; resting there calms her
  spurts for a while and passes the night safely (a checkpoint).
- Old shrines that lower her lust when you bring what they need (herbs,
  amber, carved stones found in other ruins, tribe relics).
- Rare rites that shrink her a stage, at a high price.
- Murals and carvings that tell her people's story, which she reads to
  you once you understand her language.
- Giant-scale climbing: doors, stairs and shelves made for her, so you
  climb what she walks.

**Hunting grounds and caves.** Hunt with your spear (small game, and
with her help, big game); caves for shelter and scavenging.

## You

First person. Walk, sprint (stamina), crouch, climb and mantle, climb on
her, ride her. **A spear** (Owner): thrust, and throw for hunting;
pick it back up. Small inventory. Furs and fire for warmth. No HUD:
cold shows as frost at the screen's edge and your breath, hunger as
your hands shaking; her needs show on her.

**Lives and checkpoints** (earlier decision): three lives per stretch;
death (cold, beasts, tribes, falls, crushed by accident) returns you to
the last checkpoint (each marker and each ruin rest); all three lost
restarts the stretch.

## Paired animations at every size (Owner)

The core of how she feels like a person. Each is one paired animation
that holds both of you together and plays at any of her sizes (the
engine aligns the pair by her scale):

- Early (low trust): she grabs you out of danger; you hand her food at
  arm's length; she sniffs and studies you.
- Carrying: lift into her palm, set on her shoulder, hold against her
  chest, put down gently.
- Care: you tend a wound on her hand or foot; she warms you in cupped
  hands; she shelters you from a storm under her body.
- Lust (non-explicit framing in the plan): massage, climbing on her
  when she asks, being held close during a spurt.
- Fear and love: she pulls back from you after a spurt; she lifts you to
  her face; she sleeps curled around the camp; a kiss (late).
- Hunting together: she pins a mammoth while you strike; she flushes
  game toward you.

## The ending (Owner, 2026-12-01)

A linear story with one ending; there is no player choice.

1. **The sea.** By the valley's end she has grown so huge that she
   carries you across the ocean to the southern continent in a few
   steps (Draft: kilometres tall, the sea only up to her knees; you ride
   in her hand above the clouds).
2. **Your tribe.** On the southern shore you find your tribe, terrified
   of her.
3. **The cleansing.** Their shaman raises an artifact that cleanses her
   and shrinks her back to her original giantess size (Draft: the
   3 m girl who pulled you from the storm).
4. **The offer.** They are about to kill her. They offer you a choice:
   let them kill her and rejoin your tribe, or be exiled with her,
   because the scars of the old wars have not healed and they will never
   trust a giantess.
5. **Exile.** Your character always chooses exile with her. The two of
   you walk away together. The end.

The final scene (Owner, 2026-12-01): the offer plays as a cutscene, with
no button for the player. Back at her original size, which the game has
not shown since the start, she picks you up, small and close again as in
the first meeting, and walks off into the distance carrying you. The end.

## First playable scope

- Prologue (Draft): the storm, separation from your tribe, meeting her
  (a cutscene plus a playable rescue).
- Three stretches of the valley: three markers with the ice front,
  three stops (one settlement, one giant ruin, one hunting ground) and
  night camps, with procedural settlement and ruin placement.
- Her: growth with lust-driven spurts, hunger, trust levels with their
  unlocks, three moods, her language as a few learned words, a dozen
  paired animations, carrying, riding, climbing.
- You: spear (thrust and throw), cold and warmth, hunting two kinds of
  game, one hostile tribe kind and one trading tribe kind, one predator.
- Two story moments about her fear and the bond.
- Main menu, settings, saves, packaged game folder, game gate run on the
  owner's PC (existing engine pieces).

Out of the first playable: the full valley, the sea crossing and ending, more tribes and
beasts, full language.

## Performance budget

- Target: RTX 3060 class, 16 GB, 1080p native, 60 fps, judged by the
  99th percentile frame time and hitches, not the average (rule 9). A
  goal, not a known result. The 5090 test bench at 1440p: 120 fps.
- Snow, overcast and blizzards: few hard shadows by day, fog and falling
  snow; fires and torches at night as shadowed local lights.
- She is drawn from 0.3 m (her hand around you) to kilometres away;
  the ice front is a huge moving wall of geometry and storm. Both are
  the first things to measure.
- Growth, the ice front sweeping in, snapping forests and breaking ice
  must not hitch.

## Camera and comfort

VR is not planned (owner, 2026-12-01); the engine only stays scalable
so it could be added if ever wanted. These choices stand on their own
merits for a first-person game about scale:

- First person only; the camera is always the player's head. Carried,
  riding or in a paired animation: no forced camera turns or rolls,
  horizon level, comfort options. Paired animations move your body, not
  your view.
- No HUD; needs shown on bodies, held items, a spear you hold and throw.
- Camera shake is a setting, carried mostly by sound and the world.
- Real-world sizes everywhere so scale reads.

## Engine pieces it needs

The engine thread is building the giantess growth systems now (owner's
order of 2026-12-01: every growth system first, then a sandbox with a
first-person player and a small town, about Wed Dec 9). Those cover most
of the giant work. What OUTGROWN adds on top:

| Need | From the growth systems now being built | New for OUTGROWN | Size |
| --- | --- | --- | --- |
| Live growth, movement at her size, footsteps, follow at any size, reach/offer a hand/carry, climbing on her, riding and commanding, light and shadow at her size, voice by size | being built (engine thread, through about Dec 9) | none | none |
| Her model and animations | FBX and glTF import, Character Creator support (merged) | none | none |
| **Paired animations at any size** | carry and offer a hand (today the engine moves the player between her hand and shoulder, not a synced clip) | a paired animation: two characters' clips played in step with alignment points at any size, hand-over between a clip and physics; your body moves, your view stays yours | 2 pieces |
| **Spear** | ballistics and hits (W1a), ragdolls | held weapon, thrust (melee hit), throw and pick up | M |
| **Hunting animals** | walkers, navigation, perception, ragdolls | animal behaviours: graze, flee, herd, charge; big game she can pin | M (game) |
| **The ice front** | weather (snow, storm), destruction, falling trees | a moving glacier wall and storm that advances to a marker and stops; kills on contact; snaps forests it passes; costly on a mainstream card | 2 pieces |
| **Snow and ice** | footprints and craters, water | deep snow that keeps trails (yours and hers), frozen lakes that crack and break under her weight; costly on a mainstream card | 2 pieces |
| **Procedural settlements and ruins** | modular kits, scatter rules, breakable buildings | place settlements and ruin sites along the valley by rules from kits (seeded, saved) | M |
| Tribes | people, routines, perception, alarms (LW) | tribe behaviours: trade, wary, hostile, hunt her (game side, data) | M (game) |
| Trade | game UI screens from data, inventory | trade screen (game side) | S (game) |
| Her needs, trust, moods, language | behaviours as data, C# scripts | game side, data | M (game) |
| Cold, fire, warmth | local lights, effects (fire) | warmth from fires and her body (game side) | S (game) |
| Cutscenes | animation, audio | a timeline: camera path, clips, shape keys, sound, subtitles; skippable | 1 to 2 pieces |
| Beats, stretches, lives | C# scripts, saves | trigger volumes, beat sequencer, checkpoints | S |

Engine side for OUTGROWN after the sandbox (engine thread's count,
2026-12-01): about 10 to 12 pieces (paired animations 2, ice front 2,
snow and ice 2, spear 1, procedural sites 1, cutscenes 1 to 2, beats and
checkpoints 1, plus fixes the first playable finds), with game-side work
alongside. Each merged piece needs a 3 to 4 hour download build, one at a
time, so about one piece lands a day. From the sandbox (about Wed
2026-12-09), a first playable is around **Tue 2026-12-22 to Thu
2026-12-24**, Chicago time, if her first animations are ready. Fri Dec 18
is possible only if the list is cut to about seven pieces (for example:
a simpler ice front and snow, cutscenes later).

## Open questions for the owner

None right now (all answered 2026-12-01). Drafts above stand until the
owner changes them.
