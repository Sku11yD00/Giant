// The File menu: a new scene, opening a world, saving, bringing files in, and
// leaving. Each entry runs a command (open_world, save_world, import_assets).
//
// "Open world" lists the worlds in the working folder, with "Another folder..."
// for the system's own dialog (a world is picked by its world.json). A world
// with changes not saved yet is not closed without a question.
//
// More entries of a system's own go between "Import files..." and "Quit":
//
//   menu.add({"Snapshots", "Take a snapshot of memory.", [&] { run("take_snapshot"); }});
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

struct EditorState;
struct AssetIndex;

// The worlds in the working folder, by path ("worlds/town"), from the Assets panel's own list of its files
// (kept by a worker: a menu never waits for the disk).
std::vector<std::string> worlds_of(const AssetIndex& index);

class FileMenu {
public:
    // What the menu needs of the panels.
    struct Work {
        std::function<bool()> unsaved;              // there is work that would be lost
        std::function<bool()> save;                 // keeps the open world; false (and said why) when it cannot
        std::function<bool()> in_world;             // the scene is the open world's: `save` is enough
        std::function<void()> save_as;              // asks for a folder to make the scene a world in
    };
    FileMenu(ai::CommandRegistry& commands, EditorState& state, Work work) : m_commands(commands), m_state(state), m_work(std::move(work)) {}

    struct Entry {
        std::string title;
        std::string about;
        std::function<void()> chosen;
        std::function<void()> inside; // a menu of its own, drawn by this (in place of `chosen`)
    };
    void add(Entry entry) { m_entries.push_back(std::move(entry)); }

    void draw_entries(); // the menu's inside
    // Each frame, menu open or not: takes what the system's dialog gave, and asks about unsaved changes.
    void draw();
    // An empty scene, asking first when the open world has work not saved.
    void fresh();
    // Opens a world, asking first when there is work not saved.
    void open(const std::string& folder);
    // Closing the editor: true when there is work not saved and the question is put up (its answer closes it, or not).
    bool ask_to_close();
    // The folder was given and the scene saved (Work::save_as): goes on with what was asked for; false: called off.
    void saved_as(bool saved);

private:
    bool run(const char* command, const ai::Json& args = ai::Json::object());
    enum class For : u8 { world, import };
    void choose(For what);

    void go_on();

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    Work m_work;
    std::vector<Entry> m_entries;
    std::vector<std::string> m_worlds; // as "Open world" was opened
    bool m_worlds_open = false;
    // What waits for the answer: opening this world, or closing the editor.
    enum class Then : u8 { nothing, open, close, fresh };
    Then m_then = Then::nothing;
    std::string m_world;
    bool m_ask_now = false; // the question is to be put up
    bool m_saving_as = false; // a folder for the scene is being asked for (Work::save_as), then on with `m_then`
    bool m_failed = false;  // saving did not work: said in the question
    // What the system's dialog gave (it answers later, maybe on another thread).
    struct Chosen {
        std::mutex mutex;
        std::vector<std::pair<For, std::filesystem::path>> files;
    };
    std::shared_ptr<Chosen> m_chosen = std::make_shared<Chosen>();
};

} // namespace giant::editor
