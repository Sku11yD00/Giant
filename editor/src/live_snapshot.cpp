#include "live_snapshot.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <utility>

namespace giant::editor {

const LiveSnapshot& LiveSnapshots::add(LiveSnapshot snapshot) {
    // Sum rows of the same group and name (two systems may name the same thing).
    std::map<std::pair<std::string, std::string>, usize> at;
    std::vector<LiveRow> rows;
    rows.reserve(snapshot.rows.size());
    for (LiveRow& row : snapshot.rows) {
        const auto [it, made] = at.try_emplace({row.group, row.name}, rows.size());
        if (made) {
            rows.push_back(std::move(row));
        } else {
            rows[it->second].count += row.count;
            rows[it->second].bytes += row.bytes;
            rows[it->second].may_leak = rows[it->second].may_leak && row.may_leak;
        }
    }
    snapshot.rows = std::move(rows);
    snapshot.id = m_next++;
    if (m_kept.size() >= k_kept) {
        m_kept.pop_front();
    }
    m_kept.push_back(std::move(snapshot));
    return m_kept.back();
}

const LiveSnapshot* LiveSnapshots::find(u32 id) const {
    for (const LiveSnapshot& s : m_kept) {
        if (s.id == id) {
            return &s;
        }
    }
    return nullptr;
}

namespace {

i64 difference(u64 to, u64 from) {
    return to >= from ? static_cast<i64>(std::min<u64>(to - from, u64{INT64_MAX}))
                      : -static_cast<i64>(std::min<u64>(from - to, u64{INT64_MAX}));
}

u64 magnitude(i64 v) { return v < 0 ? static_cast<u64>(-(v + 1)) + 1 : static_cast<u64>(v); }

} // namespace

std::vector<LiveChange> compare_live(std::span<const LiveSnapshot* const> snapshots, const LiveCompareOptions& options) {
    std::vector<LiveChange> out;
    const usize n = snapshots.size();
    if (n < 2) {
        return out;
    }
    // Every row of any snapshot, in a stable order.
    std::map<std::pair<std::string, std::string>, usize> at;
    std::vector<LiveChange> all;
    for (usize i = 0; i < n; ++i) {
        for (const LiveRow& row : snapshots[i]->rows) {
            const auto [it, made] = at.try_emplace({row.group, row.name}, all.size());
            if (made) {
                LiveChange change;
                change.group = row.group;
                change.name = row.name;
                change.counts.assign(n, 0);
                change.bytes.assign(n, 0);
                all.push_back(std::move(change));
            }
            all[it->second].counts[i] += row.count;
            all[it->second].bytes[i] += row.bytes;
            all[it->second].may_leak = all[it->second].may_leak && row.may_leak;
        }
    }
    for (LiveChange& change : all) {
        change.count_change = difference(change.counts.back(), change.counts.front());
        change.bytes_change = difference(change.bytes.back(), change.bytes.front());
        if (n >= 3 && change.may_leak && change.group != k_live_totals) {
            usize rises = 0;
            bool fell_ever = false;
            for (usize i = 1; i < n; ++i) {
                const bool fell = change.counts[i] < change.counts[i - 1] || change.bytes[i] < change.bytes[i - 1];
                const bool rose = change.counts[i] > change.counts[i - 1] || change.bytes[i] > change.bytes[i - 1];
                fell_ever = fell_ever || fell;
                rises += rose && !fell ? 1 : 0;
            }
            change.grew_every_step = !fell_ever && rises == n - 1;
            change.grew_most_steps = !fell_ever && n >= 4 && rises == n - 2;
        }
        const bool big = magnitude(change.bytes_change) >= std::max<u64>(options.min_bytes, 1) ||
                         magnitude(change.count_change) >= std::max<u64>(options.min_count, 1);
        const bool fell = change.bytes_change < 0 || change.count_change < 0;
        const bool rose = change.bytes_change > 0 || change.count_change > 0;
        if ((change.grew_every_step || change.grew_most_steps || big) && (rose || fell) &&
            !(options.rising_only && !rose)) {
            out.push_back(std::move(change));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const LiveChange& a, const LiveChange& b) {
        if (a.grew_every_step != b.grew_every_step) {
            return a.grew_every_step;
        }
        if (a.grew_most_steps != b.grew_most_steps) {
            return a.grew_most_steps;
        }
        if (magnitude(a.bytes_change) != magnitude(b.bytes_change)) {
            return magnitude(a.bytes_change) > magnitude(b.bytes_change);
        }
        if (magnitude(a.count_change) != magnitude(b.count_change)) {
            return magnitude(a.count_change) > magnitude(b.count_change);
        }
        return a.group != b.group ? a.group < b.group : a.name < b.name;
    });
    return out;
}

} // namespace giant::editor
