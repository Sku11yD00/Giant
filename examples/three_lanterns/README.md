# Three Lanterns

A whole small game, made with nothing but the editor's commands and one C#
script: take three lanterns without being caught by two guards, and the gate
opens. Everything in it is grey boxes or made by `make_world.py`.

To play it in the editor:

1. In this folder: `dotnet build -c Release` (makes `scripts/ThreeLanterns.dll`).
2. Start the editor in this folder and open the world `world` (File > Open
   world). It asks once whether the world's scripts may run.
3. Game panel, Player start, "Play from it".

To make it a game of its own: File > Export game...

What is where:

- `world/`: the level, as text. The lanterns are use points, the gate's far
  side is a trigger zone, the guards follow a behaviour (walk their round,
  chase what they see). World panel Game, "This game": its name, script and
  sound.
- `Game.cs`: what those mean. It hears what happens (`OnEvent`), keeps what it
  must remember in the game's values, and shows its own screens.
- `make_world.py`: how the level was made.

`tools/example_game_smoke.py` plays it from end to end as one of the engine's
tests: caught, again, saved, loaded, won, exported, and the export won.
