// The command layer. Every editor action is a named command with typed
// arguments (a JSON Schema), so people, the built-in assistant and outside AI
// tools such as Claude Code all drive the engine the same way. Commands that
// change something record how to undo it.
//
// Commands run on the thread that owns the registry (the editor's main
// thread). The registry is not thread-safe.
#pragma once

#include "giant/ai/json.h"
#include "giant/core/types.h"

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::ai {

// A picture a command returns (for example a screenshot), so the AI can see
// it. MCP clients show it as image content.
struct CommandImage {
    std::string mime_type; // "image/png"
    std::string data;      // the encoded file (raw bytes, not base64)
};

struct [[nodiscard]] CommandResult {
    bool ok = true;
    Json value = Json::object(); // the answer, on success
    std::string error;           // what went wrong, on failure
    std::vector<CommandImage> images;

    static CommandResult success(Json value = Json::object());
    static CommandResult failure(std::string error);
};

// One reversible change. `undo` puts things back as they were before the
// change; `redo` makes the change again. Neither may throw: if one does, the
// registry logs it and clears the whole history, since it no longer matches
// the state.
struct Change {
    std::function<void()> undo;
    std::function<void()> redo;
    // For what game logic does while a game is played (CommandRegistry::keep_play), when it is taken back:
    // its undo puts back the whole of what this names ("weather"), however often changes of the same name
    // came after it, so the first is enough to keep (a script sets the sky each frame). Null: each is kept.
    const char* whole = nullptr;
    // It changes entities through world::Scene only, which keeps them as they were itself.
    bool entities_only = false;
    // The command may be run again with the same arguments in place of its redo: only what it was told to
    // change is changed (set_entity), on the thing as it is then.
    bool run_again = false;
    // Its undo and redo put another scene there: a game being played ends first (PlayKeeper::end).
    bool ends_play = false;
    // Its redo is right as recorded unless the game played changed this too ("ground"): only then is the
    // command run again (run_again), which for a piece of land takes its time. Null: always run again.
    const char* part = nullptr;
    // What its undo puts back, and how that of a later change of the same part joins it: a game that digs all
    // day keeps each piece of ground once. False: it does not fit, and is kept on its own. Null: never joined.
    std::shared_ptr<void> kept{};
    bool (*join)(void* earlier, void* later) = nullptr;
};

class CommandContext {
public:
    // Records a change the command just made. If the command then fails,
    // recorded changes are undone (newest first), so a command either fully
    // happens or not at all.
    void record(Change change);

    std::vector<Change>& changes() { return m_changes; }

    // What a run again (Change::run_again) is given in place of the arguments: for a command that filled in
    // what was left out from the view, the player or a tool, which are others by then.
    void again_with(Json args) { m_again = std::move(args); }

    // The run's merge group (ExecuteOptions::merge_group; 0 for none).
    u64 merge_group() const { return m_merge_group; }
    // Whether what this run records joins the newest undo step (the same
    // command and merge group, recorded in the history, nothing to redo).
    // A command may then keep one copy of its state per step (a stroke)
    // instead of one per run.
    bool merging() const { return m_merging; }
    // While a game is played: it changed something since that step's last run, so what this run keeps of how
    // things were is not that step's (a brush drag begins another record; the step stays one).
    bool game_between() const { return m_game_between; }

private:
    friend class CommandRegistry;
    std::vector<Change> m_changes;
    u64 m_merge_group = 0;
    bool m_merging = false;
    bool m_game_between = false;
    Json m_again; // null: the arguments
};

struct CommandDesc {
    // Letters, digits and underscores, starting with a letter, at most 64
    // characters (what MCP clients accept as a tool name).
    std::string name;
    // One or two sentences for the AI: what it does, and anything surprising.
    std::string description;
    // JSON Schema for the arguments, checked before `run`. Must be an object
    // schema (MCP requires it). Give integer fields a minimum and maximum
    // before converting them to C++ integer types.
    Json input_schema = Json{{"type", "object"}, {"additionalProperties", false}};
    // Changes nothing (safe to call any time). Read-only commands may not
    // record changes.
    bool read_only = false;
    std::function<CommandResult(const Json& args, CommandContext& context)> run;
};

struct ExecuteOptions {
    // Consecutive runs of the same command with the same non-zero group
    // become one undo step. UI drags use it (one group per drag), so dragging
    // a colour picker is undone in one go.
    u64 merge_group = 0;
    // False for game logic (C# scripts): changes are made but not added to
    // the editor's undo history.
    bool record_history = true;
};

struct HistoryEntry {
    std::string command;
    Json args;
};

class CommandRegistry {
public:
    // Registers the built-in commands: undo, redo and get_history.
    CommandRegistry();

    CommandRegistry(const CommandRegistry&) = delete;
    CommandRegistry& operator=(const CommandRegistry&) = delete;

    // False (and logged) if the name is invalid or taken, or `run` is empty.
    [[nodiscard]] bool add(CommandDesc desc);

    const std::vector<CommandDesc>& commands() const { return m_commands; }
    const CommandDesc* find(std::string_view name) const;

    // Checks the arguments and runs the command. A missing or null `args`
    // means no arguments. A successful command that recorded changes goes on
    // the undo history and clears the redo history (see ExecuteOptions).
    CommandResult execute(std::string_view name, const Json& args = Json::object(),
                          ExecuteOptions options = {});

    // Counts the changes made: each successful command that recorded a change
    // (kept in the history or not) or joined an undo step (CommandContext::
    // merging), and each undo and redo. View state (the
    // camera, panels) records none. A number views compare to tell cheaply
    // whether anything changed since they last looked.
    u64 changes() const { return m_changes; }
    // A recorded change went on after its command (a file it waited for came): counted as one more.
    void note_change() { ++m_changes; }

    bool can_undo() const { return !m_undo.empty(); }
    // The step undo takes back next, 0: none. Later steps have higher numbers.
    u64 undo_step() const { return m_undo.empty() ? 0 : m_undo.back().step; }
    bool can_redo() const { return !m_redo.empty(); }
    // Undoes or redoes the newest entry. False if there is nothing to do (or
    // the change threw, which clears the history).
    bool undo();
    bool redo();

    // Oldest first: the last entry is the next one `undo` reverts.
    std::vector<HistoryEntry> undo_history() const;
    // Next first: the first entry is the next one `redo` repeats.
    std::vector<HistoryEntry> redo_history() const;
    // The same, names only: cheap enough for every frame (arguments can be
    // large, e.g. a batch of 10,000 entities).
    std::vector<std::string> undo_names() const;
    std::vector<std::string> redo_names() const;

    static constexpr usize k_max_history = 256;

    // Playing leaves the level as it was. From keep_play on, what commands change outside the history (C#
    // scripts, keys, trigger zones: game logic) is kept, and so is the order of it and the steps a person
    // does, undoes and redoes meanwhile. take_back_play winds all of it back to the level as the play began
    // and then does the person's own again on that: an edit made while playing stays, and can be undone.
    // `entities`, when given, keep themselves (Change::entities_only): told before each command and after it
    // who changes them, and asked to put them all back once the changes here are undone.
    enum class By : u8 { nobody, person, game };
    struct PlayKeeper {
        std::function<void(By by)> watch;
        std::function<void()> take_back;
        // Does again a person's step (entities_only, its command not run again) on the level as it is once the
        // game's changes are gone: the step with an undo that puts that level back. Nothing: it had nothing
        // left to change. Empty: its own redo and undo are used.
        std::function<std::optional<Change>(const Change& step)> again;
        // `args` of a run that failed on the level without the game's changes, less what is gone (entities of
        // the game's in "ids"); null: nothing is left, or nothing in them is gone.
        std::function<Json(const Json& args)> left;
        // Whether the game has changed none of the entities; they are then forgotten, as they are.
        std::function<bool()> untouched;
        std::function<void()> end; // stops the play (Change::ends_play): take_back_play is called by it
    };
    void keep_play(PlayKeeper keeper);
    void take_back_play();
    // Told by PlayKeeper::take_back: the game changed this part (Change::part) by other commands than its own.
    // `part`: a literal.
    void game_changed(std::string_view part) { m_parts.push_back(part); }
    // The play's changes stay (another scene came meanwhile: they were of the one before).
    void forget_play();
    bool keeping_play() const { return m_keeping; }
    usize play_changes() const { return m_game_changes; } // the game's, kept now (the entities' aside)

private:
    struct Entry {
        HistoryEntry what;
        std::vector<Change> changes;
        u64 merge_group = 0;
        u64 step = 0;
        std::vector<Change> wound{}; // as the play is wound back: its later changes, undone already
        std::vector<Json> runs{}; // done while a game is played: what each run of it is run again with (a drag has many)
    };

    bool joins_earlier(const Change& change);  // one the game made before (Change::join)
    void end_play_for(const Entry& entry); // before its undo or redo
    void drop_history();
    // What happened while a game is played, in order: a change of its logic, or a person's step done
    // (with the redo list it ended), undone or redone.
    struct Happened {
        enum class What : u8 { game, done, more, undone, redone } what = What::game;
        Change change{};
        std::deque<Entry> ended_redo{};
        usize from = 0; // more: a run joined the newest step after the game changed something, its changes from here on
    };
    void happened(Happened::What what, std::deque<Entry> ended_redo = {});
    void do_again(Entry& entry, const PlayKeeper& keeper); // as the play is wound back: its command run again, else its changes redone

    std::vector<CommandDesc> m_commands;
    std::deque<Entry> m_undo; // newest at the back
    u64 m_changes = 0;
    u64 m_steps = 0; // undo steps ever made
    std::deque<Entry> m_redo; // next to redo at the back
    bool m_running = false;   // a command is executing (no nesting)
    bool m_keeping = false;   // a game is played (keep_play)
    PlayKeeper m_keeper;
    std::vector<Happened> m_happened;
    std::vector<std::string_view> m_whole; // what the game's changes kept put back whole (Change::whole)
    std::vector<std::string_view> m_parts; // what the game changed (Change::part)
    usize m_game_changes = 0;
};

// True for names MCP clients accept: [A-Za-z][A-Za-z0-9_]{0,63}.
bool is_valid_command_name(std::string_view name);

} // namespace giant::ai
