// Runs C# game scripts on .NET. The host starts the .NET runtime inside the
// engine process, loads the engine's C# API (Giant.Scripting.dll) and then
// script assemblies, and calls their OnStart/OnUpdate/OnStop.
//
// Scripts change the engine only through commands, by calling the command
// handler given here; the editor connects it to its command registry. So
// a C# script can do exactly what a person or the AI can, and nothing that
// skips the rules.
//
// Everything runs on the thread that calls the host (the main thread).
#pragma once

#include "giant/core/types.h"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::script {

struct CommandReply {
    bool ok = false;
    std::string text; // result JSON on success, the error on failure
};

// What happened to a person, told to scripts as Script.OnPersonEvent: it
// began a behaviour (`from` is empty) or went from a state of it to another.
struct PersonEvent {
    u64 person = 0;
    std::string_view behaviour;
    std::string_view from;
    std::string_view to;
    double seconds = 0.0; // the simulation's, when it happened
};

// What happened in the game, told to scripts as Script.OnEvent.
struct GameEvent {
    std::string_view name;
    std::string_view value;
};

// The C# scripts' memory, as .NET's collector counts it (ScriptHost::memory).
struct ManagedMemory {
    bool known = false;       // false if the report failed
    u64 heap_bytes = 0;       // objects alive as of the last collection, plus those made since
    u64 committed_bytes = 0;  // memory the collector holds from the OS, as of its last collection (0 before the first)
    u64 allocated_bytes = 0;  // allocated since .NET started (rises: take differences)
    std::array<u32, 3> collections{}; // collections of each generation since start
    u32 sets = 0;             // script assemblies loaded
    // Unloaded assemblies not gone: something still holds them (a static,
    // an event handler, a thread), so their code and objects stay. A leak to
    // fix. (Every unload, failed loads too, collects before this is asked.)
    u32 lingering_sets = 0;
    u32 scripts = 0;          // scripts running
};

using CommandHandler = std::function<CommandReply(std::string_view name, std::string_view args_json)>;

struct ScriptHostDesc {
    // Folder holding Giant.Scripting.dll and Giant.Scripting.runtimeconfig.json.
    std::filesystem::path managed_dir;
    // Where to find .NET. Empty: DOTNET_ROOT, then the usual install folders,
    // then the folder of `dotnet` on the PATH.
    std::filesystem::path dotnet_root;
    CommandHandler commands;
};

class ScriptHost {
public:
    // Starts .NET. Returns null (and logs why, e.g. .NET 10 is not
    // installed) on failure. .NET runs once per process: only one host may
    // ever be created.
    static std::unique_ptr<ScriptHost> create(const ScriptHostDesc& desc);
    ~ScriptHost();

    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    // Loads a script assembly and starts its scripts, in place of the one
    // loaded before (stopped and unloaded once the new one has loaded; those
    // added stay). False on failure (logged): a file that cannot load (not
    // an assembly, a name mistyped) leaves the scripts loaded before
    // running, and kept_scripts() says so.
    [[nodiscard]] bool load_scripts(const std::filesystem::path& assembly);
    // After a load_scripts or reload_scripts that failed: whether the
    // scripts loaded before it run on (false: none is loaded now).
    bool kept_scripts() const { return m_kept; }
    // Loads the assembly again (rebuilt) keeping the running scripts' state:
    // each script of the same class gets its old fields (those of plain
    // kinds: numbers, text, vectors, lists of them; enums by name) and
    // OnReload instead of OnStart; classes gone get OnStop, new ones
    // OnStart. Another file than the loaded one: as load_scripts. If the new
    // build cannot load, the running scripts run on untouched (false, logged).
    [[nodiscard]] bool reload_scripts(const std::filesystem::path& assembly);
    // Calls OnUpdate on every running script.
    void update(float delta_seconds);
    // Calls OnPersonEvent on every running script, for each event in order
    // (before the frame's update). The names are copied first: a script may
    // run commands that change what they were views of. At most
    // k_most_person_events a call (the rest are not told).
    static constexpr usize k_most_person_events = 1024;
    void person_events(std::span<const PersonEvent> events);
    // Calls OnEvent on every running script, for each event in order, as person_events does.
    static constexpr usize k_most_game_events = 1024;
    void game_events(std::span<const GameEvent> events);
    // Stops and unloads the loaded scripts, if any (not those added).
    void unload_scripts();
    // Loads another script assembly beside those loaded (a mod's scripts)
    // and starts its scripts; the others run on. Each assembly is on its
    // own: unloaded apart, its awaits its own. False on failure (logged);
    // at most 256 added at a time.
    [[nodiscard]] bool add_scripts(const std::filesystem::path& assembly);
    // Stops and unloads every assembly add_scripts added (last added first),
    // leaving the one load_scripts loaded.
    void unload_added_scripts();
    // Scripts running now, of every assembly (a script that threw is stopped and not counted).
    u32 running_scripts() const;
    // The scripts' memory now (forces no collection; cheap, but not for every frame).
    ManagedMemory memory() const;

    // A function of another C# assembly, for parts of the editor written in
    // C# (its chat): a static method marked [UnmanagedCallersOnly] of
    // `type` ("Namespace.Type, Assembly"; plain ASCII, as is `method`).
    // The assembly is loaded on first use, apart from the scripts and with
    // the libraries next to it. Null (logged) when it cannot be found.
    void* function(const std::filesystem::path& assembly, std::string_view type, std::string_view method);

    struct Api;
    struct ConstructKey {
    private:
        friend class ScriptHost;
        ConstructKey() = default;
    };
    ScriptHost(ConstructKey, std::unique_ptr<Api> api);

private:
    std::unique_ptr<Api> m_api;
    bool m_kept = false;
};

// Where .NET would be looked for, for messages and tests.
std::filesystem::path find_dotnet_root();

// The files of the .NET runtime in `root` that scripts need, each path from `root` (the newest of its host and the
// newest runtime of version `major`, with its licence): copied into a folder in those places, the folder is a
// dotnet_root of its own. Empty: that runtime is not there.
std::vector<std::filesystem::path> dotnet_runtime_files(const std::filesystem::path& root, int major = 10);
// Whether `root` holds a .NET host at all.
bool has_dotnet(const std::filesystem::path& root);

} // namespace giant::script
