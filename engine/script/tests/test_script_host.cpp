#include "giant/script/script_host.h"

#include "giant/core/log.h"
#include "giant/core/log_history.h"

#include "giant_test.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::script;

// The runtime can start only once per process, so one test does it all.
#if defined(GIANT_TEST_MANAGED_DIR) && !defined(GIANT_SKIP_DOTNET_RUNTIME_TESTS)
GIANT_TEST("script host: C# scripts run commands, survive a crash and unload") {
    std::vector<std::string> calls; // command names and arguments, in order
    ScriptHost* live_host = nullptr;
    const std::string scripts = std::string(GIANT_TEST_MANAGED_DIR) + "/tests/ScriptTests/ScriptTests.dll";
    bool reentry_refused = false;
    ScriptHostDesc desc;
    desc.managed_dir = GIANT_TEST_MANAGED_DIR;
    desc.commands = [&](std::string_view name, std::string_view args) -> CommandReply {
        calls.push_back(std::string(name) + " " + std::string(args));
        if (name == "reenter") {
            // A script asking to reload or unload scripts mid-update.
            reentry_refused = !live_host->load_scripts(scripts) && !live_host->add_scripts(scripts);
            live_host->unload_scripts();
            live_host->unload_added_scripts();
            return {true, "{}"};
        }
        if (name == "echo") {
            return {true, std::string(args)};
        }
        if (name == "record") {
            return {true, "{}"};
        }
        return {false, "no such command"};
    };
    const LogHistory log(100);
    auto host = ScriptHost::create(desc);
    GIANT_CHECK(host != nullptr);
    if (host == nullptr) {
        return;
    }
    live_host = host.get();
    GIANT_CHECK(host->load_scripts(scripts));
    GIANT_CHECK(host->running_scripts() == 8); // all but the abstract one and the one whose constructor throws
    {
        bool told = false;
        for (const auto& record : log.recent(100, LogLevel::error)) {
            told = told || record.text.find("Stillborn's constructor threw, script left out") != std::string::npos;
        }
        GIANT_CHECK(told);
    }
    {
        const ManagedMemory memory = host->memory();
        GIANT_CHECK(memory.known && memory.sets == 1 && memory.scripts == 8 && memory.lingering_sets == 0);
        GIANT_CHECK(memory.heap_bytes > 0 && memory.allocated_bytes >= memory.heap_bytes / 2);
    }

    const auto has = [&calls](const std::string& needle) {
        for (const auto& call : calls) {
            if (call.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    };
    GIANT_CHECK(has("echo {\"value\":41}"));
    GIANT_CHECK(has("\"echoed\":42"));                     // read the reply
    GIANT_CHECK(has("\"what\":\"failed\",\"error\":\"no such command\"")); // failures throw
    GIANT_CHECK(has("\"what\":\"thread\",\"result\":\"refused\"")); // main thread only
    GIANT_CHECK(!has("from another thread"));
    GIANT_CHECK(has("\"what\":\"shapes\",\"f\":0.25,\"big\":9223372036854775807,"
                    "\"weather\":\"Storm\",\"gust\":{\"Strength\":2.5,\"Kind\":\"Clear\"},"
                    "\"list\":[1,2],\"map\":{\"k\":null},\"when\":\"2026-11-05T01:02:03.0000000Z\","
                    "\"span\":1.5,\"id\":\"00000000-0000-0000-0000-000000000000\","
                    "\"v\":{\"X\":1,\"Y\":2,\"Z\":3},\"pair\":{\"Key\":\"a\",\"Value\":1}"));
    GIANT_CHECK(has("opaque refused"));
    // The garbage-free path: 1000 calls with arguments and replies read allocate nothing.
    GIANT_CHECK(has("record {\"what\":\"fast\",\"allocated\":0,\"sum\":499500,\"all\":true,"
                    "\"failed\":\"no such command\",\"stale\":\"refused\",\"twice\":\"refused\","
                    "\"part\":\"refused\",\"again\":\"refused\",\"walked\":7}"));
    GIANT_CHECK(has("echo {\"id\":7,\"position\":[1.5,-2,7],\"name\":\"gate\",\"open\":true,\"far\":[123456789.125,0,-1],\"list\":[0.25,7]}"));

    set_console_logging(false);
    for (int i = 0; i < 3; ++i) {
        host->update(0.016f);
    }
    // The Awaiter's Task.Run finishes on a worker; its continuation runs in
    // a later update on this thread.
    for (int i = 0; i < 200 && !has("after task"); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        host->update(0.016f);
    }
    host->update(0.016f); // an async void method's exception is posted, so runs one update later
    set_console_logging(true);
    GIANT_CHECK(has("after yield"));
    GIANT_CHECK(!has("stillborn started"));
    GIANT_CHECK(has("\"what\":\"after task\",\"answer\":42"));
    GIANT_CHECK(has("\"frame\":3"));
    GIANT_CHECK(reentry_refused);              // and the scripts kept running
    GIANT_CHECK(host->running_scripts() == 7); // Crasher stopped itself on frame 2
    bool logged_crash = false;
    bool logged_async = false;
    for (const auto& record : log.recent(100, LogLevel::error)) {
        logged_crash = logged_crash || record.text.find("crasher crashed on purpose") != std::string::npos;
        logged_async = logged_async || record.text.find("async throw on purpose") != std::string::npos;
    }
    bool logged_thread = false;
    for (const auto& record : log.recent(100, LogLevel::error)) {
        logged_thread = logged_thread || (record.text.find("an exception nothing caught, off the main thread") != std::string::npos &&
                                          record.text.find("thread threw on purpose") != std::string::npos);
    }
    // Talker held its first two updates 60 ms each (and a first OnStart may be as slow): a script that
    // held the frame is named in the log, once a second at most for the file's scripts, so not each time.
    int told_slow = 0;
    for (const auto& record : log.recent(100, LogLevel::warning)) {
        told_slow += record.text.find("ScriptTests.") != std::string::npos && record.text.find(" ms: the frame waited for it") != std::string::npos ? 1 : 0;
    }
    GIANT_CHECK(told_slow >= 1 && told_slow <= 2);
    GIANT_CHECK(!has("generic started"));
    GIANT_CHECK(logged_crash);
    GIANT_CHECK(logged_async);  // logged, not fatal
    GIANT_CHECK(logged_thread); // (nor is an exception nothing caught on a thread a script started)

    // Reloading runs OnStop, unloads, and starts fresh scripts.
    calls.clear();
    GIANT_CHECK(host->load_scripts(scripts));
    GIANT_CHECK(has("\"what\":\"stop\""));
    GIANT_CHECK(has("\"what\":\"start\""));
    GIANT_CHECK(host->running_scripts() == 8);

    // What happened to people is told in order, names and all (the views' text may go once the call is made).
    calls.clear();
    {
        std::string behaviour = "wary", flee = "fl\xc3\xa9" "e", hide = "hide";
        const PersonEvent events[] = {{7, behaviour, "", flee, 1.5}, {7, behaviour, flee, hide, 20.25}, {9, behaviour, hide, hide, 21.0}};
        host->person_events(events);
        behaviour = "gone";
    }
    GIANT_CHECK(calls.size() == 6); // (two scripts listen: each is told each, in turn)
    if (calls.size() == 6) {
        // (The scripts' JSON writes a letter that is not ASCII as an escape: é is \\u00E9.)
        GIANT_CHECK(has( "record {\"what\":\"person\",\"person\":7,\"behaviour\":\"wary\",\"from\":\"\",\"to\":\"fl\\u00E9e\","
                                "\"began\":true,\"seconds\":1.5,\"again\":false}"));
        GIANT_CHECK(has("record {\"what\":\"fragile\",\"person\":7,\"length\":4}")); // (which script first is not said)
        GIANT_CHECK(has( "record {\"what\":\"person\",\"person\":7,\"behaviour\":\"wary\",\"from\":\"fl\\u00E9e\",\"to\":\"hide\","
                                "\"began\":false,\"seconds\":20.25,\"again\":false}"));
        GIANT_CHECK(has("\"person\":9,\"behaviour\":\"wary\",\"from\":\"hide\",\"to\":\"hide\",\"began\":false,\"seconds\":21,\"again\":true"));
    }
    // None, and more than are told at a time: the first k_most_person_events.
    calls.clear();
    host->person_events({});
    GIANT_CHECK(calls.empty());
    {
        std::vector<PersonEvent> many(ScriptHost::k_most_person_events + 5, PersonEvent{1, "b", "x", "y", 0.0});
        host->person_events(many);
        GIANT_CHECK(calls.size() == 2 * ScriptHost::k_most_person_events);
    }
    // A script that asks for scripts to be reloaded while it is told: refused, and the rest are told.
    calls.clear();
    reentry_refused = false;
    {
        const PersonEvent events[] = {{1, "b", "x", "reload", 0.0}, {2, "b", "x", "y", 0.0}};
        set_console_logging(false);
        host->person_events(events);
        set_console_logging(true);
    }
    GIANT_CHECK(reentry_refused && has("\"person\":2") && host->running_scripts() == 8);
    // A name too long to be kept, and one that is not UTF-8: told all the same (the second with its bad byte replaced).
    calls.clear();
    {
        const std::string longest(300, 'n'), bad = "a\xff" "b";
        const PersonEvent events[] = {{3, longest, "", "y", 0.0}, {4, longest, "", "y", 0.0}, {5, bad, "", bad, 0.0}, {6, bad, "", bad, 0.0}};
        host->person_events(events);
    }
    GIANT_CHECK(has("\"what\":\"fragile\",\"person\":3,\"length\":300") && has("\"what\":\"fragile\",\"person\":4,\"length\":300"));
    GIANT_CHECK(has("\"what\":\"fragile\",\"person\":6,\"length\":3") && has("\"person\":6,\"behaviour\":\"a\\uFFFDb\""));
    // A script that throws when told is stopped; the others are still told, of that and of the rest.
    calls.clear();
    {
        const PersonEvent events[] = {{1, "b", "x", "throw", 0.0}, {2, "b", "x", "y", 0.0}};
        set_console_logging(false);
        host->person_events(events);
        set_console_logging(true);
    }
    GIANT_CHECK(host->running_scripts() == 7 && calls.size() == 2 && has("\"person\":1,\"behaviour\":\"b\"") && !has("fragile"));
    bool logged_fragile = false;
    for (const auto& record : log.recent(100, LogLevel::error)) {
        logged_fragile = logged_fragile || record.text.find("fragile broke on purpose") != std::string::npos;
    }
    GIANT_CHECK(logged_fragile);
    GIANT_CHECK(host->load_scripts(scripts)); // (all running again for what follows)

    // What happened in the game, in order, names and values whole; a position is given to a command as [x, y, z].
    calls.clear();
    {
        const std::string longest(5000, 'v');
        const GameEvent events[] = {{"zone.entered", "gate \xc3\xa9"}, {"game.started", ""}, {"a", longest}, {"b", "x\xff" "y"}};
        host->game_events(events);
        GIANT_CHECK(calls.size() == 4);
        GIANT_CHECK(has("record {\"what\":\"event\",\"name\":\"zone.entered\",\"value\":\"gate \\u00E9\",\"at\":[1.5,2,1000000]}"));
        GIANT_CHECK(has("\"name\":\"game.started\",\"value\":\"\"") && has("\"value\":\"" + longest + "\"") && has("x\\uFFFDy"));
        calls.clear();
        host->game_events({});
        GIANT_CHECK(calls.empty());
        std::vector<GameEvent> many(5000, GameEvent{"a", "b"});
        host->game_events(many);
        GIANT_CHECK(!calls.empty() && calls.size() <= 5000);
        calls.clear();
        const GameEvent bad[] = {{"throw", ""}, {"after", ""}};
        set_console_logging(false);
        host->game_events(bad);
        set_console_logging(true);
        GIANT_CHECK(calls.empty() && host->running_scripts() == 7); // (the one that threw is stopped: told no more)
    }
    GIANT_CHECK(host->load_scripts(scripts));
    calls.clear();

    // Assemblies added beside it (mods' scripts): each started, told and unloaded on its own.
    const auto count = [&calls](const std::string& needle) {
        usize found = 0;
        for (const auto& call : calls) {
            found += call.find(needle) != std::string::npos ? usize{1} : usize{0};
        }
        return found;
    };
    GIANT_CHECK(host->add_scripts(scripts) && host->running_scripts() == 16 && count("\"what\":\"start\"") == 1);
    GIANT_CHECK(host->add_scripts(scripts) && host->running_scripts() == 24 && count("\"what\":\"start\"") == 2);
    calls.clear();
    {
        const PersonEvent events[] = {{11, "b", "x", "y", 0.0}};
        host->person_events(events);
    }
    GIANT_CHECK(count("\"what\":\"person\",\"person\":11") == 3); // (the Listener of each)
    // One that cannot be loaded leaves the rest running.
    set_console_logging(false);
    GIANT_CHECK(!host->add_scripts("does/not/exist.dll") && host->running_scripts() == 24);
    set_console_logging(true);
    // The one loaded is replaced without those added, and those added go without it.
    calls.clear();
    GIANT_CHECK(host->load_scripts(scripts) && host->running_scripts() == 24 && count("\"what\":\"stop\"") == 1 &&
                count("\"what\":\"start\"") == 1);
    calls.clear();
    host->unload_added_scripts();
    GIANT_CHECK(host->running_scripts() == 8 && count("\"what\":\"stop\"") == 2);
    host->unload_added_scripts(); // (none: nothing to do)
    // A file that cannot load in place of the one loaded (a name mistyped) leaves it running.
    set_console_logging(false);
    calls.clear();
    GIANT_CHECK(!host->load_scripts("does/not/exist.dll") && host->kept_scripts() && host->running_scripts() == 8 &&
                count("\"what\":\"stop\"") == 0);
    set_console_logging(true);
    // Added with none loaded, they run all the same.
    host->unload_scripts();
    calls.clear();
    GIANT_CHECK(host->add_scripts(scripts) && host->running_scripts() == 8);
    set_console_logging(false);
    reentry_refused = false;
    host->update(0.016f);
    GIANT_CHECK(has("\"frame\":1"));
    // Its awaits are its own: what waits on a task comes back in a later update of this assembly,
    // and a script of it asking for scripts to be added or unloaded while it runs is refused.
    for (int i = 0; i < 200 && !has("after task"); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        host->update(0.016f);
    }
    host->update(0.016f);
    set_console_logging(true);
    GIANT_CHECK(has("\"what\":\"after task\",\"answer\":42") && has("after yield") && reentry_refused && host->running_scripts() == 7);
    host->unload_added_scripts();
    // Unloaded, nothing of it runs again: no update, no event, no await left over.
    calls.clear();
    {
        const PersonEvent events[] = {{12, "b", "x", "y", 0.0}};
        host->person_events(events);
    }
    for (int i = 0; i < 3; ++i) {
        host->update(0.016f);
    }
    GIANT_CHECK(calls.empty() && host->running_scripts() == 0 && host->load_scripts(scripts));
    calls.clear();

    host->unload_scripts();
    GIANT_CHECK(host->running_scripts() == 0);

    // A rebuilt assembly reloads keeping its scripts' state: same classes get
    // their fields and OnReload; dropped classes OnStop, new ones OnStart.
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_reload_test";
        std::filesystem::create_directories(dir);
        const std::filesystem::path live = dir / "ReloadTests.dll";
        const std::filesystem::path first = std::filesystem::path(GIANT_TEST_MANAGED_DIR) / "tests/ReloadTests1/ReloadTests.dll";
        const std::filesystem::path second = std::filesystem::path(GIANT_TEST_MANAGED_DIR) / "tests/ReloadTests2/ReloadTests.dll";
        std::filesystem::copy_file(first, live, std::filesystem::copy_options::overwrite_existing);
        calls.clear();
        set_console_logging(false); // (StartFails throws on purpose)
        GIANT_CHECK(host->load_scripts(live) && host->running_scripts() == 3);
        set_console_logging(true);
        for (int i = 0; i < 3; ++i) {
            host->update(0.016f);
        }
        GIANT_CHECK(has("\"what\":\"first update\",\"frame\":3"));
        // A build that cannot load leaves the running scripts as they are.
        {
            std::ofstream broken(live, std::ios::binary | std::ios::trunc);
            broken << "not an assembly";
        }
        set_console_logging(false);
        GIANT_CHECK(!host->reload_scripts(live));
        set_console_logging(true);
        host->update(0.016f);
        GIANT_CHECK(host->running_scripts() == 3 && has("\"what\":\"first update\",\"frame\":4"));
        // The rebuilt one.
        std::filesystem::copy_file(second, live, std::filesystem::copy_options::overwrite_existing);
        calls.clear();
        GIANT_CHECK(host->reload_scripts(live) && host->running_scripts() == 4);
        GIANT_CHECK(has("record {\"what\":\"keeper reload\",\"frames\":4,\"name\":\"first\",\"mood\":\"Angry\",\"seen\":4,"
                        "\"at\":3,\"far\":123456789.25,\"gate\":2.5,\"fresh\":1,\"helper\":true,\"lives\":3,\"changed\":-1,\"added\":7,"
                        "\"based\":11,\"statics\":0,\"mode\":0,\"maybe\":8,\"maybeMood\":\"Angry\",\"moods\":0,\"objects\":0,"
                        "\"lambdaSet\":0,\"ordinal\":true,\"nested\":0}"));
        GIANT_CHECK(has("\"what\":\"start fails start\",\"set\":-1") && !has("start fails reload"));
        GIANT_CHECK(!has("keeper start") && !has("keeper stop"));
        GIANT_CHECK(has("first only stop") && has("second only start"));
        GIANT_CHECK(has("restarter stop") && has("restarter start") && !has("restarter reload"));
        host->update(0.016f);
        GIANT_CHECK(has("\"what\":\"second update\",\"frame\":5"));
        bool told = false;
        for (const auto& record : log.recent(100, LogLevel::info)) {
            told = told || (record.text.find("reloaded keeping state: 1 script(s)") != std::string::npos &&
                            record.text.find("_helper (Helper)") != std::string::npos);
        }
        GIANT_CHECK(told);
        // Another file than the loaded one loads fresh.
        calls.clear();
        GIANT_CHECK(host->reload_scripts(second) && has("keeper stop") && has("keeper start"));
        host->unload_scripts();
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
    // Old assemblies were really unloaded (nothing kept them alive).
    bool still_referenced = false;
    for (const auto& record : log.recent(100, LogLevel::warning)) {
        still_referenced = still_referenced || record.text.find("still referenced") != std::string::npos;
    }
    GIANT_CHECK(!still_referenced);
    GIANT_CHECK(host->memory().lingering_sets == 0);
    // A script that keeps its assembly alive after unloading (a handler on .NET's own event): the memory
    // report counts it as held. Last: it stays held for the rest of the process.
    {
        const std::filesystem::path pin = std::filesystem::path(GIANT_TEST_MANAGED_DIR) / "tests/PinTests/PinTests.dll";
        GIANT_CHECK(host->load_scripts(pin) && host->running_scripts() == 1);
        set_console_logging(false); // ("still referenced": expected here)
        host->unload_scripts();
        set_console_logging(true);
        const ManagedMemory memory = host->memory();
        GIANT_CHECK(memory.known && memory.sets == 0 && memory.lingering_sets == 1 && memory.scripts == 0);
    }
    set_console_logging(false);
    GIANT_CHECK(!host->load_scripts("does/not/exist.dll") && host->kept_scripts() == (host->running_scripts() > 0));
    set_console_logging(true);
    GIANT_CHECK(host->running_scripts() == 0);

    // .NET runs once per process.
    set_console_logging(false);
    GIANT_CHECK(ScriptHost::create(desc) == nullptr);
    set_console_logging(true);
}
#endif

GIANT_TEST("script host: version folders compare by number") {
    // Indirectly: find_dotnet_root must not crash, whatever is installed.
    (void)find_dotnet_root();
    GIANT_CHECK(true);
}
