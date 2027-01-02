# C# scripting

Game logic is written in C# (.NET 10). The engine core stays C++; scripts
talk to it only through commands, the same ones the editor panels and the AI
use (`docs/ai-control.md`). So a script can do exactly what a person can, and
the engine's rules (argument checks, read-only commands) apply to scripts too.

## Writing a script

A script assembly is a .NET class library that references
`scripts/Giant.Scripting` (with `Private="false"`, so the engine's own copy
is used). Every non-abstract `Script` subclass with a parameterless
constructor is created when the assembly loads:

```csharp
using Giant;

public sealed class SunsetFade : Script
{
    private float _time;

    public override void OnStart() => Engine.Log("Hello from C#!");

    public override void OnUpdate(float deltaSeconds)
    {
        _time += deltaSeconds;
        Engine.Execute("set_clear_color", new { r = 0.8f, g = 0.3f, b = 0.1f });
    }
}
```

`Engine.Execute(command, arguments)` returns the command's JSON result and
throws `CommandFailedException` when it fails. Changes made by scripts are
game logic, so they are not added to the editor's undo history.

### Every frame: `Engine.Call`, which allocates nothing

`Engine.Execute` builds its arguments and its answer as .NET objects, so
each call leaves garbage, and garbage every frame means collector pauses
(rule 9: scripts must not allocate every frame). For what a script does
every frame, use `Engine.Call`: the arguments are written straight into a
buffer the engine keeps, and the answer is read where the engine left it.

```csharp
private static readonly Command GetCamera = new("get_camera");   // named once
private static readonly Command SetEntity = new("set_entity");

public override void OnUpdate(float deltaSeconds)
{
    WorldPosition eye;
    double yaw;
    {
        CommandReply camera = Engine.Call(GetCamera);
        eye = camera["position"u8].Position();      // [x, y, z], double precision
        yaw = camera["yaw"u8].Number();             // degrees
    }                                               // (read before the next call)
    using CommandArgs a = Engine.Args();
    a.Number("id"u8, _lantern);
    a.Position("position"u8, new WorldPosition(eye.X, eye.Y - 0.5, eye.Z));
    Engine.Call(SetEntity, a);
}
```

- Name commands once with `new Command("...")` in a `static readonly`
  field, and argument names as UTF-8 literals (`"id"u8`).
- Arguments: `Number`, `Bool`, `Text`, `Position` (a world position in
  double precision), `Vector` (`[x, y, z]`, float), `Rotation` (a quaternion
  `[x, y, z, w]`; entities take `{pitch, yaw, roll}` degrees: write those
  with `BeginObject`), and `BeginObject`/`EndObject`, `BeginList`/`Item`/
  `EndList` for nested ones. Opening new arguments ends the old;
  dispose it (`using`) after the call; send it once. NaN or infinity throws.
- The answer: `reply["name"u8]` (and `[i]` for a list item) finds a part;
  read it with `Number`, `Whole`, `Id`, `Bool`, `Position`, `Vector`, `Rotation`,
  `TextIs` or `Count` (all allocate nothing), or `Text()` (allocates a
  string). A missing part reads as the fallback you give. The answer is
  good until the next command call: reading it (or any part of it) after
  another call throws.
- A failed command throws `CommandFailedException` (that path allocates).
- The same commands and rules as `Execute`: only the way in and out differs.
  Only the script's side is garbage-free: the engine still parses and
  checks each command, so prefer commands with small answers every frame
  (`get_entity` answers some 25 fields; while simulating, an entity's
  live place is under `simulated`, not `position`).
- Opening new arguments ends any still open (they refuse to write), and
  only the main thread may open them.
- `foreach (JsonPart item in reply["list"u8].Items)` walks a list in one
  pass; `part[i]` and `Count` each read the list from its start. Read
  what you need from it before calling another command (a call inside the
  loop ends the answer it walks).

Rules the host enforces:

- Call the engine from the main thread: `OnStart`, `OnUpdate`, `OnStop`,
  `OnPersonEvent`, or code after an `await` in them. Awaits come back to the main thread at the
  start of the next update, so `async void OnUpdate` with `await` works, and
  an exception after an await is logged instead of ending the editor. A
  thread you start yourself (or `Task.Run` code) must not call the engine;
  `Engine.Execute` there throws `InvalidOperationException`. Hand its result
  back with `await` instead.
- Never block on async work (`task.Wait()`, `task.Result`) in a script: the
  awaited code needs the main thread to finish, and the main thread is the
  one waiting, so the editor would freeze. Use `await`.
- Scripts cannot load or unload scripts while they run; `load_scripts` and
  `unload_scripts` called from a script are refused.
- Arguments are numbers, strings, booleans, lists, dictionaries, vectors,
  tuples or your own objects (anonymous objects, records, classes; their
  public properties and fields), nested freely. Enums are sent by name
  (`"Storm"`), `DateTime` as ISO 8601 text, `TimeSpan` as seconds, `Guid` as
  text. Other .NET types, and NaN or infinity, are refused with an
  `ArgumentException`.

- A `WorldPosition` is sent as `[x, y, z]`, as every command takes a place.

## What happens in the game

Override `OnEvent` to hear of it, instead of asking every frame:

```csharp
public override void OnEvent(in GameEvent e)
{
    switch (e.Name)
    {
        case "game.started": Engine.Execute("ui_set_values", new { values = new { keys = 0 } }); break;
        case "zone.entered" when e.Value == "goal": Engine.Execute("open_menu", new { menu = "screen", screen = "win" }); break;
        case "ui.pressed" when e.Value == "win/again": Engine.Execute("new_game"); break;
    }
}
```

| Name | When | `Value` |
|---|---|---|
| `game.started` | play began (a new game, or Play in the editor); also once to all when scripts are loaded into a game begun already (`game.loaded` if that came from a save) | |
| `game.loaded` | a saved game is back, instead of `game.started` | its slot |
| `game.saved` | a save was written | its slot |
| `game.stopped` | play ended | |
| `zone.entered`, `zone.left` | a trigger zone (`set_trigger`) | the zone's name |
| `use.used` | a use point (`set_use`) | its name |
| `ui.pressed` | a button of the game's own screens (`ui_load_screen`) | `screen/button` |
| any other | `emit_event`, from a key (`bind_key`), a zone, a cutscene or another script | what it said |

They come before the frame's `OnUpdate`, in order. In `OnStart` the level may
still be arriving: look its things up at `game.started` and `game.loaded`
(`list_entities` takes a `name`).

## What a game remembers

Everything a script does to the level while it is played is taken back as
play stops, so playing never changes the level you made; what you edit
yourself meanwhile stays. A game save keeps what the script did (things
moved, hidden, made and taken away), and a load puts it back.

What only the script knows goes into the game's values: `set_game_values`
with `{"values": {"taken": 2}}` (numbers, texts, true or false). They are in
every save, back after a load, and gone in a new game. Read them with
`get_game_values` at `game.started` and `game.loaded`.

`new_game` begins the game anew: a "Try again" button is that one command.
`open_menu` with `"menu": "screen"` makes a screen of your own a menu: the
game stands still, and the pointer, the keys and a gamepad are its.

What the game is called, its scripts, its sounds and how its player moves
are the world's (`set_game_rules`; the Game panel, "This game" and "How the
player moves"), every path one in the working folder. Opening a world asks
you whether its scripts may run; they go again when the world is closed
(those you loaded yourself stay). `examples/three_lanterns` is a whole small game made so.

## What people do

Override `OnPersonEvent` to hear what people do while the world runs: a
person began its behaviour (`e.Began`, `e.From` is empty), or went from one
of its states to another.

```csharp
public override void OnPersonEvent(in PersonEvent e)
{
    if (e.To == "flee")
    {
        Engine.Execute("send_person", new { id = e.Person, to = "shelter" });
    }
}
```

`e.Person` is the id `get_people` gives; `e.Behaviour`, `e.From` and `e.To`
are names; `e.Seconds` is the simulation's time. Events come before the
frame's `OnUpdate`, in order, at most 256 a frame (the rest the frames
after; if more than 16384 are waiting, the oldest are dropped and the log
says so). The strings are shared between events, so reading them allocates
nothing. A command allocates (its arguments and its answer), which is fine
for the few events you act on: test first, as above, and do nothing for the
rest. The command `get_person_events` lists the same events.

The full sample is `scripts/samples/HelloGiant`. The build puts it in
`build/<preset>/managed/samples/HelloGiant/HelloGiant.dll`.

## Running scripts

- At start-up: `giant_editor --scripts path/to/MyScripts.dll`
- From the AI or a tool: the `load_scripts` command with `{"path": ...}`;
  `unload_scripts` stops them; `get_scripts` reports what runs. The first
  time a command names a file, the editor asks you in its window whether
  that file's scripts may run (a script is a program with your own rights
  on your machine: it can read and change your files and use the network).
  Nothing is loaded until you press "Load these scripts"; after that the
  same file loads again without asking, however often you rebuild it,
  until you close the editor (64 files at most; then the one allowed
  longest ago is asked about again). Only the window's buttons answer: no
  command can, so neither Claude in the Chat panel nor an MCP client nor a
  script can load a file at a place you did not allow. What you allow is
  the file at that place, not what it holds: whoever can write that file
  can change what runs the next time it is loaded, so allow files in
  folders that are yours. A file you gave with `--scripts` is yours
  already and is not asked about.
- Automated runs (tests, CI) start the editor with
  `--allow-scripts-by-command`: `load_scripts` then loads at once. An
  editor with no window (`--hidden`) and without that option refuses.
- In the editor: the Engine panel shows the loaded scripts with Reload and
  Unload buttons.

A mod can bring scripts too (`docs/mods.md`): they are written the same
way, run beside these while the mod's world is open, and only after the
person at the machine has allowed that mod's scripts in the editor's
window. `load_scripts` and
`unload_scripts` leave them alone; `get_scripts` lists them under `mods`.

Reloading: rebuild the assembly (`dotnet build`) and load the same file
again (`load_scripts`, or Reload in the Engine panel). The scripts keep
their state:

- Each script whose class is in the new build too gets the old one's
  instance fields (its bases' too, auto-properties included), matched by
  name, and `OnReload` instead of `OnStart`; the old one gets no `OnStop`.
- Fields of plain kinds are carried: numbers, text, `bool`, `decimal`,
  times, `Guid`, `System.Numerics` vectors and matrices, `WorldPosition`,
  enum fields (by name: a renamed or removed name leaves the field's
  default; enums inside collections start fresh), and arrays, `List`,
  `HashSet`, `Dictionary`, `Queue` and `Stack` of the others (sets and
  dictionaries only with the default comparer or `StringComparer`'s
  `Ordinal`, `OrdinalIgnoreCase`, `InvariantCulture` or
  `InvariantCultureIgnoreCase`). A
  field holding the script assembly's own classes, structs or
  delegates (or a collection of them) starts as the new build makes it:
  carrying it would keep the old build loaded. The log says which.
- A field whose type changed, or that is new, keeps the new build's
  value; a field gone is dropped. Static fields start fresh.
- `[FreshOnReload]` on a field (or auto-property) leaves it as the new
  build makes it; on a script class (and the classes made from it), that
  script restarts (`OnStop`, then `OnStart`).
- Classes the new build dropped get `OnStop`; new classes get `OnStart`.
- Awaits the old scripts had pending are dropped. So `OnReload` is where
  a script restarts what does not carry over: an `async` loop it began in
  `OnStart`, statics, fields of its own types. Do not spawn again what
  `OnStart` spawned: the ids of it were carried.
- A script that was stopped because it threw in `OnUpdate` or an event
  runs again (with `OnReload`): the rebuild is likely its fix. One whose
  `OnStart` threw starts over (`OnStart`, with the new build's fields).
- Only the file `load_scripts` loaded reloads this way; mods' scripts
  load with their world.
- If the new build cannot load, nothing changes: the old scripts run on,
  and the log says why.

`load_scripts` with `"fresh": true` (Restart in the Engine panel) instead
gives every old script `OnStop`, unloads, and starts the new ones fresh.
When the world they came with is closed, they get `OnStop` after another is open: every
command is refused then (`CommandFailedException`), so nothing is done to that one. There
is nothing to put back either: a closed world is as it was before play.
Another file than the loaded one always loads fresh, once it has loaded:
a file that cannot load (not an assembly, a name mistyped) leaves the
running scripts as they are. The file is read
into memory, so it can be rebuilt while it runs. If something still holds
on to the old scripts (a static field in another assembly, an event
handler, a running thread), the log warns that they could not be
unloaded; their memory stays in use until that reference goes.

A script that throws is logged with its stack trace and stopped; the other
scripts and the editor keep running. One whose constructor throws is
logged and left out; the others of its file run. An exception that
nothing catches off the main thread (on a thread a script started itself,
the thread pool, or in a finalizer) is logged too, and only that thread
ends; one in a task nobody awaits is logged when .NET finds it.

A script whose `OnStart`, `OnUpdate`, `OnReload` or `OnStop` holds a frame
for more than 50 ms is named in the log with the time it took (at most
once a second for a file's scripts): scripts run on the main thread, so
the frame waits for each. `await` long work, or spread it over frames.
(Code after an `await` and `OnPersonEvent` are not timed.)

What the host cannot stop, because .NET cannot: a script that recurses
without end (a stack overflow ends the process), one that never returns
from `OnUpdate` (the editor waits for it for good), and `Environment.Exit`.
Save before trying a script you do not trust to end.

## How it works

`engine/script` starts .NET inside the engine process through `hostfxr` (the
official hosting API; no SDK headers are needed to build the engine), loads
`Giant.Scripting.dll` from the `managed` folder next to the editor, and calls
its `[UnmanagedCallersOnly]` entry points. Each script assembly loads into
its own collectible `AssemblyLoadContext` that shares the engine's API
assembly: the one `load_scripts` loaded, and one for each mod's scripts
added beside it (`ScriptHost::add_scripts`), each with its own queue for
`await`, so one is unloaded without the others.

.NET can start only once per process. Under ThreadSanitizer the .NET tests
are skipped (it cannot follow .NET's threads); under AddressSanitizer they
run with `handle_segv=0`, because .NET turns null references into
exceptions through its own signal handler.
