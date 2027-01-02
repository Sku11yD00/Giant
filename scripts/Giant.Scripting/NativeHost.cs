using System;
using System.Collections.Generic;
using System.IO;
using System.Diagnostics;
using System.Reflection;
using System.Runtime;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;
using System.Threading;

namespace Giant;

/// <summary>Functions the native engine hands to the managed side.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeApi
{
    // Runs a command. Writes a malloc'd UTF-8 string (result JSON or error)
    // to *reply; returns 0 on success, 1 on failure.
    public delegate* unmanaged<byte*, byte*, byte**, int> Execute;

    // Writes a log line: level 0 trace, 1 info, 2 warning, 3 error.
    public delegate* unmanaged<int, byte*, void> Log;

    // Frees a string from Execute.
    public delegate* unmanaged<byte*, void> FreeString;

    // The garbage-free path: name and arguments as UTF-8 with lengths; the
    // reply stays in the host's buffer until the next call.
    public delegate* unmanaged<byte*, int, byte*, int, byte**, int*, int> ExecuteUtf8;
}

/// <summary>An event as the native side hands it over (NativePersonEvent in script_host.cpp).</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativePersonEvent
{
    public ulong Person;
    public byte* Behaviour; // UTF-8, not zero-terminated
    public byte* From;
    public byte* To;
    public int BehaviourLength;
    public int FromLength;
    public int ToLength;
    public double Seconds;
}

/// <summary>What happened in the game, as the native side hands it over (NativeGameEvent in script_host.cpp).</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeGameEvent
{
    public byte* Name; // UTF-8, not zero-terminated
    public byte* Value;
    public int NameLength;
    public int ValueLength;
}

// What MemoryReport fills (NativeManagedMemory in script_host.cpp).
[StructLayout(LayoutKind.Sequential)]
internal struct NativeManagedMemory
{
    public long HeapBytes;      // objects alive as of the last collection, plus those made since
    public long CommittedBytes; // memory the collector holds from the OS, as of its last collection (0 before the first)
    public long AllocatedBytes; // allocated since .NET started (a rising count: take differences)
    public int Gen0;            // collections since start
    public int Gen1;
    public int Gen2;
    public int Sets;            // script assemblies loaded (the loaded one and those added)
    public int Lingering;       // unloaded ones not gone yet: something still holds them (normal unloads collect first)
    public int Scripts;         // scripts running
}

/// <summary>
/// The entry points the native script host calls (engine use only; scripts
/// never call these). Everything runs on the engine's main thread, and
/// no exception may leave an entry point (that would end the process).
/// </summary>
public static unsafe class NativeHost
{
    private static NativeApi s_api;
    // The assembly loaded by LoadScripts (one: loading another replaces it).
    private static ScriptSet? s_scripts;
    // Those added beside it by AddScripts (mods' scripts), in the order added.
    private static readonly List<ScriptSet> s_added = new();
    private static int s_mainThread;
    // True while script code runs; scripts cannot load or unload scripts.
    private static bool s_busy;

    /// <summary>Receives the engine's functions; 0 on success.</summary>
    [UnmanagedCallersOnly]
    public static int Initialize(void* api, int size)
    {
        if (size != sizeof(NativeApi))
        {
            return 1; // engine and API built from different sources
        }
        s_api = *(NativeApi*)api;
        s_mainThread = Environment.CurrentManagedThreadId;
        // An exception nothing caught on a thread a script started (or on the thread pool, or in a
        // finalizer) would end the whole editor, unsaved work and all: it is logged and that thread
        // ends. One in a task nobody awaited never ended the process, but was never told either.
        try
        {
            System.Runtime.ExceptionServices.ExceptionHandling.SetUnhandledExceptionHandler(static e =>
            {
                Log(3, "an exception nothing caught, off the main thread (a thread a script started, the thread pool or a finalizer; that thread ended): " + e);
                return true;
            });
        }
        catch (InvalidOperationException)
        {
            // (Set already, by whatever else runs .NET in this process: its handler stands.)
        }
        System.Threading.Tasks.TaskScheduler.UnobservedTaskException += static (_, e) =>
        {
            Log(3, "a task nobody awaited threw: " + e.Exception);
            e.SetObserved();
        };
        // Fewer garbage collector pauses: full collections run in the
        // background instead of blocking (unless memory runs short). Young
        // collections still pause, which is why scripts must not allocate
        // every frame.
        GCSettings.LatencyMode = GCLatencyMode.SustainedLowLatency;
        return 0;
    }

    /// <summary>Loads a script assembly; 0 on success, otherwise logged (2: the scripts loaded before run on; 1: none is loaded).</summary>
    [UnmanagedCallersOnly]
    public static int LoadScripts(byte* pathUtf8)
    {
        if (s_busy)
        {
            Log(3, "scripts cannot load scripts while they run");
            return 1;
        }
        return LoadInPlaceOfCurrent(Marshal.PtrToStringUTF8((IntPtr)pathUtf8) ?? "");
    }

    // The file's scripts in place of those loaded (stopped and unloaded once the new file has loaded:
    // a file that cannot load, noise or a mistyped name, leaves them running). 0: loaded and started;
    // 2: it could not load and the scripts loaded before run on; 1: it could not, and none is loaded.
    private static int LoadInPlaceOfCurrent(string path)
    {
        // (Read and its classes found, which is what noise or a wrong file fails; its scripts are made
        // only once the others have stopped: OnStop, then the new ones' constructors, then OnStart.)
        ScriptSet fresh;
        try
        {
            fresh = ScriptSet.Load(path, make: false);
        }
        catch (Exception e)
        {
            bool kept = s_scripts != null;
            Log(3, "could not load scripts: " + e + (kept ? "\n(the scripts loaded before run on)" : ""));
            return kept ? 2 : 1;
        }
        try
        {
            UnloadCurrent();
            fresh.Make();
            s_scripts = fresh;
            RunScripts(fresh, static (scripts, _) => scripts.Start(), 0f);
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "could not load scripts: " + e);
            if (!ReferenceEquals(s_scripts, fresh))
            {
                Drop(fresh); // (never took the others' place)
            }
            TryUnloadCurrent();
            return 1;
        }
    }

    /// <summary>
    /// Loads the assembly again keeping its scripts' state (see ScriptHost::reload_scripts);
    /// another file than the loaded one loads as LoadScripts. 0 on success, otherwise logged:
    /// 2 when the running scripts run on as they were (a build that cannot load), 1 when none is loaded.
    /// </summary>
    [UnmanagedCallersOnly]
    public static int ReloadScripts(byte* pathUtf8)
    {
        if (s_busy)
        {
            Log(3, "scripts cannot load scripts while they run");
            return 1;
        }
        string path = Marshal.PtrToStringUTF8((IntPtr)pathUtf8) ?? "";
        ScriptSet? fresh = null;
        try
        {
            string full = Path.GetFullPath(path);
            if (s_scripts == null || !ScriptSet.SamePath(s_scripts.FullPath, full))
            {
                return LoadInPlaceOfCurrent(path);
            }
            // The new build first: if it cannot load, the running scripts run on.
            fresh = ScriptSet.Load(full);
        }
        catch (Exception e)
        {
            Log(3, "could not load scripts: " + e);
            return s_scripts != null ? 2 : 1; // (the running ones run on)
        }
        CarriedState carried;
        try
        {
            carried = CarriedState.Capture(s_scripts, fresh);
        }
        catch (Exception e)
        {
            Log(3, "could not reload scripts (the running ones run on): " + e);
            Drop(fresh);
            return 2;
        }
        try
        {
            ReplaceKeepingState(fresh, carried);
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "could not reload scripts: " + e);
            TryUnloadCurrent();
            return 1;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)] // no references to the old scripts left in the caller's frame
    private static void ReplaceKeepingState(ScriptSet fresh, CarriedState carried)
    {
        ScriptSet old = s_scripts!;
        s_scripts = null; // (nothing reaches a half-replaced set)
        // Classes the new build no longer has stop as on unload; the others just go (their state moves on).
        WeakReference context;
        try
        {
            RunScripts(old, (stopping, _) =>
            {
                stopping.StopScripts(script => !carried.Kept(script));
                stopping.Context.Drain();
            }, 0f);
        }
        finally
        {
            old.Context.Close(); // (awaits still pending in the old scripts are dropped)
            context = old.Unload();
        }
        old = null!;
        try
        {
            carried.Restore(fresh);
        }
        catch
        {
            Drop(fresh); // (never started: it goes without OnStop)
            LetGo(context, null);
            throw;
        }
        s_scripts = fresh;
        RunScripts(fresh, (starting, _) => starting.StartAfterReload(carried), 0f);
        Log(1, carried.Summary);
        LetGo(context, null);
    }

    // A set loaded but never started: unloaded without any of its code running.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void Drop(ScriptSet set)
    {
        set.Context.Close();
        WeakReference context = set.Unload();
        set = null!;
        LetGo(context, null);
    }

    /// <summary>
    /// Loads a script assembly beside those loaded (a mod's scripts) and starts
    /// its scripts; 0 on success, otherwise logged (the others run on).
    /// </summary>
    [UnmanagedCallersOnly]
    public static int AddScripts(byte* pathUtf8)
    {
        if (s_busy)
        {
            Log(3, "scripts cannot load scripts while they run");
            return 1;
        }
        if (s_added.Count >= MostAdded)
        {
            Log(3, $"at most {MostAdded} script assemblies can be added");
            return 1;
        }
        ScriptSet? added = null;
        try
        {
            string path = Marshal.PtrToStringUTF8((IntPtr)pathUtf8) ?? "";
            added = ScriptSet.Load(path);
            s_added.Add(added);
            RunScripts(added, static (scripts, _) => scripts.Start(), 0f);
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "could not load scripts: " + e);
            // (One that did not start is not left running, listed where the engine thinks there is none.)
            if (added != null && s_added.Remove(added))
            {
                try
                {
                    StopAndRelease(added);
                }
                catch (Exception stopping)
                {
                    Log(3, "could not unload scripts: " + stopping);
                }
            }
            return 1;
        }
    }

    private const int MostAdded = 256; // (as many as a world has mods)

    /// <summary>Stops and unloads the assemblies AddScripts added (not the one LoadScripts loaded).</summary>
    [UnmanagedCallersOnly]
    public static int UnloadAddedScripts()
    {
        if (s_busy)
        {
            Log(3, "scripts cannot unload scripts while they run");
            return 1;
        }
        try
        {
            UnloadAdded();
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "could not unload scripts: " + e);
            s_added.Clear();
            return 1;
        }
    }

    /// <summary>Calls OnUpdate on every running script.</summary>
    [UnmanagedCallersOnly]
    public static int Update(float deltaSeconds)
    {
        if (s_busy || (s_scripts == null && s_added.Count == 0))
        {
            return 0;
        }
        try
        {
            if (s_scripts != null)
            {
                RunScripts(s_scripts, s_update, deltaSeconds);
            }
            for (int i = 0; i < s_added.Count; i++)
            {
                RunScripts(s_added[i], s_update, deltaSeconds);
            }
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "script update failed: " + e);
            return 1;
        }
    }

    // The events being told (PersonEvents), for the static lambda that tells them.
    private static NativePersonEvent* s_events;
    private static int s_eventCount;
    private static readonly NameCache s_names = new();

    // (Made once: nothing allocates per frame.)
    private static readonly Action<ScriptSet, float> s_update = static (scripts, delta) =>
    {
        scripts.Context.Drain(); // continuations of earlier awaits first
        scripts.Update(delta);
    };

    private static readonly Action<ScriptSet, float> s_tellEvents = static (scripts, _) =>
    {
        for (int i = 0; i < s_eventCount; i++)
        {
            ref readonly NativePersonEvent e = ref s_events[i];
            // Names seen before are the same strings again: nothing allocates for them.
            var told = new PersonEvent(
                e.Person,
                s_names.Get(e.Behaviour, e.BehaviourLength),
                s_names.Get(e.From, e.FromLength),
                s_names.Get(e.To, e.ToLength),
                e.Seconds);
            scripts.PersonEvent(in told);
        }
    };

    private static NativeGameEvent* s_happened;
    private static int s_happenedCount;

    private static readonly Action<ScriptSet, float> s_tellHappened = static (scripts, _) =>
    {
        for (int i = 0; i < s_happenedCount; i++)
        {
            ref readonly NativeGameEvent e = ref s_happened[i];
            var told = new GameEvent(s_names.Get(e.Name, e.NameLength), s_names.Get(e.Value, e.ValueLength));
            scripts.GameEvent(in told);
        }
    };

    /// <summary>Calls OnEvent on every running script, for each event in order.</summary>
    [UnmanagedCallersOnly]
    public static int GameEvents(void* events, int count, int size)
    {
        if (size != sizeof(NativeGameEvent))
        {
            return 1; // engine and API built from different sources
        }
        if (s_busy || (s_scripts == null && s_added.Count == 0) || count <= 0)
        {
            return 0;
        }
        try
        {
            s_happened = (NativeGameEvent*)events;
            s_happenedCount = count;
            if (s_scripts != null)
            {
                RunScripts(s_scripts, s_tellHappened, 0f);
            }
            for (int i = 0; i < s_added.Count; i++)
            {
                RunScripts(s_added[i], s_tellHappened, 0f);
            }
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "telling scripts of a game's event failed: " + e);
            return 1;
        }
        finally
        {
            s_happened = null;
            s_happenedCount = 0;
        }
    }

    /// <summary>Calls OnPersonEvent on every running script, for each event in order.</summary>
    [UnmanagedCallersOnly]
    public static int PersonEvents(void* events, int count, int size)
    {
        if (size != sizeof(NativePersonEvent))
        {
            return 1; // engine and API built from different sources
        }
        if (s_busy || (s_scripts == null && s_added.Count == 0) || count <= 0)
        {
            return 0;
        }
        try
        {
            s_events = (NativePersonEvent*)events;
            s_eventCount = count;
            // (Each assembly hears all of them in order, one assembly after another.)
            if (s_scripts != null)
            {
                RunScripts(s_scripts, s_tellEvents, 0f);
            }
            for (int i = 0; i < s_added.Count; i++)
            {
                RunScripts(s_added[i], s_tellEvents, 0f);
            }
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "telling scripts of a person's event failed: " + e);
            return 1;
        }
        finally
        {
            s_events = null;
            s_eventCount = 0;
        }
    }

    /// <summary>Stops and unloads the loaded scripts.</summary>
    [UnmanagedCallersOnly]
    public static int UnloadScripts()
    {
        if (s_busy)
        {
            Log(3, "scripts cannot unload scripts while they run");
            return 1;
        }
        return TryUnloadCurrent() ? 0 : 1;
    }

    /// <summary>Scripts currently running (not stopped by an error).</summary>
    [UnmanagedCallersOnly]
    public static int RunningScriptCount()
    {
        int running = s_scripts?.RunningCount ?? 0;
        for (int i = 0; i < s_added.Count; i++)
        {
            running += s_added[i].RunningCount;
        }
        return running;
    }

    // Every script set's context once unloaded (ScriptSet.Unload, on every
    // path: also those that fail), pruned as they go. One still alive is
    // held by something (or, after a failed load, not yet collected): its
    // memory stays. Weak: the list keeps nothing alive.
    private static readonly List<WeakReference> s_lingering = new();

    internal static void Unloaded(WeakReference context)
    {
        if (s_lingering.Count >= 64)
        {
            s_lingering.RemoveAll(weak => !weak.IsAlive); // (those gone: the list stays small over many reloads)
        }
        s_lingering.Add(context);
    }

    /// <summary>The scripts' memory, for take_snapshot (no collection is forced).</summary>
    [UnmanagedCallersOnly]
    public static int MemoryReport(void* report, int size)
    {
        if (size != sizeof(NativeManagedMemory))
        {
            return 1; // engine and API built from different sources
        }
        try
        {
            s_lingering.RemoveAll(weak => !weak.IsAlive);
            GCMemoryInfo info = GC.GetGCMemoryInfo();
            int sets = (s_scripts != null ? 1 : 0) + s_added.Count;
            int scripts = s_scripts?.RunningCount ?? 0;
            for (int i = 0; i < s_added.Count; i++)
            {
                scripts += s_added[i].RunningCount;
            }
            *(NativeManagedMemory*)report = new NativeManagedMemory
            {
                HeapBytes = GC.GetTotalMemory(false),
                CommittedBytes = info.TotalCommittedBytes,
                AllocatedBytes = GC.GetTotalAllocatedBytes(false),
                Gen0 = GC.CollectionCount(0),
                Gen1 = GC.CollectionCount(1),
                Gen2 = GC.CollectionCount(2),
                Sets = sets,
                Lingering = s_lingering.Count,
                Scripts = scripts,
            };
            return 0;
        }
        catch (Exception e)
        {
            Log(3, "memory report failed: " + e.Message);
            return 1;
        }
    }

    internal static (bool Ok, string Reply) Execute(string command, string argsJson)
    {
        if (s_api.Execute == null)
        {
            return (false, "the script host is not initialised");
        }
        if (Environment.CurrentManagedThreadId != s_mainThread)
        {
            // Engine state belongs to the main thread; an awaited task or a
            // worker thread must hand its result back to OnUpdate instead.
            throw new InvalidOperationException(
                "Engine.Execute must be called from the engine's main thread (OnStart, OnUpdate or OnStop)");
        }
        byte* reply = null;
        int status;
        fixed (byte* name = Utf8(command))
        fixed (byte* args = Utf8(argsJson))
        {
            status = s_api.Execute(name, args, &reply);
        }
        string text = reply != null ? Marshal.PtrToStringUTF8((IntPtr)reply) ?? "" : "";
        if (reply != null)
        {
            s_api.FreeString(reply);
        }
        return (status == 0, text);
    }

    // Engine state (and Engine.Args' one buffer) belongs to the main thread.
    internal static void CheckMainThread(string what)
    {
        if (Environment.CurrentManagedThreadId != s_mainThread)
        {
            throw new InvalidOperationException(
                what + " must be called from the engine's main thread (OnStart, OnUpdate or OnStop); hand results back with await");
        }
    }

    // Engine.Call's way in: nothing is allocated; `reply` is the host's buffer, good until the next call.
    internal static bool ExecuteUtf8(ReadOnlySpan<byte> command, ReadOnlySpan<byte> argsJson, out ReadOnlySpan<byte> reply)
    {
        if (s_api.ExecuteUtf8 == null)
        {
            reply = "the script host is not initialised"u8;
            return false;
        }
        CheckMainThread("Engine.Call");
        byte* text = null;
        int length = 0;
        int status;
        fixed (byte* name = command)
        fixed (byte* args = argsJson)
        {
            status = s_api.ExecuteUtf8(name, command.Length, args, argsJson.Length, &text, &length);
        }
        reply = text != null && length > 0 ? new ReadOnlySpan<byte>(text, length) : ReadOnlySpan<byte>.Empty;
        return status == 0;
    }

    internal static void Log(int level, string text)
    {
        if (s_api.Log == null)
        {
            Console.Error.WriteLine(text);
            return;
        }
        fixed (byte* bytes = Utf8(text))
        {
            s_api.Log(level, bytes);
        }
    }

    // Runs code of one assembly's scripts: awaits in it come back through that assembly's own context.
    private static void RunScripts(ScriptSet scripts, Action<ScriptSet, float> action, float value)
    {
        SynchronizationContext? previous = SynchronizationContext.Current;
        SynchronizationContext.SetSynchronizationContext(scripts.Context);
        s_busy = true;
        try
        {
            action(scripts, value);
        }
        finally
        {
            s_busy = false;
            SynchronizationContext.SetSynchronizationContext(previous);
        }
    }

    private static bool TryUnloadCurrent()
    {
        try
        {
            UnloadCurrent();
            return true;
        }
        catch (Exception e)
        {
            Log(3, "could not unload scripts: " + e);
            s_scripts = null;
            return false;
        }
    }

    private static void UnloadCurrent()
    {
        ScriptSet? scripts = s_scripts;
        s_scripts = null; // first, so nothing reaches a half-stopped set
        if (scripts == null)
        {
            return;
        }
        WeakReference context = StopAndRelease(scripts);
        scripts = null;
        LetGo(context, null);
    }

    private static void UnloadAdded()
    {
        if (s_added.Count == 0)
        {
            return;
        }
        var contexts = new List<WeakReference>();
        StopAndReleaseAdded(contexts);
        LetGo(null, contexts);
    }

    [MethodImpl(MethodImplOptions.NoInlining)] // no references left in the caller's frame
    private static void StopAndReleaseAdded(List<WeakReference> contexts)
    {
        // (Taken out of the list first, so nothing reaches a half-stopped set; last added, first stopped.)
        ScriptSet[] added = s_added.ToArray();
        s_added.Clear();
        for (int i = added.Length - 1; i >= 0; i--)
        {
            try
            {
                contexts.Add(StopAndRelease(added[i]));
            }
            catch (Exception e)
            {
                Log(3, "could not unload scripts: " + e);
            }
            added[i] = null!;
        }
    }

    // Lets the collectible contexts go, so a rebuilt assembly can load.
    internal static void LetGo(WeakReference? one, List<WeakReference>? several)
    {
        static bool Alive(WeakReference? one, List<WeakReference>? several)
        {
            if (one != null && one.IsAlive)
            {
                return true;
            }
            for (int i = 0; several != null && i < several.Count; i++)
            {
                if (several[i].IsAlive)
                {
                    return true;
                }
            }
            return false;
        }
        for (int i = 0; i < 10 && Alive(one, several); i++)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
        }
        if (Alive(one, several))
        {
            // Something (a static, an event handler, a thread) still holds
            // the old scripts; their memory stays until that lets go.
            Log(2, "the previous scripts are still referenced and could not be unloaded");
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)] // no references left in the caller's frame
    private static WeakReference StopAndRelease(ScriptSet scripts)
    {
        WeakReference context = null!;
        try
        {
            RunScripts(scripts, static (stopping, _) =>
            {
                stopping.StopScripts();
                stopping.Context.Drain(); // e.g. an async void OnStop's exception, so it is logged
            }, 0f);
        }
        finally
        {
            // Awaits still pending belong to the old scripts; drop them so
            // they neither run later nor keep the old scripts alive.
            scripts.Context.Close();
            context = scripts.Unload();
        }
        return context;
    }

    private static byte[] Utf8(string text)
    {
        int length = Encoding.UTF8.GetByteCount(text);
        byte[] bytes = new byte[length + 1]; // zero-terminated
        Encoding.UTF8.GetBytes(text, 0, text.Length, bytes, 0);
        return bytes;
    }
}

/// <summary>
/// One loaded script assembly, in its own collectible load context so it can
/// be unloaded and reloaded while the engine runs.
/// </summary>
internal sealed class ScriptSet
{
    private readonly List<Script> _scripts = new();
    private readonly HashSet<Script> _stopped = new();
    private readonly HashSet<Script> _startFailed = new();
    private readonly List<Type> _classes = new(); // (found by LoadInto, until Make)
    private ScriptLoadContext? _context;

    // Where `await` in one of its scripts resumes: queued, then run on the main
    // thread at the start of the next update. Closed when the set is unloaded.
    public MainThreadContext Context { get; } = new();

    public int RunningCount => _scripts.Count - _stopped.Count;

    // The assembly's full path (what a reload compares).
    public string FullPath { get; private set; } = "";

    public IReadOnlyList<Script> Scripts => _scripts;

    // `make` false: its classes are found and no script is made yet (Make does, once: the caller's to
    // call when the scripts it takes the place of have stopped).
    public static ScriptSet Load(string path, bool make = true)
    {
        var set = new ScriptSet();
        try
        {
            set.LoadInto(path);
            if (make)
            {
                set.Make();
            }
        }
        catch
        {
            // (What was loaded of it goes: nothing of it runs. Collected now, so a failed load is not
            // counted as held by MemoryReport.)
            NativeHost.LetGo(set.Unload(), null);
            throw;
        }
        return set;
    }

    [MethodImpl(MethodImplOptions.NoInlining)] // keeps context references out of the caller
    private void LoadInto(string path)
    {
        string full = Path.GetFullPath(path);
        FullPath = full;
        _context = new ScriptLoadContext(full);
        // From bytes, so the file stays free to be rebuilt while it runs.
        using var stream = new MemoryStream(File.ReadAllBytes(full));
        Assembly assembly = _context.LoadFromStream(stream);
        foreach (Type type in assembly.GetTypes())
        {
            // (A generic class with its parameters open cannot be made: not a script, as an abstract one.)
            if (type.IsSubclassOf(typeof(Script)) && !type.IsAbstract && !type.ContainsGenericParameters &&
                type.GetConstructor(Type.EmptyTypes) != null)
            {
                _classes.Add(type);
            }
        }
    }

    // The scripts made, one of each class found. One whose constructor throws (or that cannot be
    // made for any other reason) is left out and logged, as one that throws later is stopped: the
    // others of the file run.
    public void Make()
    {
        foreach (Type type in _classes)
        {
            try
            {
                _scripts.Add((Script)Activator.CreateInstance(type)!);
            }
            catch (Exception e)
            {
                NativeHost.Log(3, $"{type.Name}'s constructor threw, script left out: {(e is TargetInvocationException ? e.InnerException ?? e : e)}");
            }
        }
        _classes.Clear();
        NativeHost.Log(1, $"loaded {_scripts.Count} script(s) from {Path.GetFileName(FullPath)}");
    }

    public void Start()
    {
        Each("OnStart", static (s, _) => s.OnStart(), 0f);
        _startFailed.UnionWith(_stopped); // (all stopped so far stopped in OnStart)
    }

    // True for a script whose OnStart threw: a reload starts it again (OnStart), not OnReload.
    public bool NeverStarted(Script script) => _startFailed.Contains(script);

    // Two spellings of one file (Windows' names ignore case).
    public static bool SamePath(string a, string b) =>
        string.Equals(a, b, OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal);

    // Static lambdas with the state passed in: nothing allocates per frame.
    public void Update(float deltaSeconds) => Each("OnUpdate", static (s, delta) => s.OnUpdate(delta), deltaSeconds);

    public void PersonEvent(in PersonEvent e)
    {
        foreach (Script script in _scripts)
        {
            if (_stopped.Contains(script))
            {
                continue;
            }
            try
            {
                script.OnPersonEvent(in e);
            }
            catch (Exception x)
            {
                _stopped.Add(script);
                NativeHost.Log(3, $"{script.GetType().FullName}.OnPersonEvent threw, script stopped: {x}");
            }
        }
    }

    public void GameEvent(in GameEvent e)
    {
        foreach (Script script in _scripts)
        {
            if (_stopped.Contains(script))
            {
                continue;
            }
            try
            {
                script.OnEvent(in e);
            }
            catch (Exception x)
            {
                _stopped.Add(script);
                NativeHost.Log(3, $"{script.GetType().FullName}.OnEvent threw, script stopped: {x}");
            }
        }
    }

    public void StopScripts() => Each("OnStop", static (s, _) => s.OnStop(), 0f);

    // OnStop for those `which` picks (a reload: the classes the new build dropped).
    public void StopScripts(Func<Script, bool> which)
    {
        foreach (Script script in _scripts)
        {
            if (_stopped.Contains(script) || !which(script))
            {
                continue;
            }
            Run("OnStop", script, static (s, _) => s.OnStop(), 0f);
        }
    }

    // After a reload: OnReload for those whose state was carried over, OnStart for the rest.
    public void StartAfterReload(CarriedState carried)
    {
        foreach (Script script in _scripts)
        {
            if (carried.Kept(script))
            {
                Run("OnReload", script, static (s, _) => s.OnReload(), 0f);
            }
            else
            {
                Run("OnStart", script, static (s, _) => s.OnStart(), 0f);
                if (_stopped.Contains(script))
                {
                    _startFailed.Add(script);
                }
            }
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    public WeakReference Unload()
    {
        _scripts.Clear();
        _stopped.Clear();
        _startFailed.Clear();
        var weak = new WeakReference(_context);
        _context?.Unload();
        _context = null;
        if (weak.IsAlive)
        {
            NativeHost.Unloaded(weak); // (MemoryReport's lingering: until it is really gone)
        }
        return weak;
    }

    private void Each(string what, Action<Script, float> action, float value)
    {
        foreach (Script script in _scripts)
        {
            if (_stopped.Contains(script))
            {
                continue;
            }
            Run(what, script, action, value);
        }
    }

    private void Run(string what, Script script, Action<Script, float> action, float value)
    {
        long began = Stopwatch.GetTimestamp();
        long took;
        try
        {
            action(script, value);
            took = Stopwatch.GetTimestamp() - began;
        }
        catch (Exception e)
        {
            took = Stopwatch.GetTimestamp() - began; // (its own time, not the logging's)
            // One broken script must not take the others (or the editor) down.
            _stopped.Add(script);
            NativeHost.Log(3, $"{script.GetType().FullName}.{what} threw, script stopped: {e}");
        }
        if (took > s_slow)
        {
            ToldSlow(what, script, took);
        }
    }

    // A script that held the frame is named in the log (scripts run on the main thread: the frame
    // waits for each), at most once a second for a file's scripts.
    private static readonly long s_slow = Stopwatch.Frequency / 20; // 50 ms
    private long _slowTold = long.MinValue;

    private void ToldSlow(string what, Script script, long took)
    {
        long now = Stopwatch.GetTimestamp();
        if (_slowTold != long.MinValue && now - _slowTold < Stopwatch.Frequency)
        {
            return;
        }
        _slowTold = now;
        double ms = took * 1000.0 / Stopwatch.Frequency;
        NativeHost.Log(2, $"{script.GetType().FullName}.{what} took {ms:F0} ms: the frame waited for it (scripts run on the main thread; await long work, or spread it over frames)");
    }
}

/// <summary>
/// The strings of names the engine tells again and again (behaviours, states):
/// each made once and found again by its bytes, so that telling scripts of
/// events does not allocate. Main thread only.
/// </summary>
internal sealed unsafe class NameCache
{
    private const int MostKept = 16384; // (more than a scene's behaviours and their states have names)
    private const int LongestKept = 256; // bytes: longer names are made each time
    private readonly Dictionary<ulong, string> _byHash = new();

    public string Get(byte* utf8, int length)
    {
        if (length <= 0)
        {
            return "";
        }
        if (length > LongestKept)
        {
            return Encoding.UTF8.GetString(utf8, length);
        }
        ulong hash = 14695981039346656037UL;
        for (int i = 0; i < length; i++)
        {
            hash = (hash ^ utf8[i]) * 1099511628211UL;
        }
        if (_byHash.TryGetValue(hash, out string? kept) && Same(kept, utf8, length))
        {
            return kept;
        }
        // (A name that is not UTF-8 never matches what was made of it, and is made each time: the
        // engine's own names are UTF-8.)
        string made = Encoding.UTF8.GetString(utf8, length);
        if (_byHash.Count >= MostKept)
        {
            _byHash.Clear();
        }
        _byHash[hash] = made; // (two names with one hash take turns: right, only not kept)
        return made;
    }

    [SkipLocalsInit] // (the bytes are written before they are read)
    private static bool Same(string kept, byte* utf8, int length)
    {
        if (kept.Length > length)
        {
            return false; // (a string is never longer than its UTF-8)
        }
        // (A kept string was made from at most LongestKept bytes; each of them that was not UTF-8
        // became a character of three, so thrice as many always fit.)
        byte* bytes = stackalloc byte[LongestKept * 3];
        int written = Encoding.UTF8.GetBytes(kept, new Span<byte>(bytes, LongestKept * 3));
        return written == length && new ReadOnlySpan<byte>(bytes, written).SequenceEqual(new ReadOnlySpan<byte>(utf8, length));
    }
}

internal sealed class ScriptLoadContext : AssemblyLoadContext
{
    private readonly AssemblyDependencyResolver _resolver;

    public ScriptLoadContext(string mainAssemblyPath)
        : base(isCollectible: true)
    {
        _resolver = new AssemblyDependencyResolver(mainAssemblyPath);
    }

    protected override Assembly? Load(AssemblyName name)
    {
        // Scripts must share the engine API the host loaded (in its own load
        // context), or their Script subclasses would not be the host's type.
        Assembly api = typeof(Script).Assembly;
        if (name.Name == api.GetName().Name)
        {
            return api;
        }
        string? path = _resolver.ResolveAssemblyToPath(name);
        return path != null ? LoadFromAssemblyPath(path) : null;
    }
}

/// <summary>
/// Makes <c>await</c> in scripts come back to the engine's main thread: work
/// posted from any thread is queued and run at the start of the next update,
/// so code after an await may call the engine. An exception thrown there (or
/// by an <c>async void</c> method) is logged, not fatal.
/// </summary>
internal sealed class MainThreadContext : SynchronizationContext
{
    private readonly object _lock = new();
    private Queue<(SendOrPostCallback Callback, object? State)> _queue = new(); // guarded by _lock
    private bool _closed; // guarded by _lock

    public override void Post(SendOrPostCallback d, object? state)
    {
        lock (_lock)
        {
            if (!_closed)
            {
                _queue.Enqueue((d, state));
            }
        }
    }

    public override void Send(SendOrPostCallback d, object? state) =>
        throw new NotSupportedException("scripts cannot wait synchronously on the main thread");

    public override SynchronizationContext CreateCopy() => this;

    // Runs what was queued before this call; work queued meanwhile waits for
    // the next update, so a script that keeps re-posting cannot hang a frame.
    public void Drain()
    {
        Queue<(SendOrPostCallback Callback, object? State)> work;
        lock (_lock)
        {
            if (_queue.Count == 0)
            {
                return;
            }
            work = _queue;
            _queue = new();
        }
        foreach ((SendOrPostCallback callback, object? state) in work)
        {
            try
            {
                callback(state);
            }
            catch (Exception e)
            {
                NativeHost.Log(3, "a script's async code threw: " + e);
            }
        }
    }

    public void Close()
    {
        lock (_lock)
        {
            _closed = true;
            _queue.Clear();
        }
    }
}
