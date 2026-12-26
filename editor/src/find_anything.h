// Find anything (editor UI plan, piece 7): one box (Ctrl+P) that finds
// things in the scene, assets, panels, layouts, what the Add menu places and
// every command, as VS Code's quick open and Unreal's and Godot's command
// palettes do. Each kind of thing is a FindSource: a list it can count and
// name by index, and what choosing one does (commands, rule 7). A new
// feature adds its own with one add_find_source. The search goes on a
// little each frame (FindAnything::step with a time budget), so 200,000
// assets never hold a frame (rule 9); the best hits so far show meanwhile.
// No ImGui here, so tests and the find_anything command use it too.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

// How well `query` (any case; words split by spaces, each must match) matches `text`: its letters in order,
// more for runs of them, word starts, and a match in the last part of a path; none when they are not all
// there. Higher is better.
std::optional<i32> fuzzy_score(std::string_view text, std::string_view query);

// A query split into its lower-case words once, so a search over 100,000 names does not split it again for
// each one.
struct FuzzyQuery {
    std::vector<std::string> words;
};
FuzzyQuery make_fuzzy_query(std::string_view query);
std::optional<i32> fuzzy_score(std::string_view text, const FuzzyQuery& query);

// A command choosing a hit runs. In args, the string "{ahead}" becomes a point a few metres ahead of the
// camera and "{id}" the id the step before returned.
struct FindStep {
    std::string command;
    ai::Json args = ai::Json::object();
};

struct FindHit {
    std::string kind;   // its source's kind: "Thing", "Asset", "Panel"...
    std::string label;  // what it is called
    std::string detail; // one more line (a path, what a command does)
    std::vector<FindStep> steps; // run in order when it is chosen
    i32 score = 0;
};

struct FindSource {
    std::string kind;  // unique; shown beside each hit
    i32 weight = 0;    // added to its hits' scores (a panel before one of 200,000 files of the same name)
    // Changes whenever its items do: a search going on starts again.
    std::function<u64()> version;
    std::function<usize()> count;
    // Item i's name, as matched (stays valid until version changes).
    std::function<std::string_view(usize i)> text;
    // Item i as a hit (made only for those kept).
    std::function<FindHit(usize i)> hit;
};

// False (adding nothing) for an empty or taken kind, or a missing function.
bool add_find_source(std::vector<FindSource>& sources, FindSource source);

// Things in the scene (select and frame them), assets (picked in the Assets panel), panels, layouts, the
// Add menu's things, and every command (run when it needs no arguments, else shown in the Commands panel).
void add_default_find_sources(std::vector<FindSource>& sources, ai::CommandRegistry& registry, EditorState& state);

// `args` with each "{ahead}" a point a few metres ahead of the camera now.
ai::Json fill_ahead(const ai::Json& args, const EditorState& state);

// Runs a hit's steps (stops at the first refused). False and why.
bool run_find_hit(const FindHit& hit, ai::CommandRegistry& registry, EditorState& state, std::string* why);

class FindAnything {
public:
    static constexpr usize k_max_hits = 50;

    // A new search (the hits so far go).
    void search(std::string query);
    const std::string& query() const { return m_query; }
    // Goes on for about `seconds`; true once every source is searched. Called on after that, it searches a
    // source whose items changed again (alone), so the hits stay true to the lists.
    bool step(const std::vector<FindSource>& sources, double seconds);
    bool done() const { return m_done; }
    // A source changed since it was searched (the next step looks at it again).
    bool out_of_date(const std::vector<FindSource>& sources) const;
    // The best so far, best first.
    const std::vector<FindHit>& hits() const { return m_hits; }

private:
    struct Found {
        i32 score;
        u32 source;
        usize item;
    };
    struct SourceQuery {
        std::string text; // the query without the words naming this source's kind
        FuzzyQuery words; // text, split
        bool named = false;
    };
    void begin(const std::vector<FindSource>& sources);
    void keep(i32 score, u32 source, usize item);

    std::string m_query;
    std::vector<u64> m_versions;               // each source's, as searched
    std::vector<usize> m_cursors;              // each source's next item
    std::vector<u32> m_order;                  // the sources, shortest list first
    std::vector<SourceQuery> m_source_queries; // each source's
    std::vector<Found> m_found;                // best first, at most k_max_hits
    std::vector<FindHit> m_hits;
    bool m_dirty = false; // m_found changed since m_hits were made
    bool m_done = true;
    bool m_started = false;
};

} // namespace giant::editor
