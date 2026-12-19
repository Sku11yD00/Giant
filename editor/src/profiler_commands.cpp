// get_profiler, set_profiler, save_profile: the profiler's frames and the
// hitches it caught (profiler.h), its pause and hitch line, and a Chrome
// trace of them written out.
#include "editor_commands.h"
#include "profiler.h"

#include "giant/core/assert.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"

#include <algorithm>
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
    GIANT_ASSERT(added, "a profiler command is registered twice");
}

// A frame: its times, and its phases and GPU passes over `over_ms`, the longest first.
Json frame_json(const Profiler& p, const Profiler::Frame& f, float over_ms) {
    std::vector<std::pair<float, usize>> phases;
    for (usize i = 0; i < f.phases.size(); ++i)
        if (f.phases[i] > over_ms) phases.emplace_back(f.phases[i], i);
    std::sort(phases.begin(), phases.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    Json cpu = Json::array();
    for (const auto& [ms, i] : phases) cpu.push_back({{"name", frame_phase_name(i)}, {"ms", ms}});
    std::vector<Profiler::GpuSlice> passes(f.gpu.begin(), f.gpu.begin() + f.gpu_count);
    std::sort(passes.begin(), passes.end(), [](const auto& a, const auto& b) { return a.ms != b.ms ? a.ms > b.ms : a.name < b.name; });
    Json gpu = Json::array();
    for (const Profiler::GpuSlice& s : passes) {
        if (s.ms <= over_ms) continue;
        gpu.push_back({{"name", s.name < p.gpu_names().size() ? p.gpu_names()[s.name] : std::string("other")}, {"ms", s.ms}});
    }
    return {{"index", f.index},  {"ms", f.ms},         {"cpu_ms", f.cpu_ms}, {"gpu_ms", f.gpu_ms},
            {"hitch", f.hitch},  {"window", f.window}, {"phases", std::move(cpu)}, {"gpu", std::move(gpu)},
            {"device", {{"wait_ms", f.device.wait_ms}, {"release_ms", f.device.release_ms}, {"created", f.device.created},
                        {"allocations", f.device.allocations}, {"released", f.device.released}}}};
}

Json state_json(const Profiler& p) {
    return {{"paused", p.paused()},         {"kept", p.size()},           {"most", Profiler::k_frames},
            {"recorded", p.recorded()},     {"hitches", p.hitches()},     {"captures", p.capture_count()},
            {"median_ms", p.median_ms()},   {"hitch_ms", p.hitch_ms()},   {"line_ms", p.line_ms()}};
}

} // namespace

void register_profiler_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"get_profiler",
         "The profiler (Unity's and Godot's; Debug > Profiler draws it): the last 600 frames kept whole, each with its "
         "main thread's phases (as get_engine_info's: events, physics, render and its sections, terrain and its parts, "
         "...), its GPU passes (timestamps: of a frame or two before), CPU time and the device's waits; and the "
         "hitches it caught (a frame over the hitch line: 1.5 times the median and 2 ms over it, or set_profiler's "
         "`hitch_ms`), each kept with the 2 frames before it and the 2 after (the GPU's numbers of a hitch come a frame or two late; the 16 newest). Returns `paused`, `kept`, `most`, "
         "`recorded`, `hitches` (caught, ever), `captures`, `median_ms`, `hitch_ms` (0: from the median), `line_ms`; "
         "with `frames` n (1 to 600), the newest n frames {index, ms, cpu_ms, gpu_ms, hitch, window: the window itself "
         "was handled, phases and gpu over `over_ms` (default 0.05) longest first, device}; with `hitches` true, `captures_kept`: the "
         "captures {index, line_ms, hitch_at: the hitch's place in frames, frames}; with `frame` an index, that frame (fails when it is not kept).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", Profiler::k_frames}}},
                {"hitches", {{"type", "boolean"}}},
                {"frame", {{"type", "integer"}, {"minimum", 0}}},
                {"over_ms", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.profiler == nullptr) return CommandResult::failure("the profiler is not available here");
             const Profiler& p = *state.profiler;
             const float over = args.value("over_ms", 0.05f);
             Json out = state_json(p);
             if (args.contains("frames")) {
                 const usize n = std::min(args["frames"].get<usize>(), p.size());
                 Json list = Json::array();
                 for (usize i = p.size() - n; i < p.size(); ++i) list.push_back(frame_json(p, p.frame(i), over));
                 out["frames"] = std::move(list);
             }
             if (args.value("hitches", false)) {
                 Json list = Json::array();
                 for (usize ci = 0; ci < p.capture_count(); ++ci) {
                     const Profiler::Capture& c = p.capture(ci);
                     Json frames = Json::array();
                     for (const Profiler::Frame& f : c.frames) frames.push_back(frame_json(p, f, over));
                     list.push_back({{"index", c.index}, {"line_ms", c.line_ms}, {"hitch_at", c.hitch_at}, {"frames", std::move(frames)}});
                 }
                 out["captures_kept"] = std::move(list);
             }
             if (args.contains("frame")) {
                 const Profiler::Frame* f = p.find(args["frame"].get<u64>());
                 if (f == nullptr) return CommandResult::failure("frame " + args["frame"].dump() + " is not kept (get_profiler `frames` lists those that are)");
                 out["frame"] = frame_json(p, *f, over);
             }
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"set_profiler",
         "Sets the profiler (get_profiler): `paused` true stops it adding frames (to look at what it has; the frame "
         "times get_engine_info and the gates read go on); `hitch_ms` the hitch line in ms (0: from the median, 1.5 "
         "times it and 2 ms over it; up to 1000); `clear` true lets its frames and captures go. View state, not "
         "undoable. Returns get_profiler's.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"paused", {{"type", "boolean"}}},
                {"hitch_ms", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.profiler == nullptr) return CommandResult::failure("the profiler is not available here");
             Profiler& p = *state.profiler;
             if (args.contains("paused")) p.set_paused(args["paused"].get<bool>());
             if (args.contains("hitch_ms")) p.set_hitch_ms(args["hitch_ms"].get<float>());
             if (args.value("clear", false)) p.clear();
             return CommandResult::success(state_json(p));
         }});

    add(registry,
        {"save_profile",
         "Writes the profiler's frames as a Chrome trace (JSON) at `path`: open it in chrome://tracing or "
         "ui.perfetto.dev. The main thread's phases are laid end to end in their order inside each frame (the "
         "renderer's sections inside `render`, the terrain's parts inside `terrain`: their times are measured, their "
         "order within a frame is not), the GPU's passes on a track of their own (a frame or two behind). `frames` "
         "the newest n (default all kept), or `hitch` i: the i-th capture get_profiler lists (0 oldest) with the "
         "frames before and after it. Returns {path, frames, bytes}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}},
                {"frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", Profiler::k_frames}}},
                {"hitch", {{"type", "integer"}, {"minimum", 0}, {"maximum", Profiler::k_captures - 1}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.profiler == nullptr) return CommandResult::failure("the profiler is not available here");
             const Profiler& p = *state.profiler;
             std::vector<const Profiler::Frame*> frames;
             if (args.contains("hitch")) {
                 if (args.contains("frames")) return CommandResult::failure("give `frames` or `hitch`, not both");
                 const usize i = args["hitch"].get<usize>();
                 if (i >= p.capture_count()) {
                     return CommandResult::failure("there are " + std::to_string(p.capture_count()) + " hitches caught");
                 }
                 for (const Profiler::Frame& f : p.capture(i).frames) frames.push_back(&f);
             } else {
                 const usize n = std::min(args.value("frames", p.size()), p.size());
                 for (usize i = p.size() - n; i < p.size(); ++i) frames.push_back(&p.frame(i));
             }
             if (frames.empty()) return CommandResult::failure("no frames kept yet");
             const std::string text = p.chrome_trace(frames);
             const std::string path = args["path"].get<std::string>();
             if (!write_text_file(path_from_utf8(path), text)) return CommandResult::failure("could not write " + path);
             return CommandResult::success(Json{{"path", path}, {"frames", frames.size()}, {"bytes", text.size()}});
         }});
}

} // namespace giant::editor
