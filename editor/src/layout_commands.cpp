// The editor window's panels and layouts as commands (editor_layout.h), so
// the AI can open what it wants the person to look at. View state, like the
// camera: not undoable.
#include "editor_commands.h"

#include "giant/core/assert.h"

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "layout command could not be registered");
}

} // namespace

void register_layout_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"list_panels",
         "The editor window's panels (name, Window-menu group, what each is for, open or not, where it docks), the "
         "layouts to pick from (set_editor_layout) and the one picked, what the toolbar's Add menu places (each a "
         "create_entity's arguments) and the UI's size (ui_scale: 0 is automatic).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(state.layout.to_json()); }});

    add(registry,
        {"show_panel",
         "Opens (or with open false, closes) one of the editor's panels by name (list_panels names them), its tab brought "
         "to the front of its place. View state: "
         "not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["name"],
             "properties": {"name": {"type": "string", "minLength": 1, "maxLength": 128},
                            "open": {"type": "boolean", "description": "Default true."}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             const std::string name = args["name"].get<std::string>();
             const bool open = args.value("open", true);
             if (!(open ? state.layout.show(name) : state.layout.set_open(name, false))) {
                 return CommandResult::failure("no panel named " + name + " (list_panels)");
             }
             return CommandResult::success({{"name", name}, {"open", args.value("open", true)}});
         }});

    add(registry,
        {"set_editor_layout",
         "Picks a layout of the editor's panels (preset: list_panels names them; the panels it shows open, the rest "
         "close, and they dock in their places) and how big the UI is drawn (ui_scale 0.5 to 3; 0 is automatic, by the "
         "window's height). redock true docks the open panels in their places again, as they are. View state, kept "
         "between runs: not undoable. Nothing changes if any argument is refused.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"preset": {"type": "string", "minLength": 1, "maxLength": 128},
                            "ui_scale": {"type": "number", "minimum": 0, "maximum": 3},
                            "redock": {"type": "boolean"}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             EditorLayout& layout = state.layout;
             // Every argument checked before any is taken.
             if (args.contains("preset")) {
                 const std::string name = args["preset"].get<std::string>();
                 bool known = false;
                 for (const LayoutPreset& p : layout.presets()) known = known || p.name == name;
                 if (!known) return CommandResult::failure("no layout named " + name + " (list_panels)");
             }
             const float before = layout.ui_scale_setting();
             if (args.contains("ui_scale") && !layout.set_ui_scale_setting(args["ui_scale"].get<float>())) {
                 return CommandResult::failure("ui_scale is 0 (automatic) or 0.5 to 3");
             }
             if (args.contains("preset") && !layout.apply_preset(args["preset"].get<std::string>())) {
                 (void)layout.set_ui_scale_setting(before); // (checked above: not reached)
                 return CommandResult::failure("no such layout");
             }
             if (args.value("redock", false)) layout.request_dock(layout.preset());
             return CommandResult::success({{"preset", state.layout.preset()}, {"ui_scale", state.layout.ui_scale_setting()}});
         }});
}

} // namespace giant::editor
