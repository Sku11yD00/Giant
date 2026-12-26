"""One command that takes meshes out of an Unreal project for Giant, ready to use:

  python giant_export.py <project>.uproject <content path> [more paths] [--out FOLDER] [--lod N]
                         [--no-textures] [--engine FOLDER]

A content path is a mesh ("/Game/Pack/Meshes/SM_Tree"), a material, a texture, or a folder ending in "/"
(every static mesh, material and texture under it). It finds the project's Unreal Engine, runs export_meshes.py (beside this file) in it without
a window, and says what was written and the editor command that makes a kit of each mesh:

  create_kit {"name": "SM_Tree", "from_file": "<out>/SM_Tree.assembly"}

The project is only read: nothing in it is saved, converted or set (the export goes to --out, by
default <project>/Saved/giant_export/out, a folder Unreal itself treats as scratch). Assets bought on
Fab stay on your machine: do not commit what this writes.
"""
import argparse
import json
import os
import subprocess
import sys


def launcher_engines():
    """Engines the Epic launcher installed: {"5.8": folder}."""
    found = {}
    data = os.path.join(os.environ.get("PROGRAMDATA", r"C:\ProgramData"), "Epic", "UnrealEngineLauncher",
                        "LauncherInstalled.dat")
    try:
        with open(data, encoding="utf-8") as f:
            for item in json.load(f).get("InstallationList", []):
                name = str(item.get("AppName", ""))
                if name.startswith("UE_") and item.get("InstallLocation"):
                    found[name[3:]] = item["InstallLocation"]
    except (OSError, ValueError):
        pass
    return found


def registered_builds():
    """Engine folders registered for this user (source builds, and installs made outside the launcher)."""
    found = []
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Epic Games\Unreal Engine\Builds") as key:
            for i in range(winreg.QueryInfoKey(key)[1]):
                found.append(str(winreg.EnumValue(key, i)[1]))
    except (ImportError, OSError):
        pass
    return found


def engine_version(folder):
    """(major, minor) of the engine in a folder, by its Build.version; (0, 0) when it cannot be read."""
    try:
        with open(os.path.join(folder, "Engine", "Build", "Build.version"), encoding="utf-8-sig") as f:
            v = json.load(f)
        return int(v.get("MajorVersion", 0)), int(v.get("MinorVersion", 0))
    except (OSError, ValueError):
        return 0, 0


def built_engine(identifier):
    """A source build's folder by the id a project names (Windows registry), or None."""
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Epic Games\Unreal Engine\Builds") as key:
            return winreg.QueryValueEx(key, identifier)[0]
    except (ImportError, OSError):
        return None


def editor_cmd(folder):
    for name in ("UnrealEditor-Cmd.exe", "UnrealEditor-Cmd"):
        for platform in ("Win64", "Linux", "Mac"):
            path = os.path.join(folder, "Engine", "Binaries", platform, name)
            if os.path.isfile(path):
                return path
    return None


def find_engine(project, given):
    """The folder of the engine the project is made for, and why it was chosen."""
    if given:
        return given, "--engine"
    with open(project, encoding="utf-8-sig") as f:
        wants = str(json.load(f).get("EngineAssociation", ""))
    engines = launcher_engines()
    if wants in engines:
        return engines[wants], "the launcher's " + wants
    if wants:
        folder = built_engine(wants)
        if folder:
            return folder, "the build the project names"
        guess = os.path.join(os.environ.get("PROGRAMFILES", r"C:\Program Files"), "Epic Games", "UE_" + wants)
        if os.path.isdir(guess):
            return guess, "the usual folder of " + wants
    # The project names an engine that is not here: the newest one that is, if it is no older (Unreal
    # opens an older project in a newer engine without changing its files, as long as nothing is saved).
    try:
        asked = tuple(int(n) for n in wants.split(".")[:2])
    except ValueError:
        asked = (0, 0)
    here = [f for f in list(engines.values()) + registered_builds() if editor_cmd(f)]
    here.sort(key=engine_version)
    if here and engine_version(here[-1]) >= asked:
        return here[-1], "the project names %s, which is not installed: using %d.%d" % ((wants or "no engine",) + engine_version(here[-1]))
    raise SystemExit("could not find Unreal Engine %s for this project (launcher installs: %s); give --engine FOLDER"
                     % (wants or "(none named)", ", ".join(sorted(engines)) or "none"))


def main(argv=None):
    parser = argparse.ArgumentParser(description="Export Unreal meshes and textures for Giant (the project is only read).")
    parser.add_argument("project", help="the .uproject file")
    parser.add_argument("assets", nargs="+", help='content paths: a mesh, material or texture, or a folder ending in "/"')
    parser.add_argument("--out", help="folder to write (default <project>/Saved/giant_export/out)")
    parser.add_argument("--lod", type=int, default=0)
    parser.add_argument("--no-textures", action="store_true")
    parser.add_argument("--engine", help="the Unreal Engine folder, if it is not found")
    parser.add_argument("--timeout", type=int, default=3600, help="seconds to wait for Unreal (default an hour)")
    args = parser.parse_args(argv)

    project = os.path.abspath(args.project)
    if not os.path.isfile(project):
        raise SystemExit("no such project file: " + project)
    # (Git Bash on Windows turns "/Game/..." into "C:/Program Files/Git/Game/...": taken back.)
    args.assets = [a[a.index("/Git/") + 4:] if not a.startswith("/") and "/Git/" in a else a for a in args.assets]
    for asset in args.assets:
        if not asset.startswith("/") or ";" in asset:
            raise SystemExit('a content path starts with "/" (such as /Game/Pack/Meshes/SM_Tree) and has no ";": ' + asset)
    folder, why = find_engine(project, args.engine)
    cmd = editor_cmd(folder)
    if cmd is None:
        raise SystemExit("no UnrealEditor-Cmd under " + folder)
    out = os.path.abspath(args.out) if args.out else os.path.join(os.path.dirname(project), "Saved", "giant_export", "out")
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "export_meshes.py")
    record = os.path.join(out, "export.json")
    before = os.path.getmtime(record) if os.path.isfile(record) else None

    env = dict(os.environ)
    env.update({"GIANT_EXPORT_ASSETS": ";".join(args.assets), "GIANT_EXPORT_OUT": out, "GIANT_EXPORT_LOD": str(args.lod),
                "GIANT_EXPORT_TEXTURES": "0" if args.no_textures else "1"})
    # -nullrhi: no window and no GPU. The project's settings are left as they are, and r.Nanite.Foliage
    # above all: with it on, Unreal gives a tree's wood as its small stand-in mesh (the owner's
    # machine, 2026-12-23: a maple's trunk of 2.7 million triangles came out as 3,489, a few
    # pyramids), and a tree's parts and placements are read from its settings either way.
    line = [cmd, project, "-run=pythonscript", "-script=" + script, "-unattended", "-nosplash", "-nullrhi", "-nosound"]
    print("Unreal Engine: %s (%s)" % (folder, why))
    print("Exporting %s to %s ..." % (", ".join(args.assets), out), flush=True)
    try:
        done = subprocess.run(line, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        raise SystemExit("Unreal did not finish in %d seconds (stopped)" % args.timeout)
    except OSError as e:
        raise SystemExit("could not start %s: %s" % (cmd, e))
    log = done.stdout.decode("utf-8", "replace")
    if not os.path.isfile(record) or os.path.getmtime(record) == before:
        sys.stdout.write("\n".join(log.splitlines()[-40:]) + "\n")
        raise SystemExit("nothing was exported (Unreal's last lines are above; exit code %d)" % done.returncode)

    with open(record, encoding="utf-8") as f:
        written = json.load(f)
    meshes = [m for m in written.get("meshes", []) if m.get("ok")]
    print("%d mesh(es), %d texture(s) written." % (len(meshes), len(written.get("textures", []))))
    for problem in written.get("errors", []):
        print("  problem: " + str(problem))
    # A tree's branch meshes are parts of its assembly, not things to place by themselves.
    parts = set()
    for mesh in meshes:
        tree = (mesh.get("assembly") or {}).get("file")
        if tree:
            try:
                with open(os.path.join(out, tree), encoding="utf-8") as f:
                    parts.update(line.split()[2] for line in f if line.startswith("part ") and len(line.split()) > 2)
            except OSError:
                pass
    for mesh in meshes:
        print("  %s: %s triangles%s" % (mesh.get("file"), mesh.get("triangles", "?"),
                                      ", a tree of %d placements" % mesh["assembly"].get("placements", 0) if mesh.get("assembly") else ""))
        if mesh.get("nanite") and mesh.get("assembly") and int(mesh.get("triangles") or 0) < 20000:
            print("    note: a Nanite tree's wood this small is Unreal's stand-in mesh, not its real one (is "
                  "r.Nanite.Foliage on in the project? export with it off)")
    surfaces = [m for m in written.get("materials", []) if m.get("maps")]
    if surfaces:
        print("Materials, their maps as set_entity takes them:")
    for m in surfaces:
        maps = m["maps"]
        said = {to: os.path.join(out, maps[key] + ".png").replace("\\", "/")
                for key, to in (("base", "base_color"), ("normal", "normal"), ("packed", "roughness_metal"), ("occlusion", "occlusion"))
                if key in maps}
        look = {"maps": said, "roughness": maps.get("roughness_factor", 1.0), "metallic": 1.0 if maps.get("metal") else 0.0} if "packed" in maps else {"maps": said}
        print("  %s: %s" % (m.get("name"), json.dumps(look)))
    if not meshes:
        return 0
    print("In Giant's editor (or over its control port), a kit of each, ready to place or scatter:")
    for mesh in meshes:
        tree = (mesh.get("assembly") or {}).get("file")
        file = str(tree or mesh.get("file", ""))
        if not tree and file in parts:
            continue
        path = os.path.join(out, file).replace("\\", "/")
        print("  create_kit " + json.dumps({"name": os.path.splitext(file)[0], "from_file": path}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
