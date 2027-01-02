using System;
using System.Collections.Generic;
using Giant;

namespace ThreeLanterns;

/// <summary>
/// Three Lanterns, a whole small game: take three lanterns unseen by two guards, and the gate opens.
/// The level is the world's (its zones, use points, guards, sounds and keys); this says what they mean.
/// What the game must remember is in its values (set_game_values), so saves and loads keep it by themselves.
/// </summary>
public sealed class Game : Script
{
    private const double Reach = 1.3, ChaseSpeed = 4.4, GateSeconds = 2;

    // Named once: what runs each frame then allocates nothing.
    private static readonly Command GetPlayer = new("get_player"), GetPeople = new("get_people");

    private readonly HashSet<ulong> _hunters = new();
    private ulong _gate;
    private bool _playing, _over;
    private int _taken;
    private double _open, _seconds, _sendIn;

    public override void OnStart()
    {
        Engine.Execute("set_sense_settings", new { see_distance = 14, see_angle = 100, calm_seconds = 6 }); // (sneaking is possible)
        object Line(string text, int y, int size) => new { type = "text", anchor = new[] { 0.5, 0.0 }, offset = new[] { 0, y }, text, font_size = size, outline = 2 };
        Screen("hud", 0, "playing", "#00000000", Line("Lanterns {lanterns:0} of 3", 24, 30), Line("{task}", 64, 24));
        object Words(string text, double y, int size) => new { type = "text", anchor = new[] { 0.5, y }, text, font_size = size };
        object Again() => new { type = "button", id = "again", anchor = new[] { 0.5, 0.65 }, size = new[] { 280, 60 }, text = "Play again", font_size = 28 };
        Screen("lose", 5, "menu.open.lose", "#000000c0", Words("Caught", 0.4, 72), Again());
        Screen("win", 5, "menu.open.win", "#000000c0", Words("You got out", 0.4, 72), Words("{seconds:0} seconds", 0.53, 30), Again());
    }

    private static void Screen(string name, int layer, string visible, string background, params object[] children) =>
        Engine.Execute("ui_load_screen", new { name, layer, screen = new { type = "panel", visible, background, children } });

    public override void OnEvent(in GameEvent e)
    {
        switch (e.Name)
        {
            case "game.started": Begin(); break;
            case "game.loaded": Begin(); break;
            case "game.stopped": _playing = false; Engine.Execute("ui_set_values", new { values = new { playing = false } }); break;
            case "use.used" when _playing && e.Value.StartsWith("lantern"): Take(e.Value); break;
            case "zone.entered" when _playing && e.Value == "goal" && _taken == 3: End("win", "tone"); break;
            case "ui.pressed" when e.Value is "win/again" or "lose/again": Engine.Execute("new_game"); break;
        }
    }

    // A new game has no values yet; a loaded one has those it was saved with.
    private void Begin()
    {
        _gate = Named("Gate"); // (here, not in OnStart: the level may still be arriving then)
        var kept = Engine.Execute("get_game_values")!["values"]!;
        _taken = (int?)kept["taken"] ?? 0;
        _open = (double?)kept["open"] ?? 0;
        _seconds = (double?)kept["seconds"] ?? 0;
        _hunters.Clear();
        _playing = true;
        _over = false;
        Show();
    }

    private static ulong Named(string name) => (ulong)Engine.Execute("list_entities", new { name })!["entities"]![0]!["id"]!;

    private void Remember() => Engine.Execute("set_game_values", new { values = new { taken = _taken, open = _open, seconds = _seconds } });

    private void Show() => Engine.Execute("ui_set_values", new { values = new {
        playing = true, lanterns = _taken, seconds = _seconds, task = _taken == 3 ? "The gate is open. Get out!" : "Find the lanterns. Don't be seen." } });

    private void Take(string name)
    {
        // (The use point and the lantern's model have one name, but for the capital: "lantern-1", "Lantern 1".)
        Engine.Execute("set_entity", new { id = Named("Lantern " + name[^1]), visible = false });
        _taken++;
        Remember();
        Show();
    }

    private void End(string screen, string sound)
    {
        _over = true;
        Show();
        Engine.Execute("play_sound", new { sound, at = Engine.Execute("get_player")!["eye"], loudness = 3 });
        Engine.Execute("open_menu", new { menu = "screen", screen, closable = false });
    }

    public override void OnPersonEvent(in PersonEvent e)
    {
        if (e.To == "chase")
        {
            _hunters.Add(e.Person);
            _sendIn = 0;
            Engine.Execute("play_sound", new { sound = "alarm", at = Engine.Execute("get_player")!["eye"], loudness = 2 });
        }
        else _hunters.Remove(e.Person);
    }

    public override void OnUpdate(float deltaSeconds)
    {
        if (!_playing || _over || deltaSeconds <= 0) return;
        _seconds += deltaSeconds;
        if (_taken == 3 && _open < 1)
        {
            _open = Math.Min(1, _open + deltaSeconds / GateSeconds);
            Engine.Execute("set_entity", new { id = _gate, position = new WorldPosition(0, 2.0 - 4.2 * _open, 20) });
            if (_open >= 1) Remember();
        }
        if (_hunters.Count == 0) return;
        WorldPosition me = Engine.Call(GetPlayer)["position"u8].Position();
        bool caught = false;
        foreach (JsonPart person in Engine.Call(GetPeople)["people"u8].Items)
        {
            WorldPosition at = person["at"u8].Position();
            double x = at.X - me.X, y = at.Y - me.Y, z = at.Z - me.Z;
            caught |= x * x + y * y + z * z < Reach * Reach && _hunters.Contains(person["id"u8].Id());
        }
        if (caught)
        {
            End("lose", "thud");
            return;
        }
        if ((_sendIn -= deltaSeconds) > 0) return;
        _sendIn = 0.5;
        foreach (ulong hunter in _hunters) Engine.Execute("send_person", new { id = hunter, to = me, speed = ChaseSpeed });
    }
}
