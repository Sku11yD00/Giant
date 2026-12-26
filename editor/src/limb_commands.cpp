// set_limbs, get_limbs: a giant's limbs as bodies (limb_state.h).
#include "editor_commands.h"
#include "limb_state.h"

#include "giant/core/assert.h"

#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a limb command is registered twice");
}

Json limbs_json(const LimbState& limbs) {
    const LimbState::Settings& s = limbs.settings();
    const LimbState::Stats& st = limbs.stats();
    return Json{{"on", s.on},
                {"from_radius", s.from_radius},
                {"least_radius", s.least_radius},
                {"most", s.most},
                {"within", s.within},
                {"giants", st.giants},
                {"bodies", st.bodies},
                {"left_out", st.left_out},
                {"too_far", st.too_far},
                {"waiting", st.waiting},
                {"made", st.made}};
}

} // namespace

void register_limb_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_limbs",
         "A giant's limbs as bodies: while simulating, each visible skinned entity with `body` none (not the "
         "default `fixed`) whose thickest bone capsule is `from_radius` metres or more as drawn (default 0.5: about three times a "
         "person's size and up) gets a kinematic capsule for each of its bone capsules `least_radius` thick "
         "or more (default 0.1), moved with its pose each frame: the player walks into her, climbs her, "
         "stands on her and is carried, things are pushed, rays and bullets meet her (the hit's entity is "
         "hers, its surface flesh), and they strike what is fixed as they move into it: a kick, or a shoulder "
         "pushing on, wears a breakable kit's pieces down until they come loose. `on` false removes them all. `most` bodies in all (default 512, at most "
         "1024; the giants nearest the player, or the camera when nobody plays, first). One further from "
         "there than `within` metres (default 150) and 20 of her thickest radii has none. Only what is "
         "given changes. View state: not saved.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"from_radius", {{"type", "number"}, {"minimum", 0.01}, {"maximum", 1000}}},
                {"least_radius", {{"type", "number"}, {"minimum", 0.01}, {"maximum", 1000}}},
                {"most", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1024}}},
                {"within", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000000}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.limbs == nullptr) return CommandResult::failure("limbs are not available");
             LimbState::Settings s = state.limbs->settings();
             if (args.contains("on")) s.on = args["on"].get<bool>();
             if (args.contains("from_radius")) s.from_radius = args["from_radius"].get<float>();
             if (args.contains("least_radius")) s.least_radius = args["least_radius"].get<float>();
             if (args.contains("most")) s.most = args["most"].get<u32>();
             if (args.contains("within")) s.within = args["within"].get<float>();
             state.limbs->set_settings(s);
             return CommandResult::success(limbs_json(*state.limbs));
         }});
    add(registry,
        {"get_limbs",
         "A giant's limbs as bodies (set_limbs): the settings (`on`, `from_radius`, `least_radius`, `most`, "
         "`within`) and, as of the last frame, the `giants` that have them, their `bodies`, capsules thick "
         "enough `left_out` (`most` reached, or the physics full), giants `too_far` to have any, those "
         "`waiting` to be made or made again at a new size in a later frame (24 a frame), and bodies `made` "
         "ever. With `id`: that entity's `bodies`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"id", {{"type", "integer"}, {"minimum", 1}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.limbs == nullptr) return CommandResult::failure("limbs are not available");
             Json out = limbs_json(*state.limbs);
             if (args.contains("id")) out["entity"] = {{"id", args["id"]}, {"bodies", state.limbs->bodies_of(args["id"].get<world::EntityId>())}};
             return CommandResult::success(out);
         }});
}

} // namespace giant::editor
