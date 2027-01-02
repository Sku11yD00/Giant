# Where everything goes in the editor

Adding something people see in the editor? Find its place here first. The
goal: nothing works only by chat or command, each setting is in one place,
and that place is where a person would look for it. If nothing here fits,
add a line to this file in the same pull request.

## The rules

| What it is | Where it goes | How |
|---|---|---|
| Something with a place in the world (a zone, a sound, a road) | A row in the Outliner, an entry in + Add, a marker and handles in the viewport, cards in Details. Never a list on a panel | An entity, or `state.placed.add(PlacedKind)` (`editor/src/placed_things.h`) |
| One thing's settings | A card in Details; automatic values with a reset dot | `state.details_cards.add` (`details_cards.h`); for a placed kind `state.placed.add_card` |
| The whole world's settings | A section of the World panel it belongs to | The panel's own file, `ui/<name>_panel.cpp` |
| The game's and the player's rules | A section of the Game panel | `state.sections.add("Game", ...)` (`panel_sections.h`), or `add_command_section` for a command's own settings (`ui/command_section.h`) |
| Something done with the mouse in the viewport | A tool on the toolbar, its options from an arrow beside it | `EditorState::tool` |
| Something to try while playing | The toolbar's Test menu | `state.tests.add` (`panel_sections.h`) |
| Something done to files | The File menu, and the Assets panel's right-click menu | `ui/file_menu.h` |
| Everything else a command can do | Its form in the Commands panel, by itself | Its schema and description |

Every control has a label in plain words, a hover tip (a line in
`ui/setting_tips.cpp`, or its own `item_help`), a command behind it, and room
in a panel 300 points wide (`beside()`, `room_for_numbers()` in `ui/look.h`).

## Panels

| Group | Panel | Holds |
|---|---|---|
| Scene | Outliner | Every thing, and by group the placed things that are not entities |
| Scene | Details | The picked thing's cards |
| Scene | Assets | Files |
| Scene | Timeline | Cutscenes |
| World | Lighting | Sun, sky light, time of day; bounce light, shadows, light shafts |
| World | Weather | Presets, clouds, wind and fog, rain and snow, storms, the ground now, what rain and frost leave on glass, how much gets on the camera's lens, icicles; whether zones or the same weather everywhere |
| World | Picture | Tone, HDR, colour, depth of field, grime on or off for the whole view, the game's graphics level |
| World | Terrain | Brush, ground layers, the ground recipe |
| World | Scatter, Scatter graph | Plants and stones by rule |
| World | Water | Live water; each lake, river and sea is a row in the Outliner with its own Details card |
| World | Effects | Particle looks |
| World | People | Everyone (one person's look, home, routine, behaviour and group), Looks, Routines (the day), Behaviours (what makes them change what they do), Groups (gangs, guards, packs: members' looks, routines and behaviours by weight, feelings about other groups and the player, spawn rules, Spawn here); places are Outliner things |
| World | Destruction | How much breaking makes and how long it stays; everything made breakable at once |
| World | Game | The game's and the player's rules; autosave; how far the world loads; where a new game begins (Player start), the player's keys (Controls: click a key, press the new one), the languages of the game's text and their strings (Languages) |
| Tools | Chat, Commands | Claude; history and a form for every command |
| Debug | Log, Engine, Profiler | Messages; graphics budgets and scripts; frame times |
| Debug | Leak finder | Snapshots of what the editor holds alive, and what grew between two of them (also File > Snapshots) |

## Details cards, in order

Transform, Shape, Look, Light, Physics, Effect and Hair are built in. A card
that says what the thing is has an `order` under 100 and comes right under
Transform, seen without scrolling: building piece 50. The other added
cards follow the built-in ones by `order`: skin 100, eyes and hair cards 110, mouth and face shading 115, face and body
shapes 120, animation 130, body 135, jiggle and growth 140, foliage 200,
grime 300, breaking 500. A road's: road 700, its look 710, wear and
weather 720, roadside 730, bake 740.
