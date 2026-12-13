// Live-object snapshots, for finding leaks: what the editor holds alive now
// (GPU buffers and textures by name, the program's memory, the C# scripts'
// heap, and the counts the editor's systems keep), taken on request and
// compared. A row that grows at every step of a repeated action (load and
// unload a world, run a stomp, reload scripts, each followed by a
// snapshot) is something made and never let go.
#pragma once

#include "giant/core/types.h"

#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// The group of totals (the program's memory, all GPU resources...): they
// move with everything, so compare_live never calls them leaks.
inline constexpr std::string_view k_live_totals = "totals";
// The totals row of bytes .NET allocated since it started (rises; compare_snapshots gives it a frame).
inline constexpr std::string_view k_managed_allocated = "managed allocated since start (all .NET)";

// One thing counted: `count` of them alive, holding about `bytes`.
struct LiveRow {
    std::string group; // where it lives ("gpu buffer", "process", "scripts", "physics"...)
    std::string name;
    u64 count = 0;
    u64 bytes = 0;
    // False for what grows by design (caches kept for the session, lists
    // with a cap such as the undo steps): compare_live never calls it a leak.
    bool may_leak = true;
};

// What a system adds to a snapshot (its report_live). Bytes of containers
// are estimates: their elements' own size (vectors: what they hold room
// for; maps and sets: a node each), not what the elements point to.
class LiveReport {
public:
    explicit LiveReport(std::vector<LiveRow>& rows, std::string_view group = {}) : m_rows(rows), m_group(group) {}

    void add(std::string_view name, u64 count, u64 bytes = 0) {
        m_rows.push_back({std::string(m_group), std::string(name), count, bytes, m_group != k_live_totals});
    }
    // What grows by design: shown, never called a leak.
    void add_by_design(std::string_view name, u64 count, u64 bytes = 0) {
        m_rows.push_back({std::string(m_group), std::string(name), count, bytes, false});
    }
    template <typename C>
    void cache(std::string_view name, const C& c) {
        add_by_design(name, c.size(), container_bytes(c));
    }
    // A vector (or anything with capacity()) or a node container.
    template <typename C>
    void container(std::string_view name, const C& c) {
        add(name, c.size(), container_bytes(c));
    }
    // The same rows under another group.
    LiveReport group(std::string_view name) const { return LiveReport(m_rows, name); }

    template <typename C>
    static u64 container_bytes(const C& c) {
        if constexpr (requires { c.capacity(); }) {
            return static_cast<u64>(c.capacity()) * sizeof(typename C::value_type);
        } else {
            // A node per element: its value and about two pointers and a hash or colour.
            return static_cast<u64>(c.size()) * (sizeof(typename C::value_type) + 3 * sizeof(void*));
        }
    }

private:
    std::vector<LiveRow>& m_rows;
    std::string m_group;
};

struct LiveSnapshot {
    u32 id = 0;
    std::string label;
    u64 frame = 0;        // frames completed when taken
    double seconds = 0.0; // since the editor started
    std::vector<LiveRow> rows; // in the order gathered; group and name unique together
};

// The snapshots kept (the newest k_kept). Ids start at 1 and are never reused.
class LiveSnapshots {
public:
    static constexpr usize k_kept = 32;

    // Stores it under the next id (rows with the same group and name are
    // summed into one) and returns it.
    const LiveSnapshot& add(LiveSnapshot snapshot);
    const LiveSnapshot* find(u32 id) const;
    const std::deque<LiveSnapshot>& all() const { return m_kept; }
    void clear() { m_kept.clear(); }

private:
    std::deque<LiveSnapshot> m_kept;
    u32 m_next = 1;
};

// A row across snapshots (oldest first): its counts and bytes in each (0
// where it was not there).
struct LiveChange {
    std::string group;
    std::string name;
    std::vector<u64> counts;
    std::vector<u64> bytes;
    i64 count_change = 0; // last minus first
    i64 bytes_change = 0;
    // With three or more snapshots: it grew (count or bytes, and neither
    // fell) from each one to the next. The likely leaks.
    bool grew_every_step = false;
    // With four or more: it never fell and grew at all but one step (a leak
    // on most repeats, not all). Worth a look.
    bool grew_most_steps = false;
    bool may_leak = true; // as the rows say (LiveRow::may_leak): false, never marked
};

struct LiveCompareOptions {
    u64 min_bytes = 64 * 1024; // a change smaller than this in bytes...
    u64 min_count = 1;         // ...and than this in count is left out
    bool rising_only = false;  // leave out rows that fell
};

// The rows that changed between the first and the last snapshot, or grew
// at every or most steps. Order: those that grew at every step first, then
// those at most steps, then by the
// size of the change in bytes, then in count; ties by group and name.
std::vector<LiveChange> compare_live(std::span<const LiveSnapshot* const> snapshots, const LiveCompareOptions& options);

} // namespace giant::editor
