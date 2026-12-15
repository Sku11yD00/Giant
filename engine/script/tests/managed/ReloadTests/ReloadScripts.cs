using System.Collections.Generic;
using System.Numerics;
using Giant;

namespace ReloadTests;

#pragma warning disable CS0414 // (the first build only sets what the second reports)

#if SECOND
public enum Mood { Sleepy, Calm, Angry } // (reordered: carried by name)
#else
public enum Mood { Calm, Angry }
#endif

public sealed class Helper
{
    public int Value { get; set; } = 5;
}

public abstract class KeeperBase : Script
{
    private int _baseCount;

    protected int BaseCount { get => _baseCount; set => _baseCount = value; }
}

/// <summary>Keeps its state over a reload; the second build reports what it got.</summary>
public sealed class Keeper : KeeperBase
{
    private static int s_static;
    [FreshOnReload] public int Mode { get; set; }
    private int? _maybe = 4;
    private Mood? _maybeMood;
    private List<Mood> _moods = new();
    private List<object> _objects = new();
    private HashSet<string> _lambdaSet = new(EqualityComparer<string>.Create((a, b) => a == b, s => s!.Length));
    private HashSet<string> _ordinalSet = new(System.StringComparer.OrdinalIgnoreCase);
    private List<HashSet<string>> _nested = new();
    private int _frames;
    private string _name = "unset";
    private Mood _mood;
    private List<int> _seen = new();
    private Vector3 _at;
    private WorldPosition _far;
    private Dictionary<string, double> _scores = new();
    [FreshOnReload] private int _fresh = 1;
    private Helper? _helper;
    public int Lives { get; set; }
#if SECOND
    private int _changed = -1;    // (was a string: not carried)
    private int _added = 7;       // (new: its initialiser stands)
#else
    private string _changed = "text";
    private int _removed = 3;     // (gone in the second build)
#endif

    public override void OnStart()
    {
        _name = "first";
        _mood = Mood.Angry;
        _at = new Vector3(1, 2, 3);
        _far = new WorldPosition(123456789.25, 0, -4);
        _scores["gate"] = 2.5;
        _fresh = 99;
        _helper = new Helper();
        Lives = 3;
        BaseCount = 11;
        s_static = 9;
        Mode = 5;
        _maybe = 8;
        _maybeMood = Mood.Angry;
        _moods.Add(Mood.Angry);
        _objects.Add(new Helper());
        _lambdaSet.Add("x");
        _ordinalSet.Add("A");
        _nested.Add(new HashSet<string>(EqualityComparer<string>.Create((a, b) => a == b, s => s!.Length)) { "y" });
#if !SECOND
        _removed = 4;
        _changed = "changed";
#endif
        Engine.Execute("record", new { what = "keeper start" });
    }

    public override void OnUpdate(float deltaSeconds)
    {
        _frames++;
        _seen.Add(_frames);
#if SECOND
        Engine.Execute("record", new { what = "second update", frame = _frames });
#else
        Engine.Execute("record", new { what = "first update", frame = _frames });
#endif
    }

    public override void OnStop() => Engine.Execute("record", new { what = "keeper stop" });

#if SECOND
    public override void OnReload() =>
        Engine.Execute("record", new
        {
            what = "keeper reload",
            frames = _frames,
            name = _name,
            mood = _mood.ToString(),
            seen = _seen.Count,
            at = _at.Z,
            far = _far.X,
            gate = _scores.GetValueOrDefault("gate"),
            fresh = _fresh,
            helper = _helper == null,
            lives = Lives,
            changed = _changed,
            added = _added,
            based = BaseCount,
            statics = s_static,
            mode = Mode,
            maybe = _maybe,
            maybeMood = _maybeMood?.ToString(),
            moods = _moods.Count,
            objects = _objects.Count,
            lambdaSet = _lambdaSet.Count,
            ordinal = _ordinalSet.Contains("a"),
            nested = _nested.Count,
        });
#endif
}

#if SECOND
public sealed class OnlySecond : Script
{
    public override void OnStart() => Engine.Execute("record", new { what = "second only start" });
}
#else
public sealed class OnlyFirst : Script
{
    public override void OnStop() => Engine.Execute("record", new { what = "first only stop" });
}
#endif

/// <summary>Restarts on every reload.</summary>
[FreshOnReload]
public sealed class Restarter : Script
{
    public override void OnStart() => Engine.Execute("record", new { what = "restarter start" });
    public override void OnStop() => Engine.Execute("record", new { what = "restarter stop" });
    public override void OnReload() => Engine.Execute("record", new { what = "restarter reload" });
}

/// <summary>Its OnStart throws in the first build: a reload starts it again (OnStart), not OnReload.</summary>
public sealed class StartFails : Script
{
    private int _set = -1;

    public override void OnStart()
    {
#if SECOND
        Engine.Execute("record", new { what = "start fails start", set = _set });
#else
        _set = 1;
        throw new System.InvalidOperationException("start fails on purpose");
#endif
    }

    public override void OnReload() => Engine.Execute("record", new { what = "start fails reload" });
}
