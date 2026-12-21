#!/usr/bin/env python3
"""C# scripting stress probe: tries to break the script host, and to find where scripts stall a
frame. It writes small C# script projects, builds them with the .NET SDK (`dotnet` must be on the
PATH) against the editor's own managed/Giant.Scripting.dll, and loads them by command (the editor is
started with --allow-scripts-by-command: no question in its window). Sections (each can be run
alone; each starts its own editor, the cases of E and F one each; A to E when none is named):
  A  many: 2,000 scripts that count, 500 that call a command every frame without garbage
     (Engine.Call), 200 that call with garbage (Engine.Execute), one that allocates 64 MB a frame;
     frames timed
  B  bad scripts: throwing in the constructor, a static constructor, OnStart, OnUpdate, OnStop,
     after an await; calling the engine from another thread; loading scripts from a script; a
     command that fails; 5,000 entities made in OnStart; 2,000 awaits pending; each must be
     logged and leave the editor and the other scripts running
  C  reloads: the same file rebuilt and reloaded 60 times keeping state (2 million numbers
     carried), 30 fresh, two files swapped 40 times, load and unload in one frame; time each and
     memory over the rounds; scripts that cannot be unloaded (a static thread) reloaded 10 times
  D  bad files: noise, an empty file, text, a .NET assembly with no scripts, one built against a
     missing assembly, a folder, a path 1,000 long: each refused or loaded with nothing running
  E  what must not end the editor (one editor each): a 3 s sleep in OnUpdate (named in the log),
     an exception in a task nobody awaits and one on a thread the script started (logged)
  F  only when asked for: what .NET lets nothing survive, a stack overflow and Environment.Exit
     (the editor ends; on Windows a crash window may show): reported, not failures
One row a step to script_stress_out/steps.jsonl, as the other stress probes.

    python script_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from xml.sax.saxutils import escape

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

# Silent on a real machine, as the other stress probes (PROBE_SOUND=1 lets it be heard).
if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

PROJECT = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <AssemblyName>{name}</AssemblyName>
    <Nullable>enable</Nullable>
    <LangVersion>latest</LangVersion>
    <EnableDynamicLoading>true</EnableDynamicLoading>
    <GenerateDocumentationFile>false</GenerateDocumentationFile>
    <TreatWarningsAsErrors>false</TreatWarningsAsErrors>
    <NoWarn>CS0162;CS0414;CS0649;CS8618;CS1998</NoWarn>
    <DefineConstants>$(DefineConstants);{defines}</DefineConstants>
  </PropertyGroup>
  <ItemGroup>
{references}
  </ItemGroup>
</Project>
"""
REFERENCE = '    <Reference Include="{name}"><HintPath>{path}</HintPath><Private>false</Private></Reference>'

HEAD = "using System;\nusing System.Collections.Generic;\nusing System.Threading;\nusing System.Threading.Tasks;\nusing Giant;\n"

# Each script says what it did in the log, as "[sp] <name> <what>": the probe reads get_log.
SOURCES = {
    "Many": HEAD + """
public static class Tally { public static long Updates; public static int Started; public static int Stopped; }
public sealed class Teller : Script {
    int _frames;
    public override void OnStart() => Engine.Log("[sp] many started " + Tally.Started);
    public override void OnUpdate(float dt) { if (++_frames % 120 == 0) Engine.Log("[sp] many updates " + Tally.Updates + " frames " + _frames); }
    public override void OnStop() => Engine.Log("[sp] many stopped " + Tally.Stopped);
}
""" + "".join(
        f"public sealed class M{i} : Script {{ int _n; public override void OnStart() {{ Tally.Started++; }} "
        f"public override void OnUpdate(float dt) {{ _n++; Tally.Updates++; }} public override void OnStop() {{ Tally.Stopped++; }} }}\n"
        for i in range(2000)),
    "Callers": HEAD + """
public abstract class Caller : Script {
    static readonly Command GetCamera = new("get_camera");
    public static long Calls; double _yaw;
    public override void OnUpdate(float dt) { CommandReply r = Engine.Call(GetCamera); _yaw += r["yaw"u8].Number(); Calls++; }
}
public sealed class CallTeller : Script {
    int _frames;
    public override void OnUpdate(float dt) { if (++_frames % 120 == 0) Engine.Log("[sp] callers calls " + Caller.Calls + " gcs " + GC.CollectionCount(0) + "/" + GC.CollectionCount(2)); }
}
""" + "".join(f"public sealed class C{i} : Caller {{ }}\n" for i in range(500)),
    "Garbage": HEAD + """
public abstract class Thrower : Script {
    public static long Calls;
    public override void OnUpdate(float dt) { var r = Engine.Execute("get_camera"); if (r != null) Calls++; }
}
public sealed class GarbageTeller : Script {
    int _frames;
    public override void OnUpdate(float dt) { if (++_frames % 120 == 0) Engine.Log("[sp] garbage calls " + Thrower.Calls + " gcs " + GC.CollectionCount(0) + "/" + GC.CollectionCount(2)); }
}
""" + "".join(f"public sealed class G{i} : Thrower {{ }}\n" for i in range(200)),
    "Hog": HEAD + """
public sealed class Hog : Script {
    int _frames; long _sum;
    public override void OnUpdate(float dt) {
        byte[] big = new byte[64 << 20]; big[_frames % big.Length] = 1; _sum += big.Length;
        if (++_frames % 60 == 0) Engine.Log("[sp] hog mb " + (_sum >> 20) + " gcs " + GC.CollectionCount(0) + "/" + GC.CollectionCount(2));
    }
}
""",
    # --- B: each must be logged and stopped, the witness beside it running on.
    "Bad": HEAD + """
public sealed class Witness : Script {
    int _frames;
    public override void OnStart() => Engine.Log("[sp] witness started");
    public override void OnUpdate(float dt) { if (++_frames % 30 == 0) Engine.Log("[sp] witness frames " + _frames); }
    public override void OnStop() => Engine.Log("[sp] witness stopped");
}
#if CTOR
public sealed class Bad : Script { public Bad() { throw new InvalidOperationException("ctor"); } }
#elif STATIC
public sealed class Bad : Script { static readonly int X = Boom(); static int Boom() { throw new InvalidOperationException("static"); } public override void OnStart() { Engine.Log("[sp] bad " + X); } }
#elif START
public sealed class Bad : Script { public override void OnStart() { throw new InvalidOperationException("start"); } public override void OnUpdate(float dt) { Engine.Log("[sp] bad updated after its OnStart threw"); } }
#elif UPDATE
public sealed class Bad : Script { int _n; public override void OnUpdate(float dt) { if (++_n > 1) Engine.Log("[sp] bad updated again after it threw"); throw new InvalidOperationException("update"); } }
#elif STOP
public sealed class Bad : Script { public override void OnStop() { throw new InvalidOperationException("stop"); } }
#elif AWAIT
public sealed class Bad : Script { public override async void OnStart() { await Task.Delay(50); Engine.Log("[sp] bad back on main " + Environment.CurrentManagedThreadId); throw new InvalidOperationException("await"); } }
#elif THREAD
public sealed class Bad : Script { public override async void OnStart() {
    string what = await Task.Run(() => { try { Engine.Execute("get_camera"); return "called the engine from a thread"; } catch (InvalidOperationException) { return "refused"; } });
    Engine.Log("[sp] bad thread " + what); } }
#elif LOADS
public sealed class Bad : Script { public override void OnStart() {
    foreach (var c in new[] { "load_scripts", "unload_scripts" }) {
        try { Engine.Execute(c, c == "load_scripts" ? new { path = "x.dll" } : null); Engine.Log("[sp] bad " + c + " ran"); }
        catch (CommandFailedException e) { Engine.Log("[sp] bad " + c + (e.Error.Contains("scripts cannot load or unload") ? " refused" : " failed otherwise: " + e.Error)); } } } }
#elif FAILS
public sealed class Bad : Script { int _n; public override void OnUpdate(float dt) {
    try { Engine.Execute("delete_entities", new { ids = new[] { 987654321 } }); } catch (CommandFailedException) { _n++; }
    try { Engine.Execute("no_such_command"); } catch (CommandFailedException) { _n++; }
    try { Engine.Execute("set_camera", new { position = new[] { double.NaN, 0, 0 } }); } catch (ArgumentException) { _n++; } catch (CommandFailedException) { _n++; }
    if (_n % 300 == 0) Engine.Log("[sp] bad fails " + _n); } }
#elif SPAWNS
public sealed class Bad : Script { readonly List<ulong> _ids = new();
    public override void OnStart() { for (int i = 0; i < 5000; ++i) { var r = Engine.Execute("create_entity", new { shape = "cube", position = new[] { i % 100 * 2.0, 0.5, i / 100 * 2.0 } }); _ids.Add((ulong)r!["id"]!); }
        Engine.Log("[sp] bad spawned " + _ids.Count); }
    public override void OnStop() { for (int i = 0; i < _ids.Count; i += 500) Engine.Execute("delete_entities", new { ids = _ids.GetRange(i, Math.Min(500, _ids.Count - i)) }); Engine.Log("[sp] bad removed " + _ids.Count); } }
#elif AWAITS
public sealed class Bad : Script { static long _back; int _frames;
    public override void OnStart() { for (int i = 0; i < 2000; ++i) Loop(); }
    async void Loop() { for (;;) { await Task.Yield(); _back++; } }
    public override void OnUpdate(float dt) { if (++_frames % 60 == 0) Engine.Log("[sp] bad awaits back " + _back); } }
#endif
""",
    # --- C
    "State": HEAD + """
public sealed class Keeper : Script {
    int _loads; List<int> _numbers = new(); Dictionary<string, double> _named = new(); string _text = ""; WorldPosition _at;
    public override void OnStart() { _loads = 1; for (int i = 0; i < 2_000_000; ++i) _numbers.Add(i); for (int i = 0; i < 100_000; ++i) _named["k" + i] = i;
        _text = new string('x', 1 << 20); _at = new WorldPosition(1e7, 2, 3); Say("started"); }
    public override void OnReload() { _loads++; Say("reloaded"); }
    public override void OnStop() => Say("stopped");
    void Say(string what) => Engine.Log("[sp] keeper " + what + " v" + Build.Version + " loads " + _loads + " numbers " + _numbers.Count + " named " + _named.Count + " text " + _text.Length + " at " + _at.X);
}
public static class Build {
#if V2
    public const int Version = 2;
#else
    public const int Version = 1;
#endif
}
""",
    "Other": HEAD + """
public sealed class OtherOne : Script { public override void OnStart() => Engine.Log("[sp] other started"); public override void OnStop() => Engine.Log("[sp] other stopped"); }
""",
    "Sticky": HEAD + """
public sealed class Sticky : Script {
    static readonly Thread Runner = new(() => { for (;;) Thread.Sleep(1000); }) { IsBackground = true };
    static readonly byte[] Weight = new byte[16 << 20];
    public override void OnStart() { if (!Runner.IsAlive) Runner.Start(); Weight[0] = 1; Engine.Log("[sp] sticky started"); }
}
""",
    # --- D
    "NoScripts": "public static class Nothing { public static int X; }\n",
    "Lib": "public static class Helper { public static int Seven() => 7; }\n",
    "NeedsLib": HEAD + """
public sealed class Needy : Script { public override void OnStart() => Engine.Log("[sp] needy " + Helper.Seven()); }
""",
    # --- E
    "Deadly": HEAD + """
public sealed class Deadly : Script {
#if THREADTHROW
    public override void OnStart() { Engine.Log("[sp] deadly starting a thread that throws"); new Thread(() => throw new InvalidOperationException("on a thread")).Start(); }
#elif TASKTHROW
    public override void OnStart() { Engine.Log("[sp] deadly task"); Task.Run(() => throw new InvalidOperationException("in a task")); }
    int _n; public override void OnUpdate(float dt) { if (++_n % 30 == 0) { GC.Collect(); GC.WaitForPendingFinalizers(); } }
#elif OVERFLOW
    public override void OnStart() { Engine.Log("[sp] deadly recursing"); Engine.Log("" + Down(1)); }
    static int Down(int n) => n + Down(n + 1);
#elif EXIT
    public override void OnStart() { Engine.Log("[sp] deadly exiting"); Environment.Exit(3); }
#elif SLEEP
    int _n; public override void OnUpdate(float dt) { if (++_n == 30) { Engine.Log("[sp] deadly sleeping 3 s"); Thread.Sleep(3000); } }
#endif
    int _f; public override void OnPersonEvent(in PersonEvent e) { _f++; }
}
public sealed class Witness : Script {
    int _frames;
    public override void OnUpdate(float dt) { if (++_frames % 30 == 0) Engine.Log("[sp] witness frames " + _frames); }
}
""",
}


def rss_mb(pid):
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return round(int(line.split()[1]) / 1024)
    except OSError:
        pass
    try:
        import psutil  # type: ignore
        return round(psutil.Process(pid).memory_info().rss / 2**20)
    except Exception:  # noqa: BLE001
        return None


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, letters, args = ["--allow-scripts-by-command"], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCDE")
    if sections - set("ABCDEF"):
        print(f"scripts: no such sections: {''.join(sorted(sections - set('ABCDEF')))} (A to F)")
        return 2
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "script_stress_out")
    os.makedirs(out, exist_ok=True)
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    failures = []
    api = None
    for folder in (os.path.join(os.path.dirname(exe), "managed"), os.path.join(os.path.dirname(os.path.dirname(exe)), "managed")):
        if os.path.isfile(os.path.join(folder, "Giant.Scripting.dll")):
            api = os.path.join(folder, "Giant.Scripting.dll")
    if api is None:
        print("scripts: no managed/Giant.Scripting.dll beside the editor (built without .NET?)")
        return 2
    if shutil.which("dotnet") is None:
        print("scripts: the .NET SDK (dotnet) is not on the PATH: the probe builds its scripts with it")
        return 2
    tmp = tempfile.mkdtemp(prefix="giant_scripts_")

    def build(source, name=None, defines="", refs=(), folder=None):
        """The source built as <name>.dll; its path. (bin and obj beside the project, away from the .dll loaded.)"""
        name = name or source
        work = os.path.join(tmp, "src", name + ("_" + defines if defines else ""))
        os.makedirs(work, exist_ok=True)
        references = [REFERENCE.format(name="Giant.Scripting", path=escape(api))] + [
            REFERENCE.format(name=os.path.splitext(os.path.basename(r))[0], path=escape(r)) for r in refs]
        with open(os.path.join(work, name + ".csproj"), "w", encoding="utf-8") as f:
            f.write(PROJECT.format(name=name, defines=defines, references="\n".join(references)))
        with open(os.path.join(work, name + ".cs"), "w", encoding="utf-8") as f:
            f.write(SOURCES[source])
        t0 = time.perf_counter()
        # (No build servers left running on the machine after the probe: no node reuse, no shared compiler.)
        done = subprocess.run(["dotnet", "build", "-c", "Release", "-nologo", "-v", "q", "-nodeReuse:false",
                               "-p:UseSharedCompilation=false", "-o", os.path.join(work, "out")],
                              cwd=work, capture_output=True, text=True, timeout=600)
        if done.returncode != 0:
            raise RuntimeError(f"dotnet build of {name} failed: {(done.stdout + done.stderr)[-600:]}")
        folder = folder or os.path.join(tmp, "dll")
        os.makedirs(folder, exist_ok=True)
        dll = os.path.join(folder, name + ".dll")
        shutil.copyfile(os.path.join(work, "out", name + ".dll"), dll)
        print(f"scripts: built {name} {defines} in {time.perf_counter() - t0:.1f} s", flush=True)
        return dll

    class Run:
        """One editor, with the helpers of the other probes."""

        def __init__(self, label):
            self.label = label
            self.editor = Editor(exe, options, "script_stress_probe", timeout=3600, cwd=here)
            self.tool = self.editor.tool
            self.pid = self.editor.process.pid
            self.recorded = self.tool("get_engine_info")["frame_times"]["recorded"]
            self.slow = None
            self.cut = False
            self.seen = 0  # (the log's sequence read so far)

        def frames_since(self):
            ft = self.tool("get_engine_info", {"phases_since": self.recorded, "phases_over_ms": 20.0})["frame_times"]
            new = ft["recorded"] - self.recorded
            for frame in (ft.get("phases") or {}).get("slow", []):
                if self.slow is None or frame["ms"] > self.slow["ms"]:
                    self.slow = frame
            self.recorded = ft["recorded"]
            recent = ft["recent_ms"]
            self.cut = new > len(recent)
            return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

        def said(self, count=400):
            """The log's new lines: (what scripts said, warnings and errors)."""
            lines = self.tool("get_log", {"count": count, "min_level": "info"})["lines"]
            new = [line for line in lines if line["sequence"] > self.seen]
            if lines:
                self.seen = max(self.seen, lines[-1]["sequence"])
            mine = [line["text"][5:] for line in new if line["text"].startswith("[sp] ")]
            bad = [f'{line["level"]}: {line["text"][:160]}' for line in new if line["level"] in ("warning", "error")]
            return mine, bad

        def row(self, step, cmd_ms=None, times=None, extra=None):
            r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
            if times:
                s = sorted(times)
                r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                          "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                          "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
                if self.cut:
                    r["frames_cut"] = True
            slow, self.slow = self.slow, None
            if slow and times:
                top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:7]
                r["slowest"] = {"ms": round(slow["ms"], 1), "phases": {k: round(v, 1) for k, v in top if v >= 0.3}}
            r["rss_mb"] = rss_mb(self.pid)
            if extra:
                r.update(extra)
            log.write(json.dumps(r) + "\n")
            log.flush()
            print("scripts:", json.dumps(r), flush=True)
            return r

        def load(self, dll, fresh=False, frames=120, wait_for=None, timeout=60.0):
            """load_scripts, then frames until get_scripts says it runs (or a line said); the ms it took."""
            self.frames_since()
            t0 = time.perf_counter()
            self.tool("load_scripts", {"path": dll, "fresh": True} if fresh else {"path": dll})
            said, bad = [], []
            while time.perf_counter() - t0 < timeout:
                self.editor.hover(2)
                mine, b = self.said()
                said += mine
                bad += b
                if wait_for is None:
                    if os.path.normcase(self.tool("get_scripts")["loaded"]) == os.path.normcase(dll):
                        break
                elif any(wait_for in line for line in said):
                    break
            else:
                raise RuntimeError(f"{os.path.basename(dll)} did not load in {timeout:.0f} s: said {said[-3:]}, log {bad[:3]}")
            ms = (time.perf_counter() - t0) * 1000
            self.editor.hover(frames)
            mine, b = self.said()
            return ms, said + mine, bad + b

        def unload(self, frames=30):
            self.tool("unload_scripts")
            self.editor.hover(frames)
            return self.said()

        def close(self):
            try:
                self.editor.close()
            except Exception:  # noqa: BLE001 (one a script ended is closed already)
                self.editor.timer.cancel()
                self.editor.process.kill()
                for pipe in (self.editor.process.stdin, self.editor.process.stdout):
                    try:
                        pipe.close()
                    except Exception:  # noqa: BLE001
                        pass

    def section(label, fn):
        run = None
        try:
            run = Run(label)
            fn(run)
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {str(e)[:300]}")
            print("scripts: FAILED", label, e, flush=True)
        finally:
            if run is not None:
                run.close()

    def expect(ok, text):
        if not ok:
            failures.append(text)
            print("scripts: FAILURE", text, flush=True)

    if "A" in sections:
        def a(run):
            run.editor.hover(240)
            run.row("no_scripts", None, run.frames_since())
            for name, frames, wants in (("Many", 600, "many updates"), ("Callers", 600, "callers calls"),
                                        ("Garbage", 600, "garbage calls"), ("Hog", 300, "hog mb")):
                dll = build(name)
                ms, said, bad = run.load(dll, frames=frames)
                run.row(f"{name.lower()}_running", ms, run.frames_since(),
                        {"running": run.tool("get_scripts")["running"], "said": said[-3:], "log": bad[:4]})
                expect(any(wants in line for line in said), f"A {name}: never said '{wants}'")
            said, bad = run.unload()
            run.row("unloaded", None, run.frames_since(), {"running": run.tool("get_scripts")["running"], "said": said[-2:], "log": bad[:4]})
        section("A", a)

    if "B" in sections:
        def b(run):
            cases = (("CTOR", "!constructor threw"), ("STATIC", "!TypeInitializationException"), ("START", "!InvalidOperationException: start"),
                     ("UPDATE", "!InvalidOperationException: update"), ("STOP", None), ("AWAIT", "bad back on main"),
                     ("THREAD", "bad thread refused"), ("LOADS", "bad unload_scripts refused"), ("FAILS", "bad fails"),
                     ("SPAWNS", "bad spawned 5000"), ("AWAITS", "bad awaits back"))
            for define, wants in cases:
                dll = build("Bad", defines=define)
                ms, said, bad = run.load(dll, fresh=True, frames=150, wait_for="witness started")
                witness = [line for line in said if line.startswith("witness frames")]
                state = run.tool("get_scripts")
                extra = {"running": state["running"], "said": [line for line in said if not line.startswith("witness frames")][-4:],
                         "witness": witness[-1:] and witness[-1], "log": bad[:3]}
                run.row(f"bad_{define.lower()}", ms, run.frames_since(), extra)
                expect(bool(witness), f"B {define}: the script beside the bad one did not run on")
                if wants and wants.startswith("!"):
                    expect(any(wants[1:] in line for line in bad), f"B {define}: '{wants[1:]}' is not in the log: {bad[:2]}")
                elif wants:
                    expect(any(wants in line for line in said), f"B {define}: never said '{wants}'")
                expect(not any("after it" in line or "ran" == line.split()[-1] or "called the engine" in line or "otherwise" in line for line in said),
                       f"B {define}: {said[-4:]}")
                run.frames_since()
                said, bad = run.unload(frames=60 if define == "SPAWNS" else 20)
                if define == "STOP":
                    expect(any("OnStop threw" in line for line in bad), f"B STOP: what it threw is not in the log: {bad[:2]}")
                if define == "SPAWNS":
                    expect(any("bad removed 5000" in line for line in said), f"B SPAWNS: not removed: {said[-2:]} {bad[:2]}")
                if define in ("STOP", "SPAWNS"):
                    run.row(f"bad_{define.lower()}_unloaded", None, run.frames_since(), {"said": said[-3:], "log": bad[:3],
                                                                                         "entities": run.tool("list_entities", {"limit": 1})["count"] if define == "SPAWNS" else None})
            run.editor.hover(30)
            run.row("after_bad", None, run.frames_since(), {"running": run.tool("get_scripts")["running"]})
        section("B", b)

    if "C" in sections:
        def c(run):
            v1 = build("State")
            v2_src = build("State", defines="V2", folder=os.path.join(tmp, "v2"))
            v1_src = os.path.join(tmp, "v1", "State.dll")
            os.makedirs(os.path.dirname(v1_src), exist_ok=True)
            shutil.copyfile(v1, v1_src)
            ms, said, bad = run.load(v1, wait_for="keeper started", frames=30)
            run.row("state_first_load", ms, run.frames_since(), {"said": said[-1:], "log": bad[:3]})
            times = []
            for k in range(60):
                shutil.copyfile(v2_src if k % 2 == 0 else v1_src, v1)
                run.said()
                t0 = time.perf_counter()
                run.tool("load_scripts", {"path": v1})
                said = []
                while not any("keeper reloaded" in line for line in said):
                    if time.perf_counter() - t0 > 60:
                        raise RuntimeError(f"reload {k + 1} did not finish in 60 s")
                    run.editor.hover(1)
                    said += run.said()[0]
                times.append((time.perf_counter() - t0) * 1000)
                if k % 10 == 9:
                    run.row(f"reload_keeping_{k + 1}", sum(times[-10:]) / 10, run.frames_since(),
                            {"slowest_reload_ms": round(max(times[-10:]), 1), "said": said[-1:]})
                    expect(any(f"loads {k + 2} numbers 2000000 named 100000 text 1048576 at 10000000" in line for line in said),
                           f"C reload {k + 1}: state not carried: {said[-1:]}")
            times = []
            for k in range(30):
                ms, said, bad = run.load(v1, fresh=True, wait_for="keeper started", frames=0)
                times.append(ms)
                if k % 10 == 9:
                    run.row(f"reload_fresh_{k + 1}", sum(times[-10:]) / 10, run.frames_since(), {"slowest_reload_ms": round(max(times[-10:]), 1), "log": bad[:2]})
            other = build("Other")
            for k in range(40):
                ms, said, bad = run.load(other if k % 2 == 0 else v1, wait_for="other started" if k % 2 == 0 else "keeper started", frames=0)
                if k % 10 == 9:
                    run.row(f"swap_{k + 1}", ms, run.frames_since(), {"log": bad[:2]})
            # Load, unload, load in one frame: the latest wins.
            run.said()
            for name, arguments in (("load_scripts", {"path": v1}), ("unload_scripts", {}), ("load_scripts", {"path": other}),
                                    ("unload_scripts", {}), ("load_scripts", {"path": v1, "fresh": True})):
                run.tool(name, arguments)
            run.editor.hover(120)
            said, bad = run.said()
            state = run.tool("get_scripts")
            run.row("load_unload_one_frame", None, run.frames_since(), {"loaded": os.path.basename(state["loaded"]), "running": state["running"], "said": said[-2:], "log": bad[:2]})
            expect(os.path.basename(state["loaded"]) == "State.dll" and state["running"] == 1, f"C: the latest load did not win: {state}")
            sticky = build("Sticky")
            for k in range(10):
                ms, said, bad = run.load(sticky, fresh=True, wait_for="sticky started", frames=20)
                if k in (0, 4, 9):
                    run.row(f"sticky_{k + 1}", ms, run.frames_since(), {"log": bad[:2]})
            said, bad = run.unload(frames=120)
            run.row("sticky_unloaded", None, run.frames_since(), {"log": bad[:3]})
        section("C", c)

    if "D" in sections:
        def d(run):
            folder = os.path.join(tmp, "badfiles")
            os.makedirs(folder, exist_ok=True)
            witness = build("Other")
            ms, said, bad = run.load(witness, wait_for="other started", frames=10)

            def write(name, data):
                p = os.path.join(folder, name)
                with open(p, "wb") as f:
                    f.write(data)
                return p
            lib = build("Lib", folder=os.path.join(tmp, "lib"))
            needs = build("NeedsLib", refs=(lib,))  # (its Lib.dll is not beside it)
            cases = [("noise", write("noise.dll", os.urandom(200_000))), ("empty", write("empty.dll", b"")),
                     ("text", write("text.dll", b"not an assembly\n" * 100)), ("mz_only", write("mz.dll", b"MZ" + b"\0" * 4000)),
                     ("no_scripts", build("NoScripts")), ("needs_missing_assembly", needs),
                     ("folder", folder), ("missing", os.path.join(folder, "none.dll")), ("long_path", os.path.join(folder, "x" * 1000 + ".dll")),
                     ("api_itself", api)]
            for label, path in cases:
                if os.path.basename(run.tool("get_scripts")["loaded"]) != "Other.dll":
                    run.load(witness, wait_for="other started", frames=5)
                run.frames_since()
                run.said()
                t0 = time.perf_counter()
                refused = None
                try:
                    run.tool("load_scripts", {"path": path})
                except (RuntimeError, ValueError) as e:
                    refused = str(e)[:160]
                ms = (time.perf_counter() - t0) * 1000
                run.editor.hover(90)
                said, bad = run.said()
                state = run.tool("get_scripts")
                run.row(f"file_{label}", ms, run.frames_since(), {"refused": refused, "loaded": os.path.basename(state["loaded"]),
                                                                  "running": state["running"], "said": said[-2:], "log": bad[:3]})
                expect(refused is not None or bad or label in ("no_scripts", "api_itself"), f"D {label}: neither refused nor logged")
                if label in ("noise", "empty", "text", "mz_only", "folder", "missing", "long_path"):
                    # (A build that cannot load leaves the running scripts as they are.)
                    expect(state["running"] == 1 and os.path.basename(state["loaded"]) == "Other.dll",
                           f"D {label}: the scripts that ran were lost: {state}")
            ms, said, bad = run.load(witness, fresh=True, wait_for="other started", frames=10)
            run.row("good_after_bad_files", ms, run.frames_since(), {"running": run.tool("get_scripts")["running"], "log": bad[:2]})
            expect(run.tool("get_scripts")["running"] == 1, "D: a good file does not load after the bad ones")
        section("D", d)

    deadly = ([("SLEEP", 8), ("TASKTHROW", 6), ("THREADTHROW", 6)] if "E" in sections else []) + (
        [("OVERFLOW", 6), ("EXIT", 6)] if "F" in sections else [])
    if deadly:
        for define, seconds in deadly:
            def e(run, define=define, seconds=seconds):
                dll = build("Deadly", defines=define)
                run.said()
                run.frames_since()
                run.tool("load_scripts", {"path": dll})
                alive, said, bad, t0 = True, [], [], time.perf_counter()
                try:
                    while time.perf_counter() - t0 < seconds:
                        run.editor.hover(5)
                        mine, b = run.said()
                        said += mine
                        bad += b
                    times = run.frames_since()
                except Exception:  # noqa: BLE001
                    alive, times = False, None
                code = run.editor.process.poll()
                r = {"step": f"deadly_{define.lower()}", "editor_alive": alive and code is None, "exit_code": code,
                     "said": [line for line in said if not line.startswith("witness")][-2:],
                     "witness": ([line for line in said if line.startswith("witness")] or [None])[-1], "log": bad[:3]}
                if times:
                    r["worst_ms"] = round(max(times), 1)
                log.write(json.dumps(r) + "\n")
                log.flush()
                print("scripts:", json.dumps(r), flush=True)
                if define in ("SLEEP", "TASKTHROW", "THREADTHROW"):
                    expect(r["editor_alive"], f"E {define}: the editor did not survive")
                if define == "SLEEP":
                    expect(any("Deadly.OnUpdate took" in line for line in bad), "E SLEEP: the log does not name the script that held the frame")
                if define == "THREADTHROW":
                    expect(any("an exception nothing caught, off the main thread" in line for line in bad), "E THREADTHROW: not in the log")
                if define == "TASKTHROW":
                    expect(any("a task nobody awaited threw" in line for line in bad), "E TASKTHROW: not in the log")
            section("E_" + define, e)

    shutil.rmtree(tmp, ignore_errors=True)
    print("scripts: failures", len(failures), flush=True)
    for f in failures:
        print("scripts:   ", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
