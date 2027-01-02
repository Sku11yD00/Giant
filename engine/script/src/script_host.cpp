#include "giant/script/script_host.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text_files.h"
#include "giant/core/text.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace giant::script {

namespace {

// --- The .NET hosting API (hostfxr), declared here so no SDK headers are
// needed to build the engine. See dotnet/runtime docs/design/features/
// native-hosting.md. -----------------------------------------------------
#if defined(_WIN32)
using char_t = wchar_t;
#define GIANT_HOSTFXR_CALL __cdecl
#define GIANT_CORECLR_CALL __stdcall
constexpr const char* k_hostfxr_name = "hostfxr.dll";
#else
using char_t = char;
#define GIANT_HOSTFXR_CALL
#define GIANT_CORECLR_CALL
#if defined(__APPLE__)
constexpr const char* k_hostfxr_name = "libhostfxr.dylib";
#else
constexpr const char* k_hostfxr_name = "libhostfxr.so";
#endif
#endif

struct HostfxrInitializeParameters {
    usize size;
    const char_t* host_path;
    const char_t* dotnet_root;
};
using HostfxrInitializeForRuntimeConfig = std::int32_t(GIANT_HOSTFXR_CALL*)(
    const char_t* runtime_config_path, const HostfxrInitializeParameters* parameters,
    void** host_context);
using HostfxrGetRuntimeDelegate = std::int32_t(GIANT_HOSTFXR_CALL*)(void* host_context,
                                                                    std::int32_t type,
                                                                    void** delegate);
using HostfxrClose = std::int32_t(GIANT_HOSTFXR_CALL*)(void* host_context);
using LoadAssemblyAndGetFunctionPointer = int(GIANT_CORECLR_CALL*)(
    const char_t* assembly_path, const char_t* type_name, const char_t* method_name,
    const char_t* delegate_type_name, void* reserved, void** delegate);
constexpr std::int32_t k_hdt_load_assembly_and_get_function_pointer = 5;
const char_t* const k_unmanaged_callers_only = reinterpret_cast<const char_t*>(static_cast<std::intptr_t>(-1));

// --- What the managed side calls back into (NativeApi in NativeHost.cs). ---
struct NativeApi {
    int (*execute)(const char* name, const char* args, char** reply);
    void (*log)(int level, const char* text);
    void (*free_string)(char* text);
    // The garbage-free path (Engine.Call): name and arguments as UTF-8 with
    // lengths; the reply stays in the host's buffer until the next call.
    int (*execute_utf8)(const char* name, std::int32_t name_length, const char* args, std::int32_t args_length,
                        const char** reply, std::int32_t* reply_length);
};

// What MemoryReport fills (NativeManagedMemory in NativeHost.cs).
struct NativeManagedMemory {
    std::int64_t heap_bytes;
    std::int64_t committed_bytes;
    std::int64_t allocated_bytes;
    std::int32_t gen0;
    std::int32_t gen1;
    std::int32_t gen2;
    std::int32_t sets;
    std::int32_t lingering;
    std::int32_t scripts;
};
static_assert(sizeof(NativeManagedMemory) == 48, "NativeManagedMemory must match NativeHost.cs");

// What happened in the game, as the managed side reads it (NativeGameEvent in NativeHost.cs).
struct NativeGameEvent {
    const char* name = nullptr; // UTF-8, not ended by a zero
    const char* value = nullptr;
    std::int32_t name_length = 0;
    std::int32_t value_length = 0;
};
static_assert(sizeof(void*) != 8 || sizeof(NativeGameEvent) == 24, "NativeGameEvent must match NativeHost.cs");

// An event as the managed side reads it (NativePersonEvent in NativeHost.cs).
struct NativePersonEvent {
    u64 person;
    const char* behaviour; // UTF-8, not zero-terminated
    const char* from;
    const char* to;
    std::int32_t behaviour_length;
    std::int32_t from_length;
    std::int32_t to_length;
    double seconds;
};
static_assert(sizeof(void*) != 8 || (sizeof(NativePersonEvent) == 56 && offsetof(NativePersonEvent, behaviour_length) == 32 &&
                                     offsetof(NativePersonEvent, seconds) == 48),
              "NativePersonEvent must match NativeHost.cs");

// The command handler of the one host. Main thread only.
CommandHandler* g_commands = nullptr;

char* copy_string(const std::string& text) {
    auto* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out != nullptr) {
        std::memcpy(out, text.c_str(), text.size() + 1);
    }
    return out;
}

int native_execute(const char* name, const char* args, char** reply) {
    CommandReply result;
    if (g_commands == nullptr || !*g_commands) {
        result = {false, "scripts cannot run commands right now"};
    } else {
        result = (*g_commands)(name != nullptr ? name : "", args != nullptr ? args : "{}");
    }
    *reply = copy_string(result.text);
    return result.ok ? 0 : 1;
}

// The last reply of execute_utf8 (main thread only), kept for the script to read in place until the next call.
std::string g_reply;

int native_execute_utf8(const char* name, std::int32_t name_length, const char* args, std::int32_t args_length,
                        const char** reply, std::int32_t* reply_length) {
    const std::string_view n(name != nullptr && name_length > 0 ? name : "", name != nullptr && name_length > 0 ? static_cast<usize>(name_length) : 0);
    const std::string_view a = args != nullptr && args_length > 0 ? std::string_view(args, static_cast<usize>(args_length)) : std::string_view("{}");
    CommandReply result;
    if (g_commands == nullptr || !*g_commands) {
        result = {false, "scripts cannot run commands right now"};
    } else {
        result = (*g_commands)(n, a);
    }
    // (Kept until the next call, for the script to read in place. Native memory: the command itself
    // still allocates its parsed arguments and answer; only the scripts' garbage collector is spared.)
    g_reply.swap(result.text);
    *reply = g_reply.data();
    *reply_length = static_cast<std::int32_t>(std::min<usize>(g_reply.size(), 0x7fffffff));
    return result.ok ? 0 : 1;
}

void native_log(int level, const char* text) {
    const LogLevel l = level <= 0   ? LogLevel::trace
                       : level == 1 ? LogLevel::info
                       : level == 2 ? LogLevel::warning
                                    : LogLevel::error;
    log_message(l, "script", text != nullptr ? text : "");
}

void native_free_string(char* text) { std::free(text); }

// --- Loading libraries. ------------------------------------------------
void* open_library(const std::filesystem::path& path) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryW(path.c_str()));
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void* find_symbol(void* library, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}

// "10.0.14" style folder names, compared by number.
std::vector<int> version_parts(const std::string& name) {
    std::vector<int> parts;
    int current = 0;
    bool any = false;
    for (const char c : name) {
        if (c >= '0' && c <= '9') {
            if (current > 100'000'000) {
                break; // not a version folder; avoid int overflow
            }
            current = current * 10 + (c - '0');
            any = true;
        } else if (c == '.') {
            parts.push_back(current);
            current = 0;
        } else {
            break; // "-preview..." and the like
        }
    }
    if (any) {
        parts.push_back(current);
    }
    return parts;
}

std::filesystem::path find_hostfxr(const std::filesystem::path& root) {
    std::error_code error;
    std::filesystem::path best;
    std::vector<int> best_version;
    for (const auto& entry : std::filesystem::directory_iterator(root / "host" / "fxr", error)) {
        const auto version = version_parts(path_to_utf8(entry.path().filename()));
        const auto candidate = entry.path() / k_hostfxr_name;
        if (!version.empty() && version > best_version &&
            std::filesystem::exists(candidate, error)) {
            best = candidate;
            best_version = version;
        }
    }
    return best;
}

template <typename Fn>
Fn symbol(void* library, const char* name) {
    return reinterpret_cast<Fn>(find_symbol(library, name));
}

} // namespace

std::filesystem::path find_dotnet_root() {
    std::error_code error;
    if (auto env = environment_path("DOTNET_ROOT"); !env.empty()) {
        return env;
    }
    std::vector<std::filesystem::path> candidates;
#if defined(_WIN32)
    if (auto program_files = environment_path("ProgramFiles"); !program_files.empty()) {
        candidates.emplace_back(program_files / "dotnet");
    }
    candidates.emplace_back("C:/Program Files/dotnet");
    const wchar_t* exe = L"dotnet.exe";
    const wchar_t separator = L';';
#else
    candidates = {"/usr/lib/dotnet", "/usr/share/dotnet", "/usr/local/share/dotnet",
                  "/opt/dotnet"};
    if (auto home = environment_path("HOME"); !home.empty()) {
        candidates.emplace_back(home / ".dotnet");
    }
    const char* exe = "dotnet";
    const char separator = ':';
#endif
    for (const auto& candidate : candidates) {
        if (!find_hostfxr(candidate).empty()) {
            return candidate;
        }
    }
    // Last, the folder of `dotnet` on the PATH (following symlinks).
    if (const auto path = environment_path("PATH"); !path.empty()) {
        const auto all = path.native();
        usize start = 0;
        while (start <= all.size()) {
            const usize end = std::min(all.find(separator, start), all.size());
            const std::filesystem::path dir = all.substr(start, end - start);
            const auto program = dir / exe;
            if (!dir.empty() && std::filesystem::exists(program, error)) {
                const auto real = std::filesystem::canonical(program, error);
                if (!error && !find_hostfxr(real.parent_path()).empty()) {
                    return real.parent_path();
                }
            }
            start = end + 1;
        }
    }
    return {};
}

bool has_dotnet(const std::filesystem::path& root) { return !root.empty() && !find_hostfxr(root).empty(); }

std::vector<std::filesystem::path> dotnet_runtime_files(const std::filesystem::path& root, int major) {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    const fs::path host = root.empty() ? fs::path() : find_hostfxr(root);
    if (host.empty()) return out;
    std::error_code error;
    fs::path runtime;
    std::vector<int> best;
    for (const auto& entry : fs::directory_iterator(root / "shared" / "Microsoft.NETCore.App", error)) {
        const std::string name = path_to_utf8(entry.path().filename());
        const auto version = version_parts(name);
        // (Not a preview: a game is handed to others.)
        if (version.empty() || version.front() != major || name.find('-') != std::string::npos || !(version > best)) continue;
        runtime = entry.path();
        best = version;
    }
    if (runtime.empty()) return out;
    for (const fs::path& folder : {host.parent_path(), runtime}) {
        for (const auto& entry : fs::recursive_directory_iterator(folder, error)) {
            std::error_code kind;
            if (entry.is_regular_file(kind)) out.push_back(entry.path().lexically_relative(root));
        }
        if (error) return {};
    }
    for (const char* words : {"LICENSE.txt", "ThirdPartyNotices.txt"}) {
        if (fs::is_regular_file(root / words, error)) out.emplace_back(words);
    }
    std::sort(out.begin(), out.end());
    return out;
}

struct ScriptHost::Api {
    int (*initialize)(const NativeApi* api, int size) = nullptr;
    int (*load_scripts)(const char* path) = nullptr;
    int (*reload_scripts)(const char* path) = nullptr;
    int (*update)(float delta_seconds) = nullptr;
    int (*unload_scripts)() = nullptr;
    int (*add_scripts)(const char* path) = nullptr;
    int (*unload_added_scripts)() = nullptr;
    int (*running_script_count)() = nullptr;
    int (*person_events)(const NativePersonEvent* events, int count, int size) = nullptr;
    int (*game_events)(const NativeGameEvent* events, int count, int size) = nullptr;
    int (*memory_report)(NativeManagedMemory* report, int size) = nullptr;
    // What person_events hands over: made once, and grown to the most ever told at a time.
    std::vector<NativePersonEvent> events;
    std::vector<NativeGameEvent> happened;
    std::string names;
    bool events_failed = false;
    CommandHandler commands;
    NativeApi native{};
    LoadAssemblyAndGetFunctionPointer load = nullptr;
};

ScriptHost::ScriptHost(ConstructKey, std::unique_ptr<Api> api) : m_api(std::move(api)) {}

std::unique_ptr<ScriptHost> ScriptHost::create(const ScriptHostDesc& desc) {
    static std::atomic<bool> created{false};
    if (created.exchange(true)) {
        log_error("script", ".NET can only be started once per process");
        return nullptr;
    }

    const std::filesystem::path root = desc.dotnet_root.empty() ? find_dotnet_root() : desc.dotnet_root;
    const std::filesystem::path hostfxr = root.empty() ? std::filesystem::path() : find_hostfxr(root);
    if (hostfxr.empty()) {
        log_error("script", "C# scripts need the .NET 10 runtime, which was not found. Install it "
                            "from https://dotnet.microsoft.com/download/dotnet/10.0 or set DOTNET_ROOT.");
        return nullptr;
    }
    void* library = open_library(hostfxr);
    if (library == nullptr) {
        log_error("script", "could not load " + path_to_utf8(hostfxr));
        return nullptr;
    }
    // The library stays loaded for the life of the process: .NET cannot be
    // unloaded once started.
    const auto init = symbol<HostfxrInitializeForRuntimeConfig>(
        library, "hostfxr_initialize_for_runtime_config");
    const auto get_delegate =
        symbol<HostfxrGetRuntimeDelegate>(library, "hostfxr_get_runtime_delegate");
    const auto close = symbol<HostfxrClose>(library, "hostfxr_close");
    if (init == nullptr || get_delegate == nullptr || close == nullptr) {
        log_error("script", "hostfxr is missing the hosting functions; .NET is too old");
        return nullptr;
    }

    const std::filesystem::path config = desc.managed_dir / "Giant.Scripting.runtimeconfig.json";
    const std::filesystem::path assembly = desc.managed_dir / "Giant.Scripting.dll";
    std::error_code error;
    if (!std::filesystem::exists(config, error) || !std::filesystem::exists(assembly, error)) {
        log_error("script", "the engine's C# API is missing from " + path_to_utf8(desc.managed_dir));
        return nullptr;
    }

    const std::filesystem::path::string_type root_string = root.native();
    HostfxrInitializeParameters params{sizeof(HostfxrInitializeParameters), nullptr,
                                       root_string.c_str()};
    void* context = nullptr;
    const std::int32_t rc = init(config.c_str(), &params, &context);
    if (rc < 0 || context == nullptr) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned>(rc));
        log_error("script", std::string("could not start .NET (") + code +
                                "); is the .NET 10 runtime installed?");
        if (context != nullptr) {
            close(context);
        }
        return nullptr;
    }
    void* load_raw = nullptr;
    const std::int32_t delegate_rc =
        get_delegate(context, k_hdt_load_assembly_and_get_function_pointer, &load_raw);
    close(context);
    if (delegate_rc < 0 || load_raw == nullptr) {
        log_error("script", "could not get the .NET loader");
        return nullptr;
    }
    const auto load = reinterpret_cast<LoadAssemblyAndGetFunctionPointer>(load_raw);

#if defined(_WIN32)
    const wchar_t* type_name = L"Giant.NativeHost, Giant.Scripting";
#define GIANT_NAME(x) L##x
#else
    const char* type_name = "Giant.NativeHost, Giant.Scripting";
#define GIANT_NAME(x) x
#endif
    auto api = std::make_unique<Api>();
    api->load = load;
    bool ok = true;
    const auto get = [&](const char_t* method, auto& out) {
        void* fn = nullptr;
        const int status = load(assembly.c_str(), type_name, method, k_unmanaged_callers_only,
                                nullptr, &fn);
        if (status < 0 || fn == nullptr) {
            ok = false;
            return;
        }
        out = reinterpret_cast<std::remove_reference_t<decltype(out)>>(fn);
    };
    get(GIANT_NAME("Initialize"), api->initialize);
    get(GIANT_NAME("LoadScripts"), api->load_scripts);
    get(GIANT_NAME("ReloadScripts"), api->reload_scripts);
    get(GIANT_NAME("Update"), api->update);
    get(GIANT_NAME("UnloadScripts"), api->unload_scripts);
    get(GIANT_NAME("AddScripts"), api->add_scripts);
    get(GIANT_NAME("UnloadAddedScripts"), api->unload_added_scripts);
    get(GIANT_NAME("RunningScriptCount"), api->running_script_count);
    get(GIANT_NAME("PersonEvents"), api->person_events);
    get(GIANT_NAME("GameEvents"), api->game_events);
    get(GIANT_NAME("MemoryReport"), api->memory_report);
#undef GIANT_NAME
    if (!ok) {
        log_error("script", "Giant.Scripting.dll does not match this engine build");
        return nullptr;
    }

    api->commands = desc.commands;
    api->native = {&native_execute, &native_log, &native_free_string, &native_execute_utf8};
    if (api->initialize(&api->native, static_cast<int>(sizeof(NativeApi))) != 0) {
        log_error("script", "Giant.Scripting.dll does not match this engine build");
        return nullptr;
    }
    auto host = std::make_unique<ScriptHost>(ConstructKey{}, std::move(api));
    g_commands = &host->m_api->commands;
    log_info("script", ".NET started from " + path_to_utf8(root));
    return host;
}

ScriptHost::~ScriptHost() {
    unload_added_scripts();
    unload_scripts();
    g_commands = nullptr;
}

// (The managed side's answers: 0 loaded, 2 not loaded and the scripts before it run on, else none is loaded.)
bool ScriptHost::load_scripts(const std::filesystem::path& assembly) {
    const int answer = m_api->load_scripts(path_to_utf8(assembly).c_str());
    m_kept = answer == 2;
    return answer == 0;
}

bool ScriptHost::reload_scripts(const std::filesystem::path& assembly) {
    const int answer = m_api->reload_scripts(path_to_utf8(assembly).c_str());
    m_kept = answer == 2;
    return answer == 0;
}

void ScriptHost::update(float delta_seconds) { m_api->update(delta_seconds); }

void ScriptHost::game_events(std::span<const GameEvent> events) {
    const usize count = std::min(events.size(), k_most_game_events);
    if (count == 0) return;
    // (Copied first, as in person_events: a script may run commands that change what these were views of.)
    std::string& names = m_api->names;
    std::vector<NativeGameEvent>& out = m_api->happened;
    names.clear();
    out.clear();
    for (usize i = 0; i < count; ++i) names.append(events[i].name).append(events[i].value);
    const char* at = names.data();
    for (usize i = 0; i < count; ++i) {
        NativeGameEvent e{};
        e.name = at;
        e.name_length = static_cast<std::int32_t>(events[i].name.size());
        e.value = at += events[i].name.size();
        e.value_length = static_cast<std::int32_t>(events[i].value.size());
        at += events[i].value.size();
        out.push_back(e);
    }
    if (m_api->game_events(out.data(), static_cast<int>(count), static_cast<int>(sizeof(NativeGameEvent))) != 0 && !m_api->events_failed) {
        m_api->events_failed = true;
        log_error("script", "scripts could not be told what happened (see above, or Giant.Scripting.dll does not match this engine build)");
    }
}

void ScriptHost::person_events(std::span<const PersonEvent> events) {
    const usize count = std::min(events.size(), k_most_person_events);
    if (count == 0) {
        return;
    }
    // The names, one after another; then where each is (the text no longer moves).
    std::string& names = m_api->names;
    std::vector<NativePersonEvent>& out = m_api->events;
    names.clear();
    out.clear();
    for (usize i = 0; i < count; ++i) {
        names.append(events[i].behaviour).append(events[i].from).append(events[i].to);
    }
    const char* at = names.data();
    const auto take = [&at](std::string_view text, std::int32_t& length) {
        const char* here = at;
        at += text.size();
        length = static_cast<std::int32_t>(text.size());
        return here;
    };
    for (usize i = 0; i < count; ++i) {
        NativePersonEvent e{};
        e.person = events[i].person;
        e.behaviour = take(events[i].behaviour, e.behaviour_length);
        e.from = take(events[i].from, e.from_length);
        e.to = take(events[i].to, e.to_length);
        e.seconds = events[i].seconds;
        out.push_back(e);
    }
    if (m_api->person_events(out.data(), static_cast<int>(count), static_cast<int>(sizeof(NativePersonEvent))) != 0 &&
        !m_api->events_failed) {
        m_api->events_failed = true; // (said once: it would be said each frame)
        log_error("script", "scripts could not be told what people did (see above, or Giant.Scripting.dll does not match this engine build)");
    }
}

void ScriptHost::unload_scripts() { m_api->unload_scripts(); }

bool ScriptHost::add_scripts(const std::filesystem::path& assembly) {
    return m_api->add_scripts(path_to_utf8(assembly).c_str()) == 0;
}

void ScriptHost::unload_added_scripts() { m_api->unload_added_scripts(); }

void* ScriptHost::function(const std::filesystem::path& assembly, std::string_view type, std::string_view method) {
    // (ASCII names: each character is itself in the host's character type.)
    const std::basic_string<char_t> type_name(type.begin(), type.end());
    const std::basic_string<char_t> method_name(method.begin(), method.end());
    void* fn = nullptr;
    const int status = m_api->load(assembly.c_str(), type_name.c_str(), method_name.c_str(), k_unmanaged_callers_only,
                                   nullptr, &fn);
    if (status < 0 || fn == nullptr) {
        log_error("script", "could not find " + std::string(method) + " of " + std::string(type) + " in " +
                                path_to_utf8(assembly));
        return nullptr;
    }
    return fn;
}

u32 ScriptHost::running_scripts() const {
    return static_cast<u32>(std::max(m_api->running_script_count(), 0));
}

ManagedMemory ScriptHost::memory() const {
    NativeManagedMemory native{};
    if (m_api->memory_report(&native, static_cast<int>(sizeof(native))) != 0) {
        return {};
    }
    ManagedMemory out;
    out.known = true;
    out.heap_bytes = static_cast<u64>(std::max<std::int64_t>(native.heap_bytes, 0));
    out.committed_bytes = static_cast<u64>(std::max<std::int64_t>(native.committed_bytes, 0));
    out.allocated_bytes = static_cast<u64>(std::max<std::int64_t>(native.allocated_bytes, 0));
    out.collections = {static_cast<u32>(std::max(native.gen0, 0)), static_cast<u32>(std::max(native.gen1, 0)),
                       static_cast<u32>(std::max(native.gen2, 0))};
    out.sets = static_cast<u32>(std::max(native.sets, 0));
    out.lingering_sets = static_cast<u32>(std::max(native.lingering, 0));
    out.scripts = static_cast<u32>(std::max(native.scripts, 0));
    return out;
}

} // namespace giant::script
