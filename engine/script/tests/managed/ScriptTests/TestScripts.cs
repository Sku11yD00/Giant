using System;
using System.Text.Json.Nodes;
using Giant;

namespace ScriptTests;

/// <summary>Talks to the engine through commands; the C++ test checks the calls.</summary>
public sealed class Talker : Script
{
    private int _frames;

    public override void OnStart()
    {
        JsonNode? reply = Engine.Execute("echo", new { value = 41 });
        int value = reply?["value"]?.GetValue<int>() ?? -1;
        Engine.Execute("record", new { what = "start", echoed = value + 1 });
        try
        {
            Engine.Execute("always_fails");
            Engine.Execute("record", new { what = "no exception" });
        }
        catch (CommandFailedException e)
        {
            Engine.Execute("record", new { what = "failed", error = e.Error });
        }
        FastCaller.Run();
        Engine.Log("talker started");
    }

    public override void OnUpdate(float deltaSeconds)
    {
        _frames++;
        Engine.Execute("record", new { what = "update", frame = _frames, dt = deltaSeconds });
        if (_frames <= 2)
        {
            System.Threading.Thread.Sleep(60); // (holds two frames running: named in the log once)
        }
    }

    public override void OnStop() => Engine.Execute("record", new { what = "stop" });
}

/// <summary>Throws on its second update; must be stopped without hurting Talker.</summary>
public sealed class Crasher : Script
{
    private int _frames;

    public override void OnUpdate(float deltaSeconds)
    {
        if (++_frames == 2)
        {
            throw new InvalidOperationException("crasher crashed on purpose");
        }
    }
}

/// <summary>Abstract scripts are not created.</summary>
public abstract class NotAScript : Script
{
}

/// <summary>Asks the engine to reload scripts from inside a script; must be refused, not crash.</summary>
public sealed class Reentrant : Script
{
    private bool _done;

    public override void OnUpdate(float deltaSeconds)
    {
        if (!_done)
        {
            _done = true;
            Engine.Execute("reenter");
        }
    }
}

/// <summary>Calls the engine from another thread; must get an exception, reported on the main thread.</summary>
public sealed class ThreadProbe : Script
{
    private string? _result;

    public override void OnStart()
    {
        var thread = new System.Threading.Thread(() =>
        {
            try
            {
                Engine.Execute("record", new { what = "from another thread" });
                _result = "allowed";
            }
            catch (InvalidOperationException)
            {
                _result = "refused";
            }
        });
        thread.Start();
        thread.Join();
        Engine.Execute("record", new { what = "thread", result = _result });
        // One that throws with nothing to catch it: logged, and the editor lives.
        var doomed = new System.Threading.Thread(() => throw new InvalidOperationException("thread threw on purpose"));
        doomed.Start();
        doomed.Join();
    }
}

public enum Weather
{
    Clear,
    Storm,
}

public sealed record Gust(float Strength, Weather Kind);

/// <summary>Sends many kinds of argument values; the C++ test checks the JSON.</summary>
public sealed class Shapes : Script
{
    public override void OnStart()
    {
        Engine.Execute("record", new
        {
            what = "shapes",
            f = 0.25f,
            big = long.MaxValue,
            weather = Weather.Storm,
            gust = new Gust(2.5f, Weather.Clear),
            list = new System.Collections.Generic.List<int> { 1, 2 },
            map = new System.Collections.Generic.Dictionary<string, object?> { ["k"] = null },
            when = new DateTime(2026, 11, 5, 1, 2, 3, DateTimeKind.Utc),
            span = TimeSpan.FromSeconds(1.5),
            id = Guid.Empty,
            v = new System.Numerics.Vector3(1, 2, 3),
            pair = new System.Collections.Generic.KeyValuePair<string, int>("a", 1),
        });
        try
        {
            Engine.Execute("record", new { bad = typeof(string) });
        }
        catch (ArgumentException)
        {
            Engine.Execute("record", new { what = "opaque refused" });
        }
    }
}

/// <summary>Code after an await runs on the main thread, so it may call the engine.</summary>
public sealed class Awaiter : Script
{
    private bool _started;

    public override async void OnUpdate(float deltaSeconds)
    {
        if (_started)
        {
            return;
        }
        _started = true;
        await System.Threading.Tasks.Task.Yield();
        Engine.Execute("record", new { what = "after yield" });
        int answer = await System.Threading.Tasks.Task.Run(() => 6 * 7);
        Engine.Execute("record", new { what = "after task", answer });
        throw new InvalidOperationException("async throw on purpose");
    }
}

/// <summary>Records what it is told happened to people.</summary>
public sealed class Listener : Script
{
    private string? _lastTo;

    public override void OnEvent(in GameEvent e)
    {
        if (e.Name == "throw") throw new InvalidOperationException("the listener broke on purpose");
        Engine.Execute("record", new { what = "event", name = e.Name, value = e.Value, at = new WorldPosition(1.5, 2, 1e6) });
    }

    public override void OnPersonEvent(in PersonEvent e)
    {
        // (A name told twice is the same string: nothing was made for it again.)
        bool again = ReferenceEquals(_lastTo, e.To);
        _lastTo = e.To;
        Engine.Execute("record", new
        {
            what = "person", person = e.Person, behaviour = e.Behaviour, from = e.From, to = e.To,
            began = e.Began, seconds = e.Seconds, again,
        });
        if (e.To == "reload")
        {
            Engine.Execute("reenter");
        }
    }
}

/// <summary>Counts what it is told, and throws when told to.</summary>
public sealed class Fragile : Script
{
    public override void OnPersonEvent(in PersonEvent e)
    {
        if (e.To == "throw")
        {
            throw new InvalidOperationException("fragile broke on purpose");
        }
        Engine.Execute("record", new { what = "fragile", person = e.Person, length = e.Behaviour.Length });
    }
}

/// <summary>Calls through the garbage-free path; the C++ test checks it allocated nothing.</summary>
public static class FastCaller
{
    private static readonly Command Echo = new("echo");
    private static readonly Command Fails = new("always_fails");

    private static double Once(int i, out System.Numerics.Vector3 position, out bool flag, out bool named)
    {
        using CommandArgs a = Engine.Args();
        a.Number("id"u8, (long)i);
        a.Vector("position"u8, new System.Numerics.Vector3(1.5f, -2f, i));
        a.Text("name"u8, "gate");
        a.Bool("open"u8, true);
        a.Position("far"u8, new WorldPosition(123456789.125, 0, -1));
        a.BeginList("list"u8);
        a.Item(0.25);
        a.Item(7L);
        a.EndList();
        CommandReply reply = Engine.Call(Echo, a);
        position = reply["position"u8].Vector();
        flag = reply["open"u8].Bool();
        named = reply["far"u8].Position() == new WorldPosition(123456789.125, 0, -1) && reply["name"u8].TextIs("gate"u8) && reply["list"u8].Count == 2 && reply["list"u8][1].Whole() == 7;
        return reply["id"u8].Number(-1.0);
    }

    public static void Run()
    {
        for (int i = 0; i < 50; ++i) // (warm: the first calls compile and size the buffers)
        {
            Once(i, out _, out _, out _);
        }
        long before = GC.GetAllocatedBytesForCurrentThread();
        double sum = 0.0;
        bool all = true;
        for (int i = 0; i < 1000; ++i)
        {
            sum += Once(i, out System.Numerics.Vector3 p, out bool flag, out bool named);
            all &= p.X == 1.5f && p.Y == -2f && p.Z == i && flag && named;
        }
        long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
        string failed = "no exception";
        try
        {
            Engine.Call(Fails);
        }
        catch (CommandFailedException e)
        {
            failed = e.Error;
        }
        string stale = "read";
        {
            CommandReply old = Engine.Call(Echo);
            Engine.Call(Echo);
            try
            {
                _ = old["x"u8].Exists;
            }
            catch (InvalidOperationException)
            {
                stale = "refused";
            }
        }
        string twice = "allowed";
        using (CommandArgs first = Engine.Args())
        {
            using CommandArgs second = Engine.Args(); // (opening new ones ends the old)
            try
            {
                first.Number("x"u8, 1L);
            }
            catch (InvalidOperationException)
            {
                twice = "refused";
            }
        }
        // A part kept past the next call (whose answer is bigger) is refused, not read from freed memory.
        string part = "read";
        {
            using CommandArgs small = Engine.Args();
            small.Number("v"u8, 1L);
            JsonPart v = Engine.Call(Echo, small)["v"u8];
            using CommandArgs big = Engine.Args();
            big.Text("pad"u8, new string('x', 10000));
            Engine.Call(Echo, big);
            try
            {
                _ = v.Number();
            }
            catch (InvalidOperationException)
            {
                part = "refused";
            }
        }
        // Arguments sent twice are refused; a list walks in one pass.
        string again = "sent";
        double walked = 0.0;
        {
            using CommandArgs list = Engine.Args();
            list.BeginList("l"u8);
            list.Item(1.0);
            list.Item(2.0);
            list.Item(4.0);
            list.EndList();
            foreach (JsonPart item in Engine.Call(Echo, list)["l"u8].Items)
            {
                walked += item.Number();
            }
            try
            {
                Engine.Call(Echo, list);
            }
            catch (InvalidOperationException)
            {
                again = "refused";
            }
        }
        Engine.Execute("record", new { what = "fast", allocated, sum, all, failed, stale, twice, part, again, walked });
    }
}

/// <summary>Not a script: a generic class with its parameter open cannot be made.</summary>
public class NeverMade<T> : Script
{
    public override void OnStart() => Engine.Execute("record", new { what = "generic started" });
}

/// <summary>Never made: its constructor throws. The others of the file run all the same.</summary>
public sealed class Stillborn : Script
{
    public Stillborn()
    {
        throw new InvalidOperationException("stillborn broke on purpose");
    }

    public override void OnStart() => Engine.Execute("record", new { what = "stillborn started" });
}
