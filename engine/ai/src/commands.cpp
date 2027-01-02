#include "giant/ai/commands.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"

#include <algorithm>
#include <exception>
#include <iterator>

namespace giant::ai {

CommandResult CommandResult::success(Json value) {
    CommandResult result;
    result.value = std::move(value);
    return result;
}

CommandResult CommandResult::failure(std::string error) {
    CommandResult result;
    result.ok = false;
    result.value = Json();
    result.error = std::move(error);
    return result;
}

void CommandContext::record(Change change) {
    GIANT_ASSERT(change.undo && change.redo, "a change needs both undo and redo");
    m_changes.push_back(std::move(change));
}

bool is_valid_command_name(std::string_view name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (!letter(name.front())) {
        return false;
    }
    return std::all_of(name.begin(), name.end(),
                       [&](char c) { return letter(c) || digit(c) || c == '_'; });
}

namespace {

Json entries_to_json(const std::vector<HistoryEntry>& entries) {
    Json out = Json::array();
    for (const auto& entry : entries) {
        out.push_back({{"command", entry.command}, {"args", entry.args}});
    }
    return out;
}

// Undo and redo functions must not throw. If one does anyway, the state can
// no longer be trusted to match the history: report it and let the caller
// drop the history.
template <typename Fn>
bool run_guarded(Fn&& fn, const char* what) {
    try {
        fn();
        return true;
    } catch (const std::exception& e) {
        log_error("ai", std::string(what) + " threw: " + e.what());
    } catch (...) {
        log_error("ai", std::string(what) + " threw");
    }
    return false;
}

bool undo_all(std::vector<Change>& changes) {
    return run_guarded(
        [&] {
            for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
                it->undo();
            }
        },
        "undo");
}

bool redo_all(std::vector<Change>& changes) {
    return run_guarded(
        [&] {
            for (auto& change : changes) {
                change.redo();
            }
        },
        "redo");
}

// Clears m_running however the command ends.
struct RunningFlag {
    explicit RunningFlag(bool& flag) : m_flag(flag) { m_flag = true; }
    ~RunningFlag() { m_flag = false; }
    RunningFlag(const RunningFlag&) = delete;
    RunningFlag& operator=(const RunningFlag&) = delete;
    bool& m_flag;
};

const Json& empty_object() {
    static const Json empty = Json::object();
    return empty;
}

} // namespace

CommandRegistry::CommandRegistry() {
    const auto ok = [](bool added) { GIANT_ASSERT(added, "built-in command"); };
    ok(add({"undo",
            "Undoes the most recent change made by a command. Fails if there is nothing to undo.",
            Json{{"type", "object"}, {"additionalProperties", false}}, false,
            [this](const Json&, CommandContext&) {
                return undo() ? CommandResult::success({{"undone", true}})
                              : CommandResult::failure("nothing to undo");
            }}));
    ok(add({"redo", "Redoes the change most recently undone. Fails if there is nothing to redo.",
            Json{{"type", "object"}, {"additionalProperties", false}}, false,
            [this](const Json&, CommandContext&) {
                return redo() ? CommandResult::success({{"redone", true}})
                              : CommandResult::failure("nothing to redo");
            }}));
    ok(add({"get_history",
            "Lists the commands that can be undone (oldest first) and those that can be redone.",
            Json{{"type", "object"}, {"additionalProperties", false}}, true,
            [this](const Json&, CommandContext&) {
                return CommandResult::success({{"undo", entries_to_json(undo_history())},
                                               {"redo", entries_to_json(redo_history())}});
            }}));
}

bool CommandRegistry::add(CommandDesc desc) {
    if (m_running) {
        GIANT_ASSERT(false, "commands may not register commands while running");
        return false;
    }
    if (!is_valid_command_name(desc.name)) {
        log_error("ai", "invalid command name: '" + desc.name + "'");
        return false;
    }
    if (find(desc.name) != nullptr) {
        log_error("ai", "command registered twice: " + desc.name);
        return false;
    }
    if (!desc.run) {
        log_error("ai", "command has no run function: " + desc.name);
        return false;
    }
    // MCP requires every tool's input schema to describe an object.
    const auto type = desc.input_schema.find("type");
    if (!desc.input_schema.is_object() || type == desc.input_schema.end() || *type != "object") {
        log_error("ai", "command input schema must have \"type\": \"object\": " + desc.name);
        return false;
    }
    m_commands.push_back(std::move(desc));
    return true;
}

const CommandDesc* CommandRegistry::find(std::string_view name) const {
    for (const auto& command : m_commands) {
        if (command.name == name) {
            return &command;
        }
    }
    return nullptr;
}

CommandResult CommandRegistry::execute(std::string_view name, const Json& args_in,
                                       ExecuteOptions options) {
    const u64 merge_group = options.merge_group;
    GIANT_ASSERT(!m_running, "commands may not run other commands");
    if (m_running) {
        return CommandResult::failure("commands may not run other commands");
    }
    const CommandDesc* command = find(name);
    if (command == nullptr) {
        return CommandResult::failure("unknown command: " + std::string(name));
    }
    const Json& args = args_in.is_null() ? empty_object() : args_in;
    if (std::string error = validate_args(command->input_schema, args); !error.empty()) {
        return CommandResult::failure("invalid arguments: " + error);
    }

    const bool read_only = command->read_only;
    const std::string command_name = command->name;
    CommandContext context;
    context.m_merge_group = merge_group;
    context.m_merging = merge_group != 0 && options.record_history && !m_undo.empty() && m_redo.empty() &&
                        m_undo.back().merge_group == merge_group && m_undo.back().what.command == command_name;
    context.m_game_between = context.m_merging && m_keeping && !m_happened.empty() && m_happened.back().what == Happened::What::game;
    CommandResult result;
    const bool play_logic = m_keeping && !options.record_history && !read_only;
    {
        const RunningFlag running(m_running);
        if (m_keeping && !read_only && m_keeper.watch) m_keeper.watch(play_logic ? By::game : By::person);
        try {
            result = command->run(args, context);
        } catch (const std::exception& e) {
            // A safety net: commands should return failures, not throw.
            result = CommandResult::failure("internal error in '" + command_name + "': " + e.what());
        } catch (...) {
            result = CommandResult::failure("internal error in '" + command_name + "'");
        }
        if (m_keeping && m_keeper.watch) m_keeper.watch(By::nobody);
    }

    const auto roll_back = [&] {
        if (!undo_all(context.changes())) {
            drop_history();
        }
    };
    if (read_only && !context.changes().empty()) {
        GIANT_ASSERT(false, "a read-only command recorded changes");
        roll_back();
        return CommandResult::failure("internal error: read-only command '" + command_name +
                                      "' changed something");
    }
    if (!result.ok) {
        roll_back();
        return result;
    }
    if (!context.changes().empty() || context.m_merging) {
        ++m_changes; // (recorded in the history or not; a run joining a step may keep its change in the step's own record)
    }
    const auto again = [&]() -> Json { return context.m_again.is_null() ? args : std::move(context.m_again); };
    if (context.changes().empty() && context.m_merging) {
        if (m_keeping) m_undo.back().runs.push_back(again());
        m_undo.back().what.args = args; // joined the step without a change of its own
        return result;
    }
    if (play_logic && m_keeping) { // (still: the command may have ended the play)
        for (Change& change : context.changes()) {
            if (change.entities_only && m_keeper.take_back) continue;
            if (change.part != nullptr && std::find(m_parts.begin(), m_parts.end(), change.part) == m_parts.end()) m_parts.emplace_back(change.part);
            if (change.whole != nullptr) {
                if (std::find(m_whole.begin(), m_whole.end(), change.whole) != m_whole.end()) continue;
                m_whole.emplace_back(change.whole);
            }
            ++m_game_changes;
            if (joins_earlier(change)) continue;
            m_happened.push_back({Happened::What::game, std::move(change), {}});
        }
    }
    if (!context.changes().empty() && options.record_history) {
        if (merge_group != 0 && !m_undo.empty() && m_redo.empty() &&
            m_undo.back().merge_group == merge_group && m_undo.back().what.command == command_name) {
            // Same drag: extend the step. Undo runs every change newest first,
            // so it lands back on the state before the drag began.
            Entry& entry = m_undo.back();
            if (context.m_game_between) {
                happened(Happened::What::more);
                m_happened.back().from = entry.changes.size();
            }
            for (Change& change : context.changes()) {
                entry.changes.push_back(std::move(change));
            }
            if (m_keeping) entry.runs.push_back(again());
            entry.what.args = args;
            return result;
        }
        m_undo.push_back({{command_name, args}, std::move(context.changes()), merge_group, ++m_steps, {}});
        if (m_keeping) {
            m_undo.back().runs.push_back(again());
            happened(Happened::What::done, std::move(m_redo)); // (none falls off the end before the play is over)
        } else if (m_undo.size() > k_max_history) {
            m_undo.pop_front();
        }
        m_redo.clear();
    }
    return result;
}

bool CommandRegistry::joins_earlier(const Change& change) {
    if (change.join == nullptr || change.kept == nullptr) return false;
    for (auto h = m_happened.rbegin(); h != m_happened.rend() && h->what == Happened::What::game; ++h) {
        if (h->change.join == change.join && h->change.kept != nullptr) return change.join(h->change.kept.get(), change.kept.get());
        if (h->change.whole == nullptr) break; // (it may hold some of the same)
    }
    return false;
}

void CommandRegistry::end_play_for(const Entry& entry) {
    if (!m_keeping || !m_keeper.end) return;
    if (!std::any_of(entry.changes.begin(), entry.changes.end(), [](const Change& c) { return c.ends_play; })) return;
    const std::function<void()> end = m_keeper.end; // (the keeper goes as the play ends)
    end();
}

bool CommandRegistry::undo() {
    if (!m_undo.empty()) end_play_for(m_undo.back());
    if (m_undo.empty()) {
        return false;
    }
    if (m_keeping && m_keeper.watch) m_keeper.watch(By::person);
    const bool done = undo_all(m_undo.back().changes);
    if (m_keeping && m_keeper.watch) m_keeper.watch(By::nobody);
    if (!done) {
        drop_history();
        return false;
    }
    if (m_keeping) happened(Happened::What::undone);
    m_redo.push_back(std::move(m_undo.back()));
    m_undo.pop_back();
    ++m_changes;
    return true;
}

bool CommandRegistry::redo() {
    if (!m_redo.empty()) end_play_for(m_redo.back());
    if (m_redo.empty()) {
        return false;
    }
    if (m_keeping && m_keeper.watch) m_keeper.watch(By::person);
    const bool done = redo_all(m_redo.back().changes);
    if (m_keeping && m_keeper.watch) m_keeper.watch(By::nobody);
    if (!done) {
        drop_history();
        return false;
    }
    if (m_keeping) happened(Happened::What::redone);
    m_undo.push_back(std::move(m_redo.back()));
    m_redo.pop_back();
    ++m_changes;
    return true;
}

void CommandRegistry::keep_play(PlayKeeper keeper) {
    forget_play();
    m_keeping = true;
    m_keeper = std::move(keeper);
    if (!m_undo.empty()) m_undo.back().merge_group = 0; // (a drag goes on in a step of its own: what came before stays as it is)
}

void CommandRegistry::forget_play() {
    m_keeping = false;
    m_keeper = {};
    m_happened.clear();
    m_whole.clear();
    m_parts.clear();
    m_game_changes = 0;
    for (Entry& e : m_undo) e.runs.clear();
    for (Entry& e : m_redo) e.runs.clear();
    while (m_undo.size() > k_max_history) m_undo.pop_front();
}

void CommandRegistry::happened(Happened::What what, std::deque<Entry> ended_redo) {
    m_happened.push_back({what, {}, std::move(ended_redo)});
}

void CommandRegistry::do_again(Entry& entry, const PlayKeeper& keeper) {
    const auto all = [&entry](auto&& what) { return std::all_of(entry.changes.begin(), entry.changes.end(), what); };
    const bool entities = all([](const Change& c) { return c.entities_only; });
    const auto as_recorded = [this](const Change& c) {
        return c.part != nullptr && std::find(m_parts.begin(), m_parts.end(), c.part) == m_parts.end();
    };
    const CommandDesc* command = find(entry.what.command);
    if (command != nullptr && !entry.changes.empty() && all([](const Change& c) { return c.run_again; }) && !all(as_recorded)) {
        // (Run, not redone: its redo and its undo would put the thing as the game had it that moment.)
        CommandContext context;
        context.m_merge_group = entry.merge_group;
        const auto run = [&](const Json& args) {
            const usize had = context.m_changes.size();
            CommandResult result;
            try {
                result = command->run(args, context);
            } catch (const std::exception& e) {
                result = CommandResult::failure(e.what());
            }
            if (result.ok) {
                context.m_merging = true; // (those after the first join its change, as they did)
                return true;
            }
            std::vector<Change> undone(std::make_move_iterator(context.m_changes.begin() + static_cast<std::ptrdiff_t>(had)),
                                       std::make_move_iterator(context.m_changes.end()));
            context.m_changes.resize(had);
            (void)undo_all(undone);
            return false;
        };
        for (const Json& args : entry.runs) {
            // What is gone was the game's own, or a thing it made: done to what is left.
            if (run(args) || !keeper.left) continue;
            if (const Json left = keeper.left(args); !left.is_null()) (void)run(left);
        }
        entry.changes = std::move(context.changes()); // (none: the step has nothing left to do)
        return;
    }
    if (!entities || !keeper.again) {
        if (!redo_all(entry.changes)) entry.changes.clear();
        return;
    }
    std::vector<Change> again;
    for (const Change& change : entry.changes) {
        if (std::optional<Change> one = keeper.again(change)) again.push_back(*std::move(one));
    }
    entry.changes = std::move(again);
}

void CommandRegistry::take_back_play() {
    if (!m_keeping) return;
    if (m_game_changes == 0 && (!m_keeper.take_back || (m_keeper.untouched && m_keeper.untouched()))) {
        forget_play(); // (nothing to take back: what the person did stays as it is)
        return;
    }
    m_keeping = false;
    const PlayKeeper keeper = std::move(m_keeper);
    std::vector<Happened> all = std::move(m_happened);
    // Back to the level as the play began, the history with it: everything newest first, the other way round.
    std::vector<Entry> done; // the person's steps, newest first
    bool ok = true;
    for (usize i = all.size(); i-- > 0 && ok;) {
        Happened& h = all[i];
        switch (h.what) {
        case Happened::What::game: {
            std::vector<Change> one;
            one.push_back(std::move(h.change));
            ok = undo_all(one);
            break;
        }
        case Happened::What::done:
            ok = !m_undo.empty() && undo_all(m_undo.back().changes);
            if (!ok) break;
            done.push_back(std::move(m_undo.back()));
            m_undo.pop_back();
            m_redo = std::move(h.ended_redo);
            break;
        case Happened::What::more: {
            ok = !m_undo.empty() && h.from <= m_undo.back().changes.size();
            if (!ok) break;
            Entry& entry = m_undo.back();
            const auto from = entry.changes.begin() + static_cast<std::ptrdiff_t>(h.from);
            std::vector<Change> later(std::make_move_iterator(from), std::make_move_iterator(entry.changes.end()));
            entry.changes.erase(from, entry.changes.end());
            ok = undo_all(later);
            std::move(entry.wound.begin(), entry.wound.end(), std::back_inserter(later));
            entry.wound = std::move(later);
            break;
        }
        case Happened::What::undone:
            ok = !m_redo.empty() && redo_all(m_redo.back().changes);
            if (!ok) break;
            m_undo.push_back(std::move(m_redo.back()));
            m_redo.pop_back();
            break;
        case Happened::What::redone:
            ok = !m_undo.empty() && undo_all(m_undo.back().changes);
            if (!ok) break;
            m_redo.push_back(std::move(m_undo.back()));
            m_undo.pop_back();
            break;
        }
    }
    const auto whole_again = [](auto& entries) {
        for (Entry& e : entries) {
            std::move(e.wound.begin(), e.wound.end(), std::back_inserter(e.changes));
            e.wound.clear();
        }
    };
    whole_again(done);
    whole_again(m_undo);
    whole_again(m_redo);
    if (keeper.take_back) keeper.take_back();
    // And the person's own again, in order.
    for (const Happened& h : all) {
        if (!ok || h.what == Happened::What::game || h.what == Happened::What::more) continue;
        if (h.what == Happened::What::done) {
            do_again(done.back(), keeper);
            m_undo.push_back(std::move(done.back()));
            done.pop_back();
            m_redo.clear();
        } else {
            ok = h.what == Happened::What::undone ? undo() : redo();
        }
    }
    const auto nothing_left = [](const Entry& e) { return e.changes.empty(); };
    std::erase_if(m_undo, nothing_left);
    std::erase_if(m_redo, nothing_left);
    ++m_changes;
    forget_play();
    if (!ok) drop_history();
}

void CommandRegistry::drop_history() {
    log_error("ai", "an undo or redo failed; the undo history was cleared");
    m_undo.clear();
    m_redo.clear();
}

std::vector<HistoryEntry> CommandRegistry::undo_history() const {
    std::vector<HistoryEntry> out;
    for (const auto& entry : m_undo) {
        out.push_back(entry.what);
    }
    return out;
}

std::vector<std::string> CommandRegistry::undo_names() const {
    std::vector<std::string> out;
    for (const auto& entry : m_undo) {
        out.push_back(entry.what.command);
    }
    return out;
}

std::vector<std::string> CommandRegistry::redo_names() const {
    std::vector<std::string> out;
    for (auto it = m_redo.rbegin(); it != m_redo.rend(); ++it) {
        out.push_back(it->what.command);
    }
    return out;
}

std::vector<HistoryEntry> CommandRegistry::redo_history() const {
    std::vector<HistoryEntry> out;
    for (auto it = m_redo.rbegin(); it != m_redo.rend(); ++it) {
        out.push_back(it->what);
    }
    return out;
}

} // namespace giant::ai
