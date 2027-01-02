using System;

namespace Giant;

/// <summary>
/// Base class for game scripts. The engine creates one instance of every
/// non-abstract subclass with a public parameterless constructor in a loaded
/// script assembly, calls <see cref="OnStart"/> once, <see cref="OnUpdate"/>
/// every frame, and <see cref="OnStop"/> before the scripts are unloaded or
/// reloaded.
/// </summary>
/// <remarks>
/// Scripts change the engine only through <see cref="Engine.Execute"/>, the
/// same commands the editor and the AI use. A script that throws is logged
/// and stopped; the others keep running.
/// </remarks>
public abstract class Script
{
    /// <summary>
    /// Called once, after every script in the assembly was created. The level may still be arriving
    /// (a world's things load round the camera): look its things up when the game begins
    /// (<see cref="OnEvent"/>, <c>game.started</c> and <c>game.loaded</c>), not here.
    /// </summary>
    public virtual void OnStart() { }

    /// <summary>Called every frame.</summary>
    /// <param name="deltaSeconds">Seconds since the previous frame.</param>
    public virtual void OnUpdate(float deltaSeconds) { }

    /// <summary>
    /// Called when something happened to a person's behaviour while the
    /// world ran: it began the behaviour, or went from one of its states to
    /// another. Called before the frame's <see cref="OnUpdate"/>, in the
    /// order things happened. The same is listed by the command
    /// <c>get_person_events</c>.
    /// </summary>
    /// <param name="e">What happened.</param>
    public virtual void OnPersonEvent(in PersonEvent e) { }

    /// <summary>
    /// Called when something happened in the game, before the frame's
    /// <see cref="OnUpdate"/>, in the order things happened. The engine tells
    /// <c>game.started</c> (a new game), <c>game.loaded</c> and
    /// <c>game.saved</c> (the slot), <c>game.stopped</c>,
    /// <c>zone.entered</c> and <c>zone.left</c> (the trigger zone's name),
    /// <c>use.used</c> (the use point's) and <c>ui.pressed</c>
    /// (<c>screen/button</c>). The command <c>emit_event</c>, run by a key, a
    /// zone, a use point, a cutscene or a script, tells any other.
    /// </summary>
    /// <param name="e">What happened.</param>
    public virtual void OnEvent(in GameEvent e) { }

    /// <summary>Called once before the scripts are unloaded.</summary>
    public virtual void OnStop() { }

    /// <summary>
    /// Called instead of <see cref="OnStart"/> when the script's assembly was
    /// rebuilt and reloaded keeping state (<c>load_scripts</c> again on the same
    /// file): this new instance already holds the old one's fields. The old
    /// one got no <see cref="OnStop"/>. Awaits the old one had pending were
    /// dropped, and static fields start fresh: restart here what does not
    /// carry over (an async loop begun in OnStart, statics, fields of the
    /// script's own types), but do not spawn again what OnStart spawned.
    /// </summary>
    public virtual void OnReload() { }
}

/// <summary>
/// On a field: a reload keeping state leaves it as the new build makes it
/// (its initialiser) instead of carrying the old value. On a script class:
/// the whole script restarts on a reload (old <c>OnStop</c>, new <c>OnStart</c>).
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property | AttributeTargets.Class, Inherited = true)]
public sealed class FreshOnReloadAttribute : Attribute
{
}

/// <summary>What happened in the game (see <see cref="Script.OnEvent"/>).</summary>
public readonly struct GameEvent
{
    private readonly string? _name;
    private readonly string? _value;

    internal GameEvent(string name, string value)
    {
        _name = name;
        _value = value;
    }

    /// <summary>What it is called: <c>zone.entered</c>, or what <c>emit_event</c> named.</summary>
    public string Name => _name ?? "";

    /// <summary>What it is about: a zone's name, a save's slot, or what <c>emit_event</c> said. May be empty.</summary>
    public string Value => _value ?? "";
}

/// <summary>What happened to a person's behaviour (see <see cref="Script.OnPersonEvent"/>).</summary>
public readonly struct PersonEvent
{
    // (Null in a default value: given out as empty.)
    private readonly string? _behaviour;
    private readonly string? _from;
    private readonly string? _to;

    internal PersonEvent(ulong person, string behaviour, string from, string to, double seconds)
    {
        Person = person;
        _behaviour = behaviour;
        _from = from;
        _to = to;
        Seconds = seconds;
    }

    /// <summary>The person's id (as <c>get_people</c> gives it).</summary>
    public ulong Person { get; }

    /// <summary>The name of its behaviour.</summary>
    public string Behaviour => _behaviour ?? "";

    /// <summary>The state it left; empty when it began the behaviour.</summary>
    public string From => _from ?? "";

    /// <summary>The state it is in since.</summary>
    public string To => _to ?? "";

    /// <summary>The simulation's seconds when it happened.</summary>
    public double Seconds { get; }

    /// <summary>True when the person began the behaviour (in its first state).</summary>
    public bool Began => string.IsNullOrEmpty(_from);
}
