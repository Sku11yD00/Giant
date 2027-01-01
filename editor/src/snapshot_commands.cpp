// take_snapshot, list_snapshots, compare_snapshots, clear_snapshots: what
// the editor holds alive now, kept and compared, for finding leaks
// (live_snapshot.h; docs/architecture.md, "Finding leaks").
#include "editor_commands.h"

#include "animation_state.h"
#include "audio_state.h"
#include "cutscene_export.h"
#include "cutscene_state.h"
#include "effects_state.h"
#include "hair_state.h"
#include "live_snapshot.h"
#include "mesh_library.h"
#include "nav_state.h"
#include "people_state.h"
#include "physics_state.h"
#include "ragdoll_state.h"
#include "texture_library.h"

#include "giant/core/assert.h"
#include "giant/platform/process_memory.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "snapshot command could not be registered");
}

double seconds_running() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

LiveSnapshot gather(EditorState& state, const ai::CommandRegistry& registry, std::string label) {
    LiveSnapshot snapshot;
    snapshot.label = std::move(label);
    snapshot.seconds = seconds_running();
    LiveReport report(snapshot.rows);

    // The GPU: every buffer and texture by name.
    if (state.device != nullptr) {
        snapshot.frame = state.device->frames_completed();
        std::array<u64, 2> kind_bytes{};
        std::array<u64, 2> kind_count{};
        LiveReport buffers = report.group("gpu buffers");
        LiveReport textures = report.group("gpu textures");
        for (const rhi::LiveResourceGroup& g : state.device->live_resources()) {
            (g.texture ? textures : buffers).add(g.name, g.count, g.bytes);
            kind_bytes[g.texture ? 1 : 0] += g.bytes;
            kind_count[g.texture ? 1 : 0] += g.count;
        }
        // All of a kind too: a leak of resources each named apart (a cell's or an entity's) shows here.
        LiveReport gpu = report.group("gpu");
        gpu.add("all buffers", kind_count[0], kind_bytes[0]);
        gpu.add("all textures", kind_count[1], kind_bytes[1]);
        gpu.add("pipelines", state.device->live_pipelines());
        LiveReport totals = report.group(k_live_totals);
        totals.add("gpu buffers and textures", kind_count[0] + kind_count[1], kind_bytes[0] + kind_bytes[1]);
        const rhi::VideoMemory video = state.device->video_memory();
        if (video.used > 0) {
            totals.add("video memory (as the driver counts it)", 0, video.used);
            totals.add("video memory budget (what Windows gives the program now)", 0, video.budget);
        }
    }
    // The program's own memory, as the OS counts it.
    const platform::ProcessMemory process = platform::process_memory();
    if (process.known) {
        LiveReport totals = report.group(k_live_totals);
        totals.add("program memory (private)", 0, process.private_bytes);
        totals.add("program memory (in RAM)", 0, process.resident);
    }
    // C# scripts (only once .NET runs: a snapshot never starts it).
    if (state.report_scripts) {
        LiveReport scripts = report.group("scripts");
        state.report_scripts(scripts);
    }
    // The scene.
    {
        LiveReport scene = report.group("scene");
        scene.container("entities", state.scene.entities());
        scene.container("people", state.scene.people);
        scene.container("water", state.scene.water);
        scene.container("effects", state.scene.effects);
        scene.container("cutscenes", state.scene.cutscenes);
        scene.container("sound emitters", state.scene.sound_emitters);
        scene.container("reverb zones", state.scene.reverb_zones);
        scene.container("look zones", state.scene.look_zones);
        scene.container("building sets", state.scene.building_sets);
        scene.container("buildings", state.scene.buildings);
        scene.container("weather zones", state.scene.weather_zones);
        scene.container("scatter layers", state.scene.scatter);
        scene.container("places", state.scene.places);
        scene.container("kits", state.scene.kits);
    }
    // (At most CommandRegistry::k_max_history: grows with any undoable action, by design.)
    report.group("editor").add_by_design("undo steps", registry.undo_names().size());
    if (state.renderer != nullptr) {
        const render::Renderer::LiveCounts r = state.renderer->live_counts();
        LiveReport renderer = report.group("renderer");
        renderer.add("meshes", r.meshes);
        renderer.add("skinned meshes", r.skinned);
        renderer.add("textures", r.textures);
        // (Streams with the view: shown, never called a leak.)
        renderer.add_by_design("cluster pool used", 0, state.scene_stats.pool_used_bytes);
    }
    if (state.animation != nullptr) {
        LiveReport animation = report.group("animation");
        animation.add("animated entities", state.animation->animated());
        animation.container("skinned copies of entities", state.animation->copies());
        animation.container("part copies of entities", state.animation->part_copies());
    }
    if (state.hair != nullptr) {
        LiveReport hair = report.group("hair");
        state.hair->report_live(hair);
    }
    if (state.nav != nullptr) {
        LiveReport nav = report.group("nav");
        state.nav->report_live(nav);
    }
    // The editor's systems.
    if (state.meshes != nullptr) {
        LiveReport assets = report.group("assets");
        state.meshes->report_live(assets);
    }
    if (state.textures != nullptr) {
        LiveReport assets = report.group("assets");
        state.textures->report_live(assets);
    }
    if (state.physics != nullptr) {
        LiveReport physics = report.group("physics");
        state.physics->report_live(physics);
    }
    if (state.effects != nullptr) {
        LiveReport effects = report.group("effects");
        state.effects->report_live(effects);
    }
    if (state.cutscenes != nullptr) {
        LiveReport cutscenes = report.group("cutscenes");
        state.cutscenes->report_live(cutscenes);
        if (state.cutscene_export != nullptr) {
            // (3 at most while one runs, let go when it ends.)
            cutscenes.add_by_design("export frames held", state.cutscene_export->held(), state.cutscene_export->held_bytes());
        }
    }
    if (state.people != nullptr) {
        LiveReport people = report.group("people");
        state.people->report_live(people);
    }
    if (state.ragdolls != nullptr) {
        report.group("physics").add("ragdolls", state.ragdolls->size());
    }
    if (state.audio != nullptr) {
        const audio::MixerStats mix = state.audio->mixer().stats();
        report.group("audio").add("voices playing", mix.voices);
    }
    return snapshot;
}

u64 total_of(const LiveSnapshot& s, std::string_view name) {
    for (const LiveRow& row : s.rows) {
        if (row.group == k_live_totals && row.name == name) {
            return row.bytes;
        }
    }
    return 0;
}

Json summary(const LiveSnapshot& s) {
    Json totals = Json::object();
    for (const LiveRow& row : s.rows) {
        if (row.group == k_live_totals) {
            totals[row.name] = row.count != 0 ? Json{{"count", row.count}, {"bytes", row.bytes}} : Json(row.bytes);
        }
    }
    return {{"id", s.id}, {"label", s.label}, {"frame", s.frame}, {"seconds", s.seconds},
            {"rows", s.rows.size()}, {"totals", std::move(totals)}};
}

} // namespace

void register_snapshot_commands(ai::CommandRegistry& registry, EditorState& state) {
    (void)seconds_running(); // (its clock starts with the editor's commands)
    auto kept = std::make_shared<LiveSnapshots>();
    add(registry,
        {"take_snapshot",
         "Records what the editor holds alive now, for finding leaks: every GPU buffer and texture by name (count and bytes), "
         "pipelines, the program's memory as the OS counts it and the GPU memory the driver counts, the C# scripts' heap and "
         "assemblies (with unloaded ones something still holds), the scene's lists, the undo steps, and the counts the "
         "editor's systems keep (meshes, textures, physics bodies, effects, people, voices). Kept under a new id (the newest "
         "32). To find a leak: take one, repeat an action (open and close a world, stomp, reload scripts) and take one after "
         "each time, then compare_snapshots: what grew at every step is made and never let go. Walks every resource: not for every frame.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "label": {"type": "string", "maxLength": 64, "description": "A name for it (default none)."},
             "largest": {"type": "integer", "minimum": 0, "maximum": 100,
                         "description": "Also return this many of its rows, largest in bytes first (default 10; totals not among them)."}}})"),
         true,
         [&state, &registry, kept](const Json& args, CommandContext&) {
             const LiveSnapshot& s = kept->add(gather(state, registry, args.value("label", std::string())));
             std::vector<const LiveRow*> rows;
             for (const LiveRow& row : s.rows) {
                 if (row.group != k_live_totals) {
                     rows.push_back(&row);
                 }
             }
             const usize largest = std::min<usize>(args.value("largest", usize{10}), rows.size());
             std::partial_sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(largest), rows.end(),
                               [](const LiveRow* a, const LiveRow* b) {
                                   return a->bytes != b->bytes ? a->bytes > b->bytes : a->count > b->count;
                               });
             Json out = summary(s);
             Json list = Json::array();
             for (usize i = 0; i < largest; ++i) {
                 list.push_back({{"group", rows[i]->group}, {"name", rows[i]->name}, {"count", rows[i]->count},
                                 {"bytes", rows[i]->bytes}});
             }
             out["largest"] = std::move(list);
             out["kept"] = kept->all().size();
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"list_snapshots", "The snapshots take_snapshot kept, oldest first: id, label, frame, seconds since the editor started, rows and totals.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [kept](const Json&, CommandContext&) {
             Json list = Json::array();
             for (const LiveSnapshot& s : kept->all()) {
                 list.push_back(summary(s));
             }
             return CommandResult::success({{"snapshots", std::move(list)}});
         }});

    add(registry,
        {"compare_snapshots",
         "What changed between snapshots (take_snapshot), oldest first: each row that changed by at least min_bytes or "
         "min_count from the first to the last, with its count and bytes in each. With three or more, `grew_every_step` "
         "marks rows that grew from each snapshot to the next and never fell: the likely leaks, listed first; with four or more, "
         "`grew_most_steps` those that never fell and grew at all steps but one (a leak on most repeats). Totals (they move "
         "with everything) and what grows by design (`by_design`: caches kept for the session, the undo steps, the streamed "
         "cluster pool) are never marked. Then the largest changes in bytes, then in count. With C# running, "
         "`managed_allocated_bytes_per_frame` between the first and last (scripts should allocate none each frame).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "ids": {"type": "array", "x-ref": "snapshot", "minItems": 2, "maxItems": 32, "items": {"type": "integer", "minimum": 1, "maximum": 4294967295},
                     "description": "The snapshots (taken in id order, oldest first, each once; default: the newest `last`)."},
             "last": {"type": "integer", "minimum": 2, "maximum": 32, "description": "Without ids: the newest this many (default: all kept)."},
             "min_bytes": {"type": "integer", "minimum": 0, "description": "Leave out changes smaller in bytes than this and in count than min_count; default 65536."},
             "min_count": {"type": "integer", "minimum": 0, "description": "See min_bytes; default 1."},
             "rising_only": {"type": "boolean", "description": "Only rows that grew (default false)."},
             "limit": {"type": "integer", "minimum": 1, "maximum": 500, "description": "Most rows returned (default 50)."}}})"),
         true,
         [kept](const Json& args, CommandContext&) {
             std::vector<const LiveSnapshot*> chosen;
             if (args.contains("ids")) {
                 for (const Json& id : args["ids"]) {
                     const LiveSnapshot* s = kept->find(id.get<u32>());
                     if (s == nullptr) {
                         return CommandResult::failure("no snapshot " + std::to_string(id.get<u32>()) +
                                                       " (list_snapshots has those kept)");
                     }
                     chosen.push_back(s);
                 }
                 // Oldest first, whatever order they were given in (ids only rise); each once.
                 std::sort(chosen.begin(), chosen.end(), [](const LiveSnapshot* a, const LiveSnapshot* b) { return a->id < b->id; });
                 chosen.erase(std::unique(chosen.begin(), chosen.end()), chosen.end());
                 if (chosen.size() < 2) {
                     return CommandResult::failure("two different snapshots at least");
                 }
             } else {
                 const auto& all = kept->all();
                 const usize last = std::min(args.value("last", all.size()), all.size());
                 if (last < 2) {
                     return CommandResult::failure("only " + std::to_string(all.size()) + " snapshots are kept; take_snapshot first");
                 }
                 for (usize i = all.size() - last; i < all.size(); ++i) {
                     chosen.push_back(&all[i]);
                 }
             }
             LiveCompareOptions options;
             options.min_bytes = args.value("min_bytes", options.min_bytes);
             options.min_count = args.value("min_count", options.min_count);
             options.rising_only = args.value("rising_only", false);
             const std::vector<LiveChange> changes = compare_live(chosen, options);
             const usize limit = std::min<usize>(args.value("limit", usize{50}), changes.size());
             Json ids = Json::array();
             for (const LiveSnapshot* s : chosen) {
                 ids.push_back(s->id);
             }
             Json list = Json::array();
             usize leaks = 0;
             usize mostly = 0;
             for (const LiveChange& c : changes) {
                 leaks += c.grew_every_step ? 1 : 0;
                 mostly += c.grew_most_steps ? 1 : 0;
             }
             for (usize i = 0; i < limit; ++i) {
                 const LiveChange& c = changes[i];
                 list.push_back({{"group", c.group}, {"name", c.name}, {"count_change", c.count_change},
                                 {"bytes_change", c.bytes_change}, {"counts", c.counts}, {"bytes", c.bytes},
                                 {"grew_every_step", c.grew_every_step}, {"grew_most_steps", c.grew_most_steps},
                                 {"by_design", !c.may_leak}});
             }
             const LiveSnapshot& first = *chosen.front();
             const LiveSnapshot& last = *chosen.back();
             const u64 frames = last.frame - std::min(first.frame, last.frame);
             Json result(
                 {{"snapshots", std::move(ids)},
                  {"seconds", last.seconds - first.seconds},
                  {"frames", frames},
                  {"grew_every_step", leaks},
                  {"grew_most_steps", mostly},
                  {"changes", std::move(list)},
                  {"more", changes.size() - limit},
                  {"program_private_bytes_change",
                   static_cast<double>(total_of(last, "program memory (private)")) -
                       static_cast<double>(total_of(first, "program memory (private)"))}});
             if (chosen.size() < 3) {
                 result["note"] = "with two snapshots nothing can be marked as growing at every step: compare three or more";
             }
             // C# allocation a frame between them: scripts should make none (rule 9).
             const u64 allocated_first = total_of(first, k_managed_allocated);
             const u64 allocated_last = total_of(last, k_managed_allocated);
             if (frames > 0 && allocated_last >= allocated_first && allocated_first > 0) {
                 result["managed_allocated_bytes_per_frame"] =
                     static_cast<double>(allocated_last - allocated_first) / static_cast<double>(frames);
             }
             return CommandResult::success(std::move(result));
         }});

    add(registry,
        {"clear_snapshots", "Forgets every snapshot take_snapshot kept (ids go on from where they were).",
         Json{{"type", "object"}, {"additionalProperties", false}}, false,
         [kept](const Json&, CommandContext&) {
             const usize count = kept->all().size();
             kept->clear();
             return CommandResult::success({{"cleared", count}});
         }});
}

} // namespace giant::editor
