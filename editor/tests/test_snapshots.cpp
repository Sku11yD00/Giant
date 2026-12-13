// take_snapshot and compare_snapshots: finding what is made and never let go.
#include "../src/editor_commands.h"
#include "../src/live_snapshot.h"

#include "giant/rhi/rhi.h"

#include "giant_test.h"

#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

LiveSnapshot snapshot_of(std::vector<LiveRow> rows) {
    LiveSnapshot s;
    s.rows = std::move(rows);
    return s;
}

const LiveChange* change_of(const std::vector<LiveChange>& changes, std::string_view group, std::string_view name) {
    for (const LiveChange& c : changes) {
        if (c.group == group && c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

} // namespace

GIANT_TEST("snapshots: rows that grow at every step come first; churn, falls and totals are told apart") {
    LiveSnapshots kept;
    // a: grows by one each step (a leak); b: up and back (churn); c: falls; d: the same; total: grows (never a leak).
    const std::array<std::array<u64, 4>, 4> counts = {{{10, 11, 12, 13}, {5, 9, 5, 9}, {8, 6, 4, 2}, {7, 7, 7, 7}}};
    for (usize step = 0; step < 4; ++step) {
        std::vector<LiveRow> rows = {{"gpu buffers", "a", counts[0][step], counts[0][step] * 1000},
                                     {"gpu buffers", "b", counts[1][step], counts[1][step] * 1000},
                                     {"physics", "c", counts[2][step], 0},
                                     {"physics", "d", counts[3][step], 0},
                                     {std::string(k_live_totals), "program", 0, (step + 1) * u64{1} << 20}};
        kept.add(snapshot_of(std::move(rows)));
    }
    std::vector<const LiveSnapshot*> all;
    for (const LiveSnapshot& s : kept.all()) {
        all.push_back(&s);
    }
    GIANT_CHECK(all.size() == 4 && all[0]->id == 1 && all[3]->id == 4);
    LiveCompareOptions options;
    options.min_bytes = 1;
    const std::vector<LiveChange> changes = compare_live(all, options);
    GIANT_CHECK(!changes.empty() && changes[0].group == "gpu buffers" && changes[0].name == "a" && changes[0].grew_every_step);
    const LiveChange* a = change_of(changes, "gpu buffers", "a");
    GIANT_CHECK(a != nullptr && a->count_change == 3 && a->bytes_change == 3000 && a->counts == (std::vector<u64>{10, 11, 12, 13}));
    const LiveChange* b = change_of(changes, "gpu buffers", "b");
    GIANT_CHECK(b != nullptr && !b->grew_every_step && b->count_change == 4); // 5 -> 9 overall, but it fell on the way
    const LiveChange* c = change_of(changes, "physics", "c");
    GIANT_CHECK(c != nullptr && !c->grew_every_step && c->count_change == -6);
    GIANT_CHECK(change_of(changes, "physics", "d") == nullptr); // no change: left out
    const LiveChange* total = change_of(changes, k_live_totals, "program");
    GIANT_CHECK(total != nullptr && !total->grew_every_step && total->bytes_change == 3 << 20);
    usize marked = 0;
    for (const LiveChange& ch : changes) {
        marked += ch.grew_every_step ? 1 : 0;
    }
    GIANT_CHECK(marked == 1);

    // Rising only: the falling one goes.
    options.rising_only = true;
    GIANT_CHECK(change_of(compare_live(all, options), "physics", "c") == nullptr);
    // Thresholds: a 2,000-byte change of 2 is left out at 4 KB and 3, unless it grew at every step.
    LiveCompareOptions strict;
    strict.min_bytes = 1 << 20;
    strict.min_count = 100;
    const std::vector<LiveChange> two = compare_live(std::vector<const LiveSnapshot*>{all[1], all[2]}, strict);
    GIANT_CHECK(change_of(two, "gpu buffers", "a") == nullptr); // two snapshots: no steps to grow at, and small
    const std::vector<LiveChange> four = compare_live(all, strict);
    GIANT_CHECK(change_of(four, "gpu buffers", "a") != nullptr); // small, but it grew at every step
    GIANT_CHECK(compare_live(std::vector<const LiveSnapshot*>{all[0]}, options).empty());
}

GIANT_TEST("snapshots: a leak on most repeats is marked apart; what grows by design never is") {
    LiveSnapshots kept;
    // most: flat once, never falls; cache: grows every step but by design; dips: grows but once falls.
    const std::array<std::array<u64, 5>, 3> counts = {{{1, 2, 2, 3, 4}, {1, 2, 3, 4, 5}, {1, 3, 2, 4, 6}}};
    for (usize step = 0; step < 5; ++step) {
        std::vector<LiveRow> rows;
        LiveReport report(rows, "g");
        report.add("most", counts[0][step]);
        report.add_by_design("cache", counts[1][step]);
        report.add("dips", counts[2][step]);
        kept.add(snapshot_of(std::move(rows)));
    }
    std::vector<const LiveSnapshot*> all;
    for (const LiveSnapshot& s : kept.all()) {
        all.push_back(&s);
    }
    const std::vector<LiveChange> changes = compare_live(all, {});
    const LiveChange* most = change_of(changes, "g", "most");
    const LiveChange* cache = change_of(changes, "g", "cache");
    const LiveChange* dips = change_of(changes, "g", "dips");
    GIANT_CHECK(most != nullptr && !most->grew_every_step && most->grew_most_steps && most->may_leak);
    GIANT_CHECK(cache != nullptr && !cache->grew_every_step && !cache->grew_most_steps && !cache->may_leak);
    GIANT_CHECK(dips != nullptr && !dips->grew_every_step && !dips->grew_most_steps);
    GIANT_CHECK(changes[0].name == "most"); // marked ones first
    // With three, "most steps" is not said (one step of two is no pattern).
    const std::vector<LiveChange> three = compare_live(std::vector<const LiveSnapshot*>{all[0], all[1], all[2]}, {});
    GIANT_CHECK(change_of(three, "g", "most") != nullptr && !change_of(three, "g", "most")->grew_most_steps);
}

GIANT_TEST("snapshots: rows of the same name are summed, a row only in some snapshots counts as 0 elsewhere, 32 kept") {
    LiveSnapshots kept;
    const LiveSnapshot& first = kept.add(snapshot_of({{"g", "x", 1, 10}, {"g", "x", 2, 20}}));
    GIANT_CHECK(first.rows.size() == 1 && first.rows[0].count == 3 && first.rows[0].bytes == 30);
    kept.add(snapshot_of({{"g", "y", 4, 0}}));
    std::vector<const LiveSnapshot*> both = {&kept.all()[0], &kept.all()[1]};
    LiveCompareOptions options;
    options.min_bytes = 1;
    const std::vector<LiveChange> changes = compare_live(both, options);
    const LiveChange* x = change_of(changes, "g", "x");
    const LiveChange* y = change_of(changes, "g", "y");
    GIANT_CHECK(x != nullptr && x->counts == (std::vector<u64>{3, 0}) && x->count_change == -3 && x->bytes_change == -30);
    GIANT_CHECK(y != nullptr && y->counts == (std::vector<u64>{0, 4}) && y->count_change == 4);
    for (usize i = 0; i < 40; ++i) {
        kept.add(snapshot_of({}));
    }
    GIANT_CHECK(kept.all().size() == LiveSnapshots::k_kept && kept.find(1) == nullptr && kept.find(42) != nullptr &&
                kept.all().back().id == 42);
}

GIANT_TEST("snapshots: the commands find GPU buffers made and never let go, and scripts held after unloading") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) {
        return;
    }
    ai::CommandRegistry commands;
    EditorState state;
    state.device = device.get();
    u32 lingering = 0;
    state.report_scripts = [&lingering](LiveReport& report) {
        report.add("unloaded assemblies still held", lingering);
        report.group(k_live_totals).add("scripts heap", 0, 1000 + lingering);
    };
    register_snapshot_commands(commands, state);

    GIANT_CHECK(!commands.execute("compare_snapshots").ok); // none kept yet
    std::vector<rhi::BufferHandle> leaked;
    for (u32 step = 0; step < 4; ++step) {
        const std::string label = "step " + std::to_string(step);
        const ai::CommandResult r = commands.execute("take_snapshot", {{"label", label}, {"largest", 3}});
        GIANT_CHECK(r.ok && r.value["id"] == step + 1 && r.value["label"] == label && r.value["kept"] == step + 1);
        GIANT_CHECK(r.value["totals"].contains("gpu buffers and textures"));
        // The action repeated: one buffer kept by mistake, one made and let go, a script set held.
        rhi::BufferDesc kept_desc;
        kept_desc.size = 256;
        const std::string name = "forgotten " + std::string("buffer"); // (a name that dies: the device keeps it)
        kept_desc.name = name.c_str();
        leaked.push_back(device->create_buffer(kept_desc));
        // And one named apart each time (an entity's own name): only the sum of all buffers shows it.
        rhi::BufferDesc apart_desc;
        apart_desc.size = 64;
        const std::string apart = "entity " + std::to_string(step);
        apart_desc.name = apart.c_str();
        leaked.push_back(device->create_buffer(apart_desc));
        rhi::BufferDesc churn;
        churn.size = 1 << 20;
        churn.name = "scratch";
        device->destroy(device->create_buffer(churn));
        ++lingering;
    }
    const ai::CommandResult listed = commands.execute("list_snapshots");
    GIANT_CHECK(listed.ok && listed.value["snapshots"].size() == 4 && listed.value["snapshots"][3]["label"] == "step 3");

    const ai::CommandResult r = commands.execute("compare_snapshots", {{"min_bytes", 0}}); // (all kept, by default)
    GIANT_CHECK(r.ok && r.value["snapshots"] == Json::array({1, 2, 3, 4}) && !r.value.contains("note"));
    GIANT_CHECK(r.value["grew_every_step"] == 3);
    std::map<std::string, Json> by_name;
    for (const Json& c : r.value["changes"]) {
        by_name[c["group"].get<std::string>() + "/" + c["name"].get<std::string>()] = c;
    }
    GIANT_CHECK(by_name.count("gpu buffers/forgotten buffer") == 1);
    const Json& forgotten = by_name["gpu buffers/forgotten buffer"];
    GIANT_CHECK(forgotten["grew_every_step"] == true && forgotten["counts"] == Json::array({0, 1, 2, 3}) &&
                forgotten["bytes_change"] == 768);
    GIANT_CHECK(by_name.count("scripts/unloaded assemblies still held") == 1 &&
                by_name["scripts/unloaded assemblies still held"]["grew_every_step"] == true);
    GIANT_CHECK(by_name.count("gpu/all buffers") == 1 && by_name["gpu/all buffers"]["grew_every_step"] == true &&
                by_name["gpu/all buffers"]["counts"] == Json::array({0, 2, 4, 6}));
    GIANT_CHECK(by_name.count("gpu buffers/entity 1") == 1 && by_name["gpu buffers/entity 1"]["grew_every_step"] == false);
    GIANT_CHECK(by_name.count("gpu buffers/scratch") == 0); // made and let go each time
    GIANT_CHECK(by_name.count("totals/scripts heap") == 1 && by_name["totals/scripts heap"]["grew_every_step"] == false);
    // The likely leaks come first.
    for (usize i = 0; i < 3; ++i) {
        GIANT_CHECK(r.value["changes"][i]["grew_every_step"] == true);
    }

    GIANT_CHECK(!commands.execute("compare_snapshots", {{"ids", {1, 99}}}).ok);
    GIANT_CHECK(!commands.execute("compare_snapshots", {{"ids", {2, 2}}}).ok); // one snapshot twice is one
    // Any order asked is taken oldest first: the leak still grows.
    const ai::CommandResult backwards = commands.execute("compare_snapshots", {{"ids", {4, 2, 1, 3}}, {"min_bytes", 0}});
    GIANT_CHECK(backwards.ok && backwards.value["snapshots"] == Json::array({1, 2, 3, 4}) &&
                backwards.value["grew_every_step"] == 3);
    // Two: said that nothing can be marked.
    const ai::CommandResult two = commands.execute("compare_snapshots", {{"last", 2}});
    GIANT_CHECK(two.ok && two.value["snapshots"] == Json::array({3, 4}) && two.value.contains("note") &&
                two.value["grew_every_step"] == 0);
    GIANT_CHECK(commands.execute("clear_snapshots").value["cleared"] == 4);
    GIANT_CHECK(commands.execute("list_snapshots").value["snapshots"].empty());
    GIANT_CHECK(commands.execute("take_snapshot").value["id"] == 5); // ids are never reused

    for (rhi::BufferHandle b : leaked) {
        device->destroy(b);
    }
}
