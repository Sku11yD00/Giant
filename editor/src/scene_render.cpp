#include "scene_render.h"

#include "road_bodies.h"
#include "drawn_pose.h"
#include "far_ground.h"
#include "scatter_placer.h"
#include "texture_library.h"

#include "giant/sim/swing.h"
#include "giant/world/weather.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>
#include <tuple>
#include <utility>

namespace giant::editor {

bool glass_cut_edge(const world::Material& look, std::string_view part, world::Material& edge) {
    if (!look.glass || !part.starts_with("Inside")) return false;
    edge = look;
    edge.base_color = {look.base_color.x * 0.5f, look.base_color.y * 0.82f, look.base_color.z * 0.66f};
    edge.roughness = std::max(look.roughness, 0.45f);
    edge.refraction = 0.0f;
    return true;
}

namespace {

// SceneFrame::skin_key's words a look: MaterialKey bits 19 to 27, 52 to 55, then its gloss's,
// then its transmission map's ref's, then its masks' ref's.
constexpr usize k_skin_key_words = 16;
constexpr usize k_skin_gloss_word = 56 + SceneFrame::k_hair_key_more_words;
// SceneFrame::eye_key's words a look: MaterialKey bits 29 to 40, then the k_eye_more_words from
// k_eye_more_word.
constexpr usize k_eye_more_word = k_skin_gloss_word + 1;
constexpr usize k_eye_more_words = 23;
constexpr usize k_eye_key_words = 12 + k_eye_more_words;
// Skin's transmission map's ref (then the grime's words, k_grime_word).
constexpr usize k_skin_through_word = k_eye_more_word + k_eye_more_words;
// The material's grime (world::Grime: its copy tone, noise and its size, dirt from the ground and its height, its seam,
// glass's smudges, prints, dust and spots, rain streaks, algae and how abandoned), from here to the key's end.
constexpr usize k_skin_masks_word = k_skin_through_word + 1; // skin's masks' ref
constexpr usize k_grime_word = k_skin_masks_word + 1;
constexpr usize k_grime_words = 13;
// Its glow and light-through maps' refs, 1 if it has a through_color, and that colour.
constexpr usize k_glow_word = k_grime_word + k_grime_words;
constexpr usize k_glow_words = 6;
// Then a road's section (RoadLook's tiling, puddles, tracks and dry roughness, and how it wears its images; 0 for what is none), to the key's end.
constexpr usize k_road_word = k_glow_word + k_glow_words;
constexpr usize k_road_words = 7;
static_assert(k_road_word + k_road_words == std::size(SceneFrame::MaterialKey{}.bits), "the material key's words");
// A hair card look's key words: MaterialKey bits 42 to 51, then from k_hair_key_more on
// (SceneFrame::k_hair_key_more_words of them: Character Creator's numbers and maps).
constexpr usize k_hair_key_more = 56;
constexpr usize k_hair_key_words = 10 + SceneFrame::k_hair_key_more_words;

// Unique in the process: a renderer handed cells by another SceneFrame
// never takes one version for another.
u64 new_version() {
    static std::atomic<u64> next_version{1};
    return next_version.fetch_add(1, std::memory_order_relaxed);
}

render::BuiltinMesh builtin(world::Shape shape) {
    switch (shape) {
    case world::Shape::sphere: return render::BuiltinMesh::sphere;
    case world::Shape::plane: return render::BuiltinMesh::plane;
    default: break;
    }
    return render::BuiltinMesh::cube;
}

// The textures a material's maps ask for (requested from the library),
// k_no_ref each for none. `textured`: drawn on something with uvs (built-in
// shapes, meshes whose file has them); else it draws the plain values.
// Looked up once a scene_frame call for each material's maps (a kit piece
// placed ten thousand times asks once).
TextureLibrary::MaterialRefs texture_refs(const world::Material& m, bool textured, SceneFrame& out) {
    TextureLibrary::MaterialRefs refs;
    refs.fill(TextureLibrary::k_no_ref);
    if (out.textures == nullptr || !textured || m.maps.empty()) return refs;
    const auto [it, added] = out.maps_seen.try_emplace(&m.maps);
    if (added) it->second = out.textures->request(m.maps, m.skin && !m.eye ? &*m.skin : nullptr, m.through_color.has_value());
    return it->second;
}

// Whether a shape (and its file, for a mesh) has uvs to draw maps with.
bool has_uvs(world::Shape shape, const MeshLibrary::Mesh* mesh) {
    switch (shape) {
    case world::Shape::cube:
    case world::Shape::sphere:
    case world::Shape::plane: return true;
    case world::Shape::mesh: return mesh != nullptr && mesh->has_uvs;
    default: return false;
    }
}

// `alpha_cutoff`: the material's own (the row's may be 0 while unused).
// `road_dry`, `glass`, `road_image` and `base_color`: SceneFrame::MaterialKind's.
void set_textures(render::Material& r, const TextureLibrary::MaterialRefs& refs, TextureLibrary& textures,
                  float alpha_cutoff, float road_dry, bool glass, const RoadImageLook& road_image, const Vec3& base_color) {
    // (A road's roughness image, shifted on a dry road by its own mean: known once the image is read.)
    const TextureLibrary::Entry* rough = road_dry != SceneFrame::k_not_a_road ? textures.entry(refs[2]) : nullptr;
    r.road_dry_shift = rough != nullptr ? world::road_dry_shift(road_dry, rough->roughness_mean) : 0.0f;
    r.base_color_texture = textures.id(refs[0]);
    r.normal_texture = textures.id(refs[1]);
    r.roughness_metal_texture = textures.id(refs[2]);
    r.occlusion_texture = textures.id(refs[3]);
    r.emissive_texture = textures.id(refs[4]);
    r.emissive_mapped = refs[4] != TextureLibrary::k_no_ref;
    const TextureLibrary::Entry* lit = r.emissive_texture != render::k_no_texture ? textures.entry(refs[4]) : nullptr;
    r.emissive_average = lit != nullptr ? lit->summary.average_at(0.0f) : Vec3{1.0f, 1.0f, 1.0f};
    r.through_texture = textures.id(refs[5]);
    // The voxel world's view of the base colour texture, while it is drawn.
    const TextureLibrary::Entry* e = r.base_color_texture != render::k_no_texture ? textures.entry(refs[0]) : nullptr;
    r.base_color_average = e != nullptr ? e->summary.average_at(alpha_cutoff) : Vec3{1.0f, 1.0f, 1.0f};
    r.coverage = e != nullptr ? e->summary.coverage_at(alpha_cutoff) : 1.0f;
    // A cut-out draws nothing until its colour image comes (leaves and hair flashed as whole cards).
    if (alpha_cutoff > 0.0f && !glass) textures.keep(refs[0]);
    if (alpha_cutoff > 0.0f && !glass && r.base_color_texture == render::k_no_texture) {
        r.base_color_texture = textures.clear_until_ready(refs[0]);
        if (r.base_color_texture != render::k_no_texture) r.coverage = 0.0f;
    }
    // A road's picture (its colour tells how it lies: a tile until that is here).
    r.road_image = {};
    if (road_dry == SceneFrame::k_not_a_road) return;
    const bool slab = r.road_repeat <= 0.0f; // (thrown off one)
    if (slab) r.base_color = base_color;
    const TextureLibrary::Entry* color = textures.entry(refs[0]);
    if (color == nullptr || color->width == 0 || color->height == 0) return;
    const TextureLibrary::Entry* normal = textures.entry(refs[1]);
    const RoadPicture picture = road_picture(color->summary, normal != nullptr && normal->width != 0 ? &normal->summary : nullptr, road_image);
    const world::RoadImageFit& fit = picture.fit;
    if (!fit.strip) return;
    if (slab) {
        // (Not the whole road over again on each side of a slab, lines, verges and all: its bare surface's colour.)
        r.base_color = {base_color.x * picture.color.x, base_color.y * picture.color.y, base_color.z * picture.color.z};
        r.base_color_texture = r.normal_texture = r.roughness_metal_texture = r.occlusion_texture = render::k_no_texture;
        return;
    }
    r.base_color_average = picture.color;
    const float length = road_image.length > 0.0f
                             ? road_image.length
                             : world::road_image_length(fit, road_image.width, static_cast<float>(color->width) / static_cast<float>(color->height));
    r.road_image = {true, fit.half, fit.turned, length, fit.from, fit.to, road_image.clear_crossings ? fit.plain_from : 0.0f,
                    road_image.clear_crossings ? fit.plain_to : 0.0f, road_image.clear_crossings ? picture.color : Vec3{0.0f, 0.0f, 0.0f}};
}

// The material's index in the table, adding it if new, and one more user.
// `terrain`: the ground's, shaded from the frame's terrain layers.
// `wind`: another material's sway and flutter in place of `m`'s own, and
// `surface`: another's surface settings (two sides, translucency, cut-out,
// canopy): a mesh part's look on an entity (every part bends as the entity
// does; a part's file look says nothing of its surface, so the entity's,
// but for a part that came in as hair cards, which has its own).
constexpr u32 k_no_face = ~0u;

// The slot of an entity's face (k_no_face when they are all taken), its maps asked for.
u32 face_slot(SceneFrame& out, world::EntityId entity, const std::shared_ptr<const FaceWrinkles>& wrinkles, const world::SkinLook& skin,
              const world::MaterialMaps& maps) {
    u32 free_slot = k_no_face;
    const world::ColourShade shade = maps.base_color.empty() ? world::ColourShade{} : maps.shade.drawn();
    const TextureLibrary::Key over = TextureLibrary::normal_key(maps); // (its second normal map, if one is drawn)
    const float over_strength = over.second.empty() ? 0.0f : over.strength;
    world::SkinShine shine; // (as glossy by area, and as wet, as the skin it lies over)
    shine.areas = skin.shine.areas;
    shine.wet_spots = skin.shine.wet_spots;
    if (!shine.wet_spots.empty()) shine.wet = skin.shine.wet;
    for (usize i = 0; i < out.faces.size(); ++i) {
        const SceneFrame::Face& f = out.faces[i];
        if (f.entity == entity && f.wrinkles == wrinkles && f.shine == shine && f.shade == shade && f.normal_second == over.second &&
            f.normal_second_strength == over_strength) {
            return static_cast<u32>(i);
        }
        // (The entity's mesh or its skin's shine changed: its slot goes on to the new one's, as nothing drawn
        // names the old any more.)
        if (out.faces[i].entity == entity) {
            free_slot = static_cast<u32>(i);
            break;
        }
        if (out.faces[i].entity == 0 && free_slot == k_no_face) free_slot = static_cast<u32>(i);
    }
    if (free_slot == k_no_face) {
        if (out.faces.size() >= render::k_max_skin_wrinkles) return k_no_face;
        free_slot = static_cast<u32>(out.faces.size());
        out.faces.emplace_back();
    }
    SceneFrame::Face& face = out.faces[free_slot];
    face = {};
    face.entity = entity;
    face.wrinkles = wrinkles;
    face.shine = shine;
    face.shade = shade;
    face.normal_second = over.second;
    face.normal_second_strength = over_strength;
    face.maps.fill(TextureLibrary::k_no_ref);
    if (out.textures != nullptr) {
        for (u32 set = 0; set < render::k_wrinkle_sets; ++set) {
            TextureLibrary::Key normal(wrinkles->normal[set], TextureLibrary::Slot::normal, wrinkles->normal_green_down);
            // (The skin's second normal map under the creases too, where both are of one green.)
            if (!normal.path.empty() && !over.second.empty() && wrinkles->normal_green_down == over.green_down) {
                normal.second = over.second;
                normal.strength = over.strength;
            }
            face.maps[set] = out.textures->request(normal);
            TextureLibrary::Key rough(wrinkles->roughness[set], TextureLibrary::Slot::roughness_metal);
            rough.grey = 1;
            rough.shine = shine;
            rough.normal = wrinkles->normal[set]; // (rougher far off by its own creases, as a material's is by its normal map)
            face.maps[3 + set] = out.textures->request(rough);
            face.maps[6 + set] = out.textures->request(TextureLibrary::colour_key(wrinkles->base_color[set], shade));
        }
    }
    return free_slot;
}

// The slot of an entity's skin glow (k_no_face: not wanted, or they are all taken: no glow).
// A slot whose entity is no longer wanted is free (that one was redrawn without it).
u32 glow_slot(SceneFrame& out, world::EntityId entity) {
    if (out.glow_wanted == nullptr || !out.glow_wanted->contains(entity)) return k_no_face;
    u32 free_slot = k_no_face;
    for (usize i = 0; i < out.glow_entities.size(); ++i) {
        if (out.glow_entities[i] == entity) return static_cast<u32>(i);
        if (free_slot == k_no_face && !out.glow_wanted->contains(out.glow_entities[i])) free_slot = static_cast<u32>(i);
    }
    if (free_slot == k_no_face) {
        if (out.glow_entities.size() >= render::k_max_skin_glows) return k_no_face;
        free_slot = static_cast<u32>(out.glow_entities.size());
        out.glow_entities.push_back(0);
    }
    out.glow_entities[free_slot] = entity;
    return free_slot;
}

// A look's scatter within what the renderer takes (so looks it would draw alike are one).
float skin_scatter(const world::SkinLook& s) { return std::clamp(s.scatter, 0.0005f, 100.0f); }

// While it lives, looks are of the file `mesh` (null: of none): named after an evergreen, its green stays.
struct OfMesh {
    OfMesh(SceneFrame& frame, const MeshLibrary::Mesh* mesh) : out(frame), was(frame.evergreen_mesh) {
        out.evergreen_mesh = mesh != nullptr && world::looks_evergreen(mesh->path);
    }
    ~OfMesh() { out.evergreen_mesh = was; }
    OfMesh(const OfMesh&) = delete;
    OfMesh& operator=(const OfMesh&) = delete;
    SceneFrame& out;
    bool was;
};

// (`skin_sized`: its skin spreads light over the look's scatter times the size it is drawn at
// (render::Material::skin_sized): a mesh's; shapes, and scattered things whatever their size,
// keep the look's own.)
u32 material_index(const world::Material& m, SceneFrame& out, bool textured = false, bool terrain = false,
                   const world::Material* wind = nullptr, const world::Material* surface = nullptr,
                   u32 face = k_no_face, bool skin_sized = false, u32 glow = k_no_face, const RoadLook* road = nullptr, bool ground = false) {
    const world::Material& bends = wind != nullptr ? *wind : m;
    const world::Material& w = surface != nullptr ? *surface : m;
    SceneFrame::MaterialKey key{};
    const float values[10] = {m.base_color.x, m.base_color.y, m.base_color.z, m.roughness, m.metallic,
                              m.emissive.x,   m.emissive.y,   m.emissive.z,   bends.sway,      bends.flutter};
    std::memcpy(key.bits, values, sizeof(values));
    const TextureLibrary::MaterialRefs refs = texture_refs(m, textured, out);
    std::copy(refs.begin(), refs.begin() + 4, key.bits + 10);
    key.bits[14] = (terrain ? 1u : 0u) | (ground ? 8u : 0u);
    key.bits[15] = (w.two_sided ? 1u : 0u) | (w.casts_shadow ? 0u : 2u) | (m.soft_reflections ? 4u : 0u) |
                   (w.glow_light ? 0u : 1u << 22);
    // (Its glow's motion, to the 128th: only what glows and moves is told apart by it.)
    const bool glow_moves = w.glow_motion != world::GlowMotion::steady && !terrain && !(m.emissive == Vec3{});
    const u32 glow_phase = glow_moves && w.glow_motion == world::GlowMotion::flicker ? out.glow_phase % 8u : 0u;
    if (glow_moves) {
        key.bits[15] |= static_cast<u32>(w.glow_motion) << 3 | glow_phase << 5 |
                        static_cast<u32>(std::clamp(w.glow_dip, 0.0f, 1.0f) * 127.0f + 0.5f) << 8 |
                        static_cast<u32>(std::clamp(w.glow_speed, 0.0f, world::k_most_glow_speed) * 127.0f + 0.5f) << 15;
    }
    std::memcpy(&key.bits[16], &w.translucency, 4);
    std::memcpy(&key.bits[17], &w.alpha_cutoff, 4);
    std::memcpy(&key.bits[18], &w.canopy, 4);
    // (The ground has its own: its layers' brightness drifting over the land, terrain.slang.)
    // (Every part of a mesh drawn in parts takes the entity's grime, as it takes its wind: `bends`
    // is the entity's material there. Parts shaded by looks of their own, skin, eyes, hair cards and
    // glass, take none: the renderer leaves them out by what they are drawn as.)
    // (Glass's wear is the look's own, as glass is: a window in a house's file takes the window's.)
    // (But how abandoned it is, it is as the thing it is in.)
    const std::optional<float> stood_empty = m.glass && bends.grime.abandoned ? bends.grime.abandoned : out.abandoned;
    const world::GrimeValues grime = terrain ? world::GrimeValues{0.0f, 0.0f}
                                             : world::grime_of(m.glass ? m : bends, stood_empty);
    std::memcpy(&key.bits[k_grime_word], &grime.copy_tone, 4);
    std::memcpy(&key.bits[k_grime_word + 1], &grime.noise, 4);
    std::memcpy(&key.bits[k_grime_word + 2], &grime.noise_size, 4);
    std::memcpy(&key.bits[k_grime_word + 3], &grime.ground, 4);
    std::memcpy(&key.bits[k_grime_word + 4], &grime.ground_height, 4);
    std::memcpy(&key.bits[k_grime_word + 5], &grime.seam, 4);
    std::memcpy(&key.bits[k_grime_word + 6], &grime.smudges, 4);
    std::memcpy(&key.bits[k_grime_word + 7], &grime.prints, 4);
    std::memcpy(&key.bits[k_grime_word + 8], &grime.dust, 4);
    std::memcpy(&key.bits[k_grime_word + 9], &grime.spots, 4);
    std::memcpy(&key.bits[k_grime_word + 10], &grime.streaks, 4);
    std::memcpy(&key.bits[k_grime_word + 11], &grime.algae, 4);
    std::memcpy(&key.bits[k_grime_word + 12], &grime.abandoned, 4);
    // Its glow map and its own colour of the light through it (none on the ground: its layers').
    const bool through_tinted = m.through_color.has_value() && !terrain;
    const Vec3 through_color = through_tinted ? *m.through_color : Vec3{1.0f, 1.0f, 1.0f};
    key.bits[k_glow_word] = terrain ? TextureLibrary::k_no_ref : refs[4];
    key.bits[k_glow_word + 1] = through_tinted ? refs[5] : TextureLibrary::k_no_ref;
    key.bits[k_glow_word + 2] = through_tinted ? 1u : 0u;
    std::memcpy(&key.bits[k_glow_word + 3], &through_color.x, 4);
    std::memcpy(&key.bits[k_glow_word + 4], &through_color.y, 4);
    std::memcpy(&key.bits[k_glow_word + 5], &through_color.z, 4);
    if (road != nullptr) {
        const RoadImageLook& image = road->image;
        const float wears = static_cast<float>(static_cast<u32>(image.kind) | static_cast<u32>(image.way) << 4u | (image.clear_crossings ? 256u : 0u) | (image.flipped ? 512u : 0u));
        const float section[k_road_words] = {road->tiling, road->puddles, road->tracks, road->dry_roughness, wears, image.length, image.width};
        std::memcpy(&key.bits[k_road_word], section, sizeof(section));
    }
    u32 detail = TextureLibrary::k_no_ref;
    u32 displacement = TextureLibrary::k_no_ref;
    u32 through = TextureLibrary::k_no_ref;
    u32 masks = TextureLibrary::k_no_ref;
    if (m.skin && !m.eye && !terrain) {
        const world::SkinLook& s = *m.skin;
        // Its detail, displacement and transmission maps, as the material's own maps are
        // asked for (only drawn on something with uvs; displacement only with relief to
        // push, transmission only with light to let through).
        if (out.textures != nullptr && textured &&
            (!s.detail_normal.empty() || !s.displacement.empty() || !s.transmission_map.empty() || !s.detail_mask.empty() ||
             !s.spread_mask.empty())) {
            const auto [seen, added] = out.skin_seen.try_emplace(&s);
            if (added) {
                seen->second[0] = s.detail_normal.empty() ? TextureLibrary::k_no_ref : out.textures->request(s);
                seen->second[1] = s.displacement.empty() || s.relief_levels == 0 || s.displacement_depth <= 0.0f
                                      ? TextureLibrary::k_no_ref
                                      : out.textures->request_displacement(s);
                seen->second[2] = s.transmission_map.empty() || !(s.transmission > 0.0f)
                                      ? TextureLibrary::k_no_ref
                                      : out.textures->request_transmission(s);
                seen->second[3] = out.textures->request_masks(s);
            }
            detail = seen->second[0];
            displacement = seen->second[1];
            through = seen->second[2];
            masks = seen->second[3];
        }
        key.bits[19] = 1u | (textured && face != k_no_face ? (face + 1u) << 8 : 0u) | // (a face's skin is its own look,
                       (glow != k_no_face ? (glow + 1u) << 16 : 0u);                 // and a glowing one's)
        const float skin[7] = {skin_scatter(s), s.strength, s.lobe_roughness[0], s.lobe_roughness[1],
                               s.lobe_mix,  s.transmission, s.detail_tiling};
        std::memcpy(&key.bits[20], skin, sizeof(skin));
        key.bits[27] = detail;
        std::memcpy(&key.bits[52], &s.detail_strength, 4);
        key.bits[53] = displacement;
        std::memcpy(&key.bits[54], &s.displacement_depth, 4);
        key.bits[55] = s.relief_levels;
        // (As the renderer takes it: 2 more with a shine of its own, whose maps are the roughness texture's.)
        const float gloss = (std::isfinite(s.gloss) ? std::clamp(s.gloss, 0.0f, 1.0f) + 0.0f : 1.0f) + (s.shine.empty() ? 0.0f : 2.0f);
        std::memcpy(&key.bits[k_skin_gloss_word], &gloss, 4);
        key.bits[k_skin_through_word] = through;
        key.bits[k_skin_masks_word] = masks;
        key.bits[14] |= skin_sized ? 4u : 0u;
    }
    if (m.eye && !terrain) {
        const world::EyeLook& e = *m.eye;
        key.bits[28] = 1u;
        const float eye[12] = {e.iris_radius,  e.pupil_radius, e.iris_depth,  e.limbal,
                               e.limbal_darkness, e.iris_color.x, e.iris_color.y, e.iris_color.z,
                               e.painted ? 1.0f : 0.0f, e.cornea_roughness, e.bulge, e.shade};
        std::memcpy(&key.bits[29], eye, sizeof(eye));
        const float more[k_eye_more_words] = {e.shade_color.x,      e.shade_color.y,     e.shade_color.z, e.white_brightness,
                                              e.iris_brightness,    e.shade_from,        e.shade_to,
                                              e.lid_shade,          e.lid_color.x,       e.lid_color.y,   e.lid_color.z,
                                              e.lid_from,           e.lid_to,            e.lid_angle,
                                              e.limbal_from,        e.limbal_to,
                                              e.white_from,         e.white_to,          e.white_color.x, e.white_color.y, e.white_color.z,
                                              e.tear_line,          e.tear_width};
        std::memcpy(&key.bits[k_eye_more_word], more, sizeof(more));
    }
    std::array<u32, 4> hair_maps{TextureLibrary::k_no_ref, TextureLibrary::k_no_ref, TextureLibrary::k_no_ref, TextureLibrary::k_no_ref};
    if (m.hair_cards && !m.skin && !m.eye && !terrain) {
        const world::HairCardLook& h = *m.hair_cards;
        // Its own maps, as skin's are asked for (only drawn on something with uvs).
        if (out.textures != nullptr && textured && (!h.flow_map.empty() || !h.root_map.empty() || !h.id_map.empty() || !h.shine_mask.empty())) {
            const auto [seen, added] = out.hair_seen.try_emplace(&h);
            if (added) seen->second = out.textures->request(h, m.maps);
            hair_maps = seen->second;
        }
        key.bits[41] = 1u;
        const float cards[10] = {h.shine,   h.second_shine, h.shift,       h.backlight,          h.root_darkness,
                                 h.strands, h.variation,    h.depth_shade, h.along_u ? 1.0f : 0.0f, h.flip ? 1.0f : 0.0f};
        std::memcpy(&key.bits[42], cards, sizeof(cards));
        const world::HairDye& d0 = h.dyes[0];
        const world::HairDye& d1 = h.dyes[1];
        const float more[24] = {h.id_shift_dark, h.id_shift_light, h.recolor,       h.root_tip,     h.root_color.x,
                                h.root_color.y,  h.root_color.z,   h.tip_color.x,   h.tip_color.y,  h.tip_color.z,
                                d0.color.x,      d0.color.y,       d0.color.z,      d0.strength,    d0.from,
                                d0.peak,         d0.to,            d0.root_mask,    d0.root_mask_invert, d1.color.x,
                                d1.color.y,      d1.color.z,       d1.strength,     d1.from};
        const float tail[8] = {d1.peak,   d1.to,             d1.root_mask,      d1.root_mask_invert,
                               h.painted, h.painted_color.x, h.painted_color.y, h.painted_color.z};
        static_assert(SceneFrame::k_hair_key_more_words == 24 + 8 + 4);
        std::memcpy(&key.bits[k_hair_key_more], more, sizeof(more));
        std::memcpy(&key.bits[k_hair_key_more + 24], tail, sizeof(tail));
        std::copy(hair_maps.begin(), hair_maps.end(), key.bits + k_hair_key_more + 32);
    }
    // Glass (the look's own; never the ground's).
    const bool glass = m.glass && !terrain;
    key.bits[14] |= glass ? 2u : 0u;
    if (glass) std::memcpy(&key.bits[16], &m.refraction, 4); // (in translucency's place: glass has none)
    // (The glow of what carries a lamp lit only at night: a material of its own, lit_at_night's.)
    const bool night_glow = (out.carries_night_lamp || w.glow_at_night) && !terrain && !(m.emissive == Vec3{});
    key.bits[14] |= night_glow ? 16u : 0u;
    // How its green turns with the year: a part's own word, else the entity's (every part's, as its wind), else by
    // name. (Only what is two-sided turns by itself: render::turns_as.)
    world::SeasonTurn season = terrain ? world::SeasonTurn::automatic : m.season != world::SeasonTurn::automatic ? m.season : bends.season;
    if (season == world::SeasonTurn::automatic && !terrain && w.two_sided &&
        (out.evergreen_mesh || world::looks_evergreen(m.maps.base_color))) {
        season = world::SeasonTurn::evergreen;
    }
    key.bits[14] |= static_cast<u32>(season) << 5;
    const auto [it, added] = out.lookup.try_emplace(key, static_cast<u32>(out.materials.size()));
    if (added) {
        render::Material r;
        r.glass = glass;
        r.refraction = m.refraction;
        r.base_color = m.base_color;
        r.roughness = m.roughness;
        r.metallic = m.metallic;
        r.emissive = m.emissive;
        r.sway = bends.sway;
        r.flutter = bends.flutter;
        r.terrain = terrain;
        r.ground = ground;
        r.skin_sized = (key.bits[14] & 4u) != 0u;
        r.two_sided = w.two_sided;
        r.casts_shadow = w.casts_shadow;
        r.glow_light = w.glow_light;
        r.translucency = w.translucency;
        r.soft_reflections = m.soft_reflections;
        r.through_tinted = through_tinted;
        r.through_color = through_color;
        r.alpha_cutoff = w.alpha_cutoff;
        r.canopy = w.canopy;
        static_assert(static_cast<int>(world::SeasonTurn::grass) == static_cast<int>(render::SeasonTurn::grass) &&
                      static_cast<int>(world::SeasonTurn::evergreen) == static_cast<int>(render::SeasonTurn::evergreen));
        r.season = static_cast<render::SeasonTurn>(season);
        r.copy_tone = grime.copy_tone;
        r.grime_noise = grime.noise;
        r.grime_noise_size = grime.noise_size;
        r.grime_ground = grime.ground;
        r.grime_ground_height = grime.ground_height;
        r.grime_seam = grime.seam;
        r.grime_streaks = grime.streaks;
        r.grime_algae = grime.algae;
        r.grime_abandoned = grime.abandoned;
        r.glass_smudges = grime.smudges;
        r.glass_prints = grime.prints;
        r.glass_dust = grime.dust;
        r.glass_spots = grime.spots;
        if (road != nullptr) {
            r.road_repeat = road->tiling;
            r.road_puddles = road->puddles;
            r.road_tracks = road->tracks;
            // (road_dry_shift: set_textures, from road->dry_roughness.)
        }
        // Skin: a look alike (values and detail map) is shared, so a crowd
        // of one look in many colours takes one.
        u32 look_index = render::k_no_skin_look;
        if (key.bits[19] != 0u) {
            for (usize l = 0; l < out.skin_looks.size(); ++l) {
                if (std::memcmp(&out.skin_key[l * k_skin_key_words], &key.bits[19], 9 * sizeof(u32)) == 0 &&
                    std::memcmp(&out.skin_key[l * k_skin_key_words + 9], &key.bits[52], 4 * sizeof(u32)) == 0 &&
                    out.skin_key[l * k_skin_key_words + 13] == key.bits[k_skin_gloss_word] &&
                    out.skin_key[l * k_skin_key_words + 14] == key.bits[k_skin_through_word] &&
                    out.skin_key[l * k_skin_key_words + 15] == key.bits[k_skin_masks_word]) {
                    look_index = static_cast<u32>(l);
                    break;
                }
            }
            if (look_index == render::k_no_skin_look && out.skin_looks.size() >= render::k_max_skin_looks) {
                out.skin_refused = true; // drawn as plain for now
            }
        }
        if (look_index != render::k_no_skin_look) {
            r.skin_look = look_index;
        } else if (key.bits[19] != 0u && out.skin_looks.size() < render::k_max_skin_looks) {
            const world::SkinLook& s = *m.skin;
            out.skin_key.insert(out.skin_key.end(), &key.bits[19], &key.bits[28]);
            out.skin_key.insert(out.skin_key.end(), &key.bits[52], &key.bits[56]);
            out.skin_key.push_back(key.bits[k_skin_gloss_word]);
            out.skin_key.push_back(key.bits[k_skin_through_word]);
            out.skin_key.push_back(key.bits[k_skin_masks_word]);
            render::SkinLook look;
            look.scatter = skin_scatter(s);
            look.strength = s.strength;
            look.lobe_roughness[0] = s.lobe_roughness[0];
            look.lobe_roughness[1] = s.lobe_roughness[1];
            look.lobe_mix = s.lobe_mix;
            look.transmission = s.transmission;
            look.detail_tiling = s.detail_tiling;
            look.detail_strength = s.detail_strength;
            look.gloss = s.gloss;
            look.shine = !s.shine.empty();
            look.detail_normal = out.textures != nullptr ? out.textures->id(detail) : render::k_no_texture;
            look.displacement = out.textures != nullptr ? out.textures->id(displacement) : render::k_no_texture;
            look.transmission_map = out.textures != nullptr ? out.textures->id(through) : render::k_no_texture;
            look.masks = out.textures != nullptr ? out.textures->id(masks) : render::k_no_texture;
            // (Mesh units, taken as metres: FBX and glTF imports convert to them, so a CC
            // export's millimetres of pores stay millimetres. A mesh made in other units would
            // be displaced by that many of its own.)
            look.displacement_depth = s.displacement_depth;
            look.relief_levels = s.relief_levels;
            const u32 face_bits = (key.bits[19] >> 8) & 255u;
            const u32 glow_bits = (key.bits[19] >> 16) & 255u;
            look.wrinkles = face_bits != 0u ? face_bits - 1u : render::k_no_skin_wrinkles;
            look.glow = glow_bits != 0u ? glow_bits - 1u : render::k_no_skin_glow;
            r.skin_look = static_cast<u32>(out.skin_looks.size());
            out.skin_looks.push_back(look);
            out.skin_detail.push_back(detail);
            out.skin_displacement.push_back(displacement);
            out.skin_transmission.push_back(through);
            out.skin_masks.push_back(masks);
        }
        // An eye: looks alike shared the same way.
        if (key.bits[28] != 0u) {
            for (usize l = 0; l < out.eye_looks.size() && r.eye_look == render::k_no_eye_look; ++l) {
                if (std::memcmp(&out.eye_key[l * k_eye_key_words], &key.bits[29], 12 * sizeof(u32)) == 0 &&
                    std::memcmp(&out.eye_key[l * k_eye_key_words + 12], &key.bits[k_eye_more_word],
                                k_eye_more_words * sizeof(u32)) == 0) {
                    r.eye_look = static_cast<u32>(l);
                }
            }
            if (r.eye_look == render::k_no_eye_look && out.eye_looks.size() >= render::k_max_eye_looks) {
                out.eye_refused = true; // drawn as plain for now
            } else if (r.eye_look == render::k_no_eye_look) {
                const world::EyeLook& e = *m.eye;
                out.eye_key.insert(out.eye_key.end(), &key.bits[29], &key.bits[41]);
                out.eye_key.insert(out.eye_key.end(), &key.bits[k_eye_more_word], &key.bits[k_eye_more_word + k_eye_more_words]);
                render::EyeLook look;
                look.iris_radius = e.iris_radius;
                look.pupil_radius = e.pupil_radius;
                look.iris_depth = e.iris_depth;
                look.limbal = e.limbal;
                look.limbal_darkness = e.limbal_darkness;
                look.limbal_from = e.limbal_from;
                look.limbal_to = e.limbal_to;
                look.white_from = e.white_from;
                look.white_to = e.white_to;
                look.white_color = e.white_color;
                look.iris_color = e.iris_color;
                look.painted = e.painted;
                look.cornea_roughness = e.cornea_roughness;
                look.bulge = e.bulge;
                look.shade = e.shade;
                look.shade_color = e.shade_color;
                look.white_brightness = e.white_brightness;
                look.iris_brightness = e.iris_brightness;
                look.shade_from = e.shade_from;
                look.shade_to = e.shade_to;
                look.lid_shade = e.lid_shade;
                look.lid_color = e.lid_color;
                look.lid_from = e.lid_from;
                look.lid_to = e.lid_to;
                look.lid_angle = e.lid_angle;
                look.tear_line = e.tear_line;
                look.tear_width = e.tear_width;
                r.eye_look = static_cast<u32>(out.eye_looks.size());
                out.eye_looks.push_back(look);
            }
        }
        // Hair cards: looks alike shared the same way.
        if (key.bits[41] != 0u) {
            for (usize l = 0; l < out.hair_card_looks.size() && r.hair_card_look == render::k_no_hair_card_look; ++l) {
                const u32* known = &out.hair_card_key[l * k_hair_key_words];
                if (std::memcmp(known, &key.bits[42], 10 * sizeof(u32)) == 0 &&
                    std::memcmp(known + 10, &key.bits[k_hair_key_more], SceneFrame::k_hair_key_more_words * sizeof(u32)) == 0) {
                    r.hair_card_look = static_cast<u32>(l);
                }
            }
            if (r.hair_card_look == render::k_no_hair_card_look &&
                out.hair_card_looks.size() >= render::k_max_hair_card_looks) {
                out.hair_cards_refused = true; // drawn as plain for now
            } else if (r.hair_card_look == render::k_no_hair_card_look) {
                const world::HairCardLook& h = *m.hair_cards;
                out.hair_card_key.insert(out.hair_card_key.end(), &key.bits[42], &key.bits[52]);
                out.hair_card_key.insert(out.hair_card_key.end(), &key.bits[k_hair_key_more],
                                         &key.bits[k_hair_key_more + SceneFrame::k_hair_key_more_words]);
                render::HairCardLook look;
                look.shine = h.shine;
                look.second_shine = h.second_shine;
                look.shift = h.shift;
                look.backlight = h.backlight;
                look.root_darkness = h.root_darkness;
                look.strands = h.strands;
                look.variation = h.variation;
                look.depth_shade = h.depth_shade;
                look.along_u = h.along_u;
                look.flip = h.flip;
                if (out.textures != nullptr) {
                    look.flow_map = out.textures->id(hair_maps[0]);
                    look.root_map = out.textures->id(hair_maps[1]);
                    look.id_map = out.textures->id(hair_maps[2]);
                    look.shine_mask = out.textures->id(hair_maps[3]);
                }
                look.id_shift_dark = h.id_shift_dark;
                look.id_shift_light = h.id_shift_light;
                look.recolor = h.recolor;
                look.root_tip = h.root_tip;
                look.root_color = h.root_color;
                look.tip_color = h.tip_color;
                look.painted = h.painted;
                look.painted_color = h.painted_color;
                for (usize i = 0; i < 2; ++i) {
                    const world::HairDye& from = h.dyes[i];
                    render::HairCardLook::Dye& to = look.dyes[i];
                    to.color = from.color;
                    to.strength = from.strength;
                    to.from = from.from;
                    to.peak = from.peak;
                    to.to = from.to;
                    to.root_mask = from.root_mask;
                    to.root_mask_invert = from.root_mask_invert;
                }
                r.hair_card_look = static_cast<u32>(out.hair_card_looks.size());
                out.hair_card_looks.push_back(look);
                out.hair_card_maps.push_back(hair_maps);
            }
        }
        const Vec3 r_base = r.base_color; // (as set_textures finds it, before)
        const float road_dry = road != nullptr ? road->dry_roughness : SceneFrame::k_not_a_road;
        if (out.textures != nullptr) set_textures(r, refs, *out.textures, w.alpha_cutoff, road_dry, r.glass, road != nullptr ? road->image : RoadImageLook{}, r.base_color);
        if (night_glow || glow_moves) {
            out.moving_glows.push_back({static_cast<u32>(out.materials.size()), r.emissive, night_glow,
                                        glow_moves ? w.glow_motion : world::GlowMotion::steady, w.glow_dip, w.glow_speed, glow_phase});
        }
        out.materials.push_back(r);
        out.material_textures.push_back(refs);
        out.material_kind.push_back({w.two_sided, w.alpha_cutoff, w.casts_shadow, r.skin_look, r.eye_look, r.hair_card_look, r.glass, road_dry, road != nullptr ? road->image : RoadImageLook{}, r_base});
        out.users.push_back(0);
    }
    ++out.users[it->second];
    return it->second;
}

// The ground's layers for the renderer, their textures requested (and
// their ids as ready now). Made again each frame: at most a few.
// Returns whether their textures changed (so the textures in use are told again).
// Whether the ground is shaded in the terrain pass: with layers, or with dense grass grown on it (the
// pass gives the ground past the grass its colour from afar: RenderSettings::far_grass), as one layer
// of the plain look then. A plain ground with neither is drawn as anything else is: the pass would cost
// the whole view half a millisecond at 4K for what creeps up the foot of things, which takes the plain look
// from FrameInput::plain_ground instead.
bool ground_layered(const world::Scene& scene) {
    if (!scene.terrain.material.layers.empty()) return true;
    return std::any_of(scene.scatter.begin(), scene.scatter.end(),
                       [](const world::ScatterLayer& l) { return l.dense && l.visible && !l.items.empty(); });
}

// Whether a trail is painted with layer `i` (its ground is bare soil: mud in rain).
bool trail_layer(const world::GroundRecipe& recipe, u32 i) {
    return i != 0 && std::any_of(recipe.steps.begin(), recipe.steps.end(), [i](const world::RecipeStep& s) {
        return s.enabled && s.kind == world::RecipeStepKind::path && s.surface == world::PathSurface::trail && s.layer == i;
    });
}

bool terrain_layers(const world::Scene& scene, SceneFrame& out) {
    const std::vector<std::array<u32, 4>> before = std::move(out.terrain_layer_textures);
    out.terrain_layers.clear();
    out.terrain_layer_textures.clear();
    out.plain_ground.reset();
    if (!ground_layered(scene) && !scene.terrain.empty()) {
        render::TerrainLayer& g = out.plain_ground.emplace();
        g.base_color = scene.terrain.material.base_color;
        g.roughness = scene.terrain.material.roughness;
    }
    std::vector<world::TerrainLayer> plain;
    if (scene.terrain.material.layers.empty() && ground_layered(scene)) {
        world::TerrainLayer l;
        l.base_color = scene.terrain.material.base_color;
        l.roughness = scene.terrain.material.roughness;
        plain.push_back(l);
    }
    const std::vector<world::TerrainLayer>& layers = plain.empty() ? scene.terrain.material.layers : plain;
    for (usize i = 0; i < std::min(layers.size(), world::k_max_terrain_layers); ++i) {
        const world::TerrainLayer& l = layers[i];
        render::TerrainLayer r;
        r.base_color = l.base_color;
        r.roughness = l.roughness;
        r.tiling = l.tiling;
        r.far_tiling = l.far_tiling;
        r.patches = world::terrain_layer_patches(l);
        // (Automatic: soil only where the trail is painted, not on a hillside the layer lies on by its bands.)
        r.mud_painted = l.mud < 0.0f;
        r.mud = l.mud >= 0.0f ? l.mud : trail_layer(scene.recipe, static_cast<u32>(i)) ? 1.0f : 0.0f;
        // Relief (stones pushed out of the ground at the layer's own tiling) is drawn on the tiles
        // by the camera: the larger sizes start a tile out (64 m, all in by 80 m), where its stones
        // are a pixel or two. (Held to 256 m at first: on real scans the images' grid then showed
        // from some 30 m all the way there.)
        if (l.relief > 0.0f && !l.relief_map.empty()) r.far_from = static_cast<float>(world::k_cell_size);
        r.min_slope = l.min_slope;
        r.max_slope = l.max_slope;
        r.slope_blend = l.slope_blend;
        r.min_height = l.min_height;
        r.max_height = l.max_height;
        r.height_blend = l.height_blend;
        std::array<u32, 4> refs{TextureLibrary::k_no_ref, TextureLibrary::k_no_ref, TextureLibrary::k_no_ref,
                                TextureLibrary::k_no_ref};
        if (out.textures != nullptr && !l.maps.empty()) {
            world::MaterialMaps maps = l.maps;
            refs = out.textures->request_ground(maps, r.occlusion_packed);
            r.base_color_texture = out.textures->id(refs[0]);
            r.normal_texture = out.textures->id(refs[1]);
            r.roughness_metal_texture = out.textures->id(refs[2]);
        }
        // The relief's height image, where patches meet (the heights it is read between: GroundRelief's).
        if (out.textures != nullptr && r.patches && l.relief > 0.0f && !l.relief_map.empty()) {
            refs[3] = out.textures->request_height(l.relief_map);
            // (Named as soon as it has an id, so the renderer wants it at the size it is read,
            // 1024 a side; read once it is whole and that sharp: from its small first version the
            // edges would change hands twice more while it loads.)
            const TextureLibrary::Entry* e = out.textures->entry(refs[3]);
            const u32 side = e != nullptr ? std::max(e->width, e->height) : 0u;
            if (e != nullptr && e->status == TextureLibrary::Status::ready) {
                r.height_texture = e->id;
                r.height_read = !e->previewed && (side >> e->first_mip) >= std::min(side, 1024u);
            }
        }
        out.terrain_layers.push_back(r);
        out.terrain_layer_textures.push_back(refs);
    }
    return out.terrain_layer_textures != before;
}

render::DecalShape decal_shape(world::DecalShape s) {
    switch (s) {
    case world::DecalShape::disc: return render::DecalShape::disc;
    case world::DecalShape::rectangle: return render::DecalShape::rectangle;
    case world::DecalShape::ring: return render::DecalShape::ring;
    case world::DecalShape::splat: return render::DecalShape::splat;
    case world::DecalShape::cracks: return render::DecalShape::cracks;
    case world::DecalShape::image: return render::DecalShape::image;
    }
    return render::DecalShape::disc;
}

// A lamp an entity or kit piece carries, where it is drawn (`t`).
// The id a lamp's shadows (or, casting none, its lit room) are kept by in
// the renderer, the same frame to frame: its entity and which of its lamps
// (0 the entity's own, 1 + i kit piece i's). put_lamp gives it as the
// shadow id of a lamp that casts and the room id of one that does not
// (render::LocalLight::room_id: its light kept to its room all the same).
u32 lamp_shadow_id(const world::Lamp& lamp, world::EntityId entity, u32 which) {
    (void)lamp;
    u64 h = entity * 0x9e3779b97f4a7c15ull + which;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    const u32 id = static_cast<u32>(h) & 0x7fffffffu; // (the top bit set: effects' lights, effects_state.cpp)
    return id != 0 ? id : 1u;
}

// What it may be shut in and still shine (render::LocalLight::shadow_housing): a bulb's glass or a
// lantern up to about a metre across, whoever's it is (a kit's other piece, a mesh), and the cube or
// sphere carrying it, however large, where it is well inside: solid, its light would never come out.
float lamp_housing(const world::Lamp& lamp, world::Shape shape, const Vec3& s) {
    constexpr float k_lantern = 0.5f;
    const Vec3 at = {std::abs(lamp.offset.x), std::abs(lamp.offset.y), std::abs(lamp.offset.z)};
    const bool inside = (shape == world::Shape::cube && std::max({at.x, at.y, at.z}) < 0.5f) ||
                        (shape == world::Shape::sphere && length(at) < 0.5f);
    if (!inside) return k_lantern;
    const float radius = shape == world::Shape::cube ? 0.8661f : 0.5f; // (of its bounding sphere, at scale 1)
    return std::max(k_lantern, radius * std::max({std::abs(s.x), std::abs(s.y), std::abs(s.z)}) * 1.01f);
}

// (`shape`: what carries it. Cloth's scale is unused: its offset is in metres.)
void put_lamp(render::LocalLight& out, const world::Lamp& lamp, const world::Transform& t, u32 shadow_id,
              world::Shape shape) {
    constexpr float k_radians = 3.14159265358979f / 180.0f;
    const bool scaled = !world::hangs(shape);
    const Vec3 s = scaled ? t.scale : Vec3{1.0f, 1.0f, 1.0f};
    const Vec3 offset = {lamp.offset.x * s.x, lamp.offset.y * s.y, lamp.offset.z * s.z};
    const Vec3 turned = rotate(t.rotation, offset);
    out.position = t.position + DVec3{turned.x, turned.y, turned.z};
    out.color = lamp.color;
    out.intensity = lamp.intensity;
    out.range = lamp.range;
    out.kind = lamp.kind == world::LampKind::spot   ? render::LightKind::spot
               : lamp.kind == world::LampKind::rect ? render::LightKind::rect
                                                    : render::LightKind::point;
    out.direction = rotate(t.rotation, {0.0f, -1.0f, 0.0f});
    out.inner_angle = lamp.inner_degrees * k_radians;
    out.outer_angle = lamp.outer_degrees * k_radians;
    out.source_radius = lamp.source_radius;
    // A rect: its own X by its own Z, scaled with it.
    out.right = rotate(t.rotation, {1.0f, 0.0f, 0.0f});
    out.width = lamp.width * std::abs(s.x);
    out.height = lamp.height * std::abs(s.z);
    out.shadow_id = lamp.shadows ? shadow_id : 0u;
    out.room_id = lamp.shadows ? 0u : shadow_id;
    out.shadow_near = lamp.shadow_near;
    out.mark = lamp.at_night ? SceneFrame::k_night_lamp : 0u;
    out.shadow_housing = lamp_housing(lamp, shape, t.scale);
}

void emit_lamp(const world::Lamp& lamp, const world::Transform& t, SceneFrame::Cell& cell, u32 shadow_id,
               world::Shape shape) {
    if (!lamp.on) return;
    render::LocalLight l;
    put_lamp(l, lamp, t, shadow_id, shape);
    cell.lights.push_back(l);
}

// An entity's mirror (world::Mirror) where the entity is drawn: its rectangle scaled and turned
// with it.
bool mirror_shape(world::Shape shape) {
    return shape == world::Shape::cube || shape == world::Shape::plane || shape == world::Shape::mesh;
}

void emit_mirror(const world::Mirror& mirror, const world::Transform& t, SceneFrame::Cell& cell) {
    if (!mirror.on) return;
    const Vec3 s = t.scale;
    const Vec3 offset = rotate(t.rotation, {mirror.offset.x * s.x, mirror.offset.y * s.y, mirror.offset.z * s.z});
    render::Reflector r;
    r.center = t.position + DVec3{offset.x, offset.y, offset.z};
    r.across = rotate(t.rotation, {0.5f * mirror.width * s.x, 0.0f, 0.0f});
    // (Facing up: its height towards -z, so that across x up points up.)
    r.up = mirror.facing == world::MirrorFacing::up ? rotate(t.rotation, {0.0f, 0.0f, -0.5f * mirror.height * s.z})
                                                    : rotate(t.rotation, {0.0f, 0.5f * mirror.height * s.y, 0.0f});
    cell.reflectors.push_back(r);
}

// A large flat pane of glass mirrors by itself (world::Mirror::glass): glass that is a plate (thin one
// way, wide the other two) carries a reflector a face (render::Reflector::glass). A cube of glass, a
// file drawn whole with a glass look, and each part of a file whose look is glass (a wall piece's
// window), by its box in the file: so only panes that lie along the file's axes, and a part whose
// panes share one plane. Frosted glass (it shows no image) carries none.
constexpr float k_glass_pane_thick = 0.1f;  // metres at the most
constexpr float k_glass_pane_side = 0.5f;   // each other side at the least
constexpr float k_glass_pane_rough = 0.15f; // under this
bool glass_look(const world::Material& m) { return m.glass && m.roughness < k_glass_pane_rough; }
// The box `lo` to `hi` (the thing's own space) as it is sized: its thin axis, when it is such a plate.
bool glass_plate(const Vec3& lo, const Vec3& hi, const Vec3& scale, u32& thin) {
    const float s[3] = {(hi.x - lo.x) * std::abs(scale.x), (hi.y - lo.y) * std::abs(scale.y), (hi.z - lo.z) * std::abs(scale.z)};
    if (!(s[0] >= 0.0f) || !(s[1] >= 0.0f) || !(s[2] >= 0.0f)) return false; // (no box, or bad numbers)
    thin = s[0] < s[1] ? (s[0] < s[2] ? 0u : 2u) : (s[1] < s[2] ? 1u : 2u);
    const float least = std::min(s[(thin + 1) % 3], s[(thin + 2) % 3]);
    return s[thin] < k_glass_pane_thick && s[thin] * 8.0f < least && least >= k_glass_pane_side && std::isfinite(s[0] + s[1] + s[2]);
}
void emit_glass_plate(const Vec3& lo, const Vec3& hi, const world::Transform& t, SceneFrame::Cell& cell) {
    u32 thin = 0;
    if (!glass_plate(lo, hi, t.scale, thin)) return;
    const float scale[3] = {t.scale.x, t.scale.y, t.scale.z};
    const float low[3] = {lo.x, lo.y, lo.z}, high[3] = {hi.x, hi.y, hi.z};
    const auto along = [&](u32 i, float length) {
        Vec3 v{};
        (i == 0 ? v.x : i == 1 ? v.y : v.z) = length;
        return rotate(t.rotation, v);
    };
    // (across x up = out of the face: x y z in turn; sizes taken positive, so a mirrored thing's faces swap.)
    const u32 a = (thin + 1) % 3;
    const u32 b = (thin + 2) % 3;
    const Vec3 middle = rotate(t.rotation, Vec3{0.5f * (lo.x + hi.x) * t.scale.x, 0.5f * (lo.y + hi.y) * t.scale.y, 0.5f * (lo.z + hi.z) * t.scale.z});
    const Vec3 out = along(thin, 0.5f * (high[thin] - low[thin]) * std::abs(scale[thin]));
    for (const float side : {1.0f, -1.0f}) {
        render::Reflector r;
        r.center = t.position + DVec3{middle.x + out.x * side, middle.y + out.y * side, middle.z + out.z * side};
        r.across = along(a, 0.5f * (high[a] - low[a]) * std::abs(scale[a]) * side);
        r.up = along(b, 0.5f * (high[b] - low[b]) * std::abs(scale[b]));
        r.glass = true;
        cell.reflectors.push_back(r);
    }
}
// Those of one drawn thing (an entity, or a kit's piece) of look `m`, where it is drawn; `looks`: an
// entity's own looks for its file's parts.
void emit_glass(world::Shape shape, const std::string& mesh_path, const world::Material& m, const std::vector<world::PartLook>* looks,
                const world::Transform& t, const MeshLibrary& meshes, SceneFrame::Cell& cell) {
    if (shape == world::Shape::cube) {
        if (glass_look(m)) emit_glass_plate({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, t, cell);
        return;
    }
    if (shape != world::Shape::mesh) return;
    const MeshLibrary::Mesh* file = meshes.find_normalized(mesh_path);
    if (file == nullptr || file->skinned != nullptr) return; // (a character's glasses move with its pose)
    if (file->parts.empty()) {
        if (glass_look(m)) emit_glass_plate(file->box_min, file->box_max, t, cell);
        return;
    }
    for (usize p = 0; p < file->parts.size(); ++p) {
        const MeshLibrary::Part& part = file->parts[p];
        // (Its look as emit gives it: the first part the thing's own, a named part the entity's, else the file's.)
        const world::Material* used = p == 0 ? &m : part.hidden || !part.material ? nullptr : &*part.material;
        if (p > 0 && looks != nullptr) {
            for (const world::PartLook& named : *looks) {
                if (named.name == part.name) used = &named.material;
            }
        }
        if (used != nullptr && glass_look(*used)) emit_glass_plate(part.box_min, part.box_max, t, cell);
    }
}
// Whether a drawn thing has a glass look at all, whatever its size (a kit's piece: what a placement's
// scale makes of it is asked where it is placed).
bool glass_any(world::Shape shape, const std::string& mesh_path, const world::Material& m, const MeshLibrary& meshes) {
    if (shape == world::Shape::cube) return glass_look(m);
    if (shape != world::Shape::mesh) return false;
    const MeshLibrary::Mesh* file = meshes.find_normalized(mesh_path);
    if (file == nullptr || file->skinned != nullptr) return false;
    if (glass_look(m)) return true;
    for (usize p = 1; p < file->parts.size(); ++p) {
        const MeshLibrary::Part& part = file->parts[p];
        if (!part.hidden && part.material && glass_look(*part.material)) return true;
    }
    return false;
}
// Whether an entity's glass mirrors by itself (not one that carries a mirror, or was told not to).
bool glass_mirrors(const world::Entity& e) { return e.mirror.glass && !e.mirror.on; }

// One drawable thing (an entity, or a piece of a placed kit).
// What tells a copy apart for its tone (render::Instance::seed, world::Grime::copy_tone): from what it
// is (an entity's id, and a piece's number in its kit; a scattered item's standing place), never
// from where it is now, so one moving, falling or streaming in again keeps its tone.
u32 copy_seed(u64 a, u64 b = 0) {
    u64 x = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 32;
    return static_cast<u32>(x);
}
// (Across only, x and z: a scattered item's height follows the ground, which stomps and the terrain
// brush change under it.)
u32 copy_seed(const DVec3& standing) {
    // (Centimetres: a place given twice, saved and loaded, is the same number.)
    const auto cm = [](double v) { return static_cast<u64>(static_cast<i64>(std::llround(std::clamp(v, -9.0e15, 9.0e15) * 100.0))); };
    return copy_seed(cm(standing.x), cm(standing.z));
}

void emit(world::Shape shape, const std::string& mesh_path, const world::Transform& t, const world::Material& m,
          const world::DecalSettings& d, const render::Renderer& renderer, const MeshLibrary& meshes,
          SceneFrame& out, SceneFrame::Cell& cell, render::MeshId own = render::k_no_mesh, bool moves = false,
          const std::vector<render::MeshId>* own_parts = nullptr,
          const std::vector<world::PartLook>* looks = nullptr, world::EntityId entity = 0, u32 seed = 0,
          render::Blotches blotches = render::Blotches::world) {
    if (shape == world::Shape::decal) {
        render::Decal decal;
        decal.position = t.position;
        decal.rotation = t.rotation;
        decal.size = t.scale;
        decal.base_color = m.base_color;
        decal.roughness = m.roughness;
        decal.metallic = m.metallic;
        decal.emissive = m.emissive;
        if (!(m.emissive == Vec3{}) && (out.carries_night_lamp || m.glow_at_night || m.glow_motion != world::GlowMotion::steady)) {
            // Its glow changes by itself: as a material's would, whose row it follows (lit_at_night).
            world::Material glow;
            glow.emissive = m.emissive;
            glow.glow_motion = m.glow_motion;
            glow.glow_dip = m.glow_dip;
            glow.glow_speed = m.glow_speed;
            glow.glow_at_night = m.glow_at_night;
            decal.glow_from = material_index(glow, out) + 1;
            --out.users[decal.glow_from - 1]; // (counted per instance)
        }
        decal.opacity = d.opacity;
        decal.softness = d.softness;
        decal.shape = decal_shape(d.shape);
        decal.seed = d.seed;
        decal.depth = d.depth;
        decal.reach = d.reach;
        if (d.shape == world::DecalShape::image) {
            // Its pictures, as the library's refs here (a cell's decals are kept from frame to
            // frame, the textures' ids are not): scene_frame makes them ids as it gathers them.
            const TextureLibrary::MaterialRefs refs = texture_refs(m, true, out);
            decal.color_map = refs[0];
            decal.normal_map = refs[1];
            decal.roughness_map = refs[2];
            decal.height_map = out.textures != nullptr ? out.textures->request_height(d.height_map) : TextureLibrary::k_no_ref;
            decal.height_surface = d.height_surface;
        }
        cell.decals.push_back(decal);
        return;
    }
    render::MeshId mesh = render::k_no_mesh;
    render::Instance i;
    const MeshLibrary::Mesh* file = shape == world::Shape::mesh ? meshes.find_normalized(mesh_path) : nullptr;
    if (world::hangs(shape)) {
        if (own == render::k_no_mesh) {
            return; // its sheet's or line's mesh not made or loaded yet
        }
        mesh = own; // sized by its own settings: the entity's scale is unused (stays 1)
    } else if (shape == world::Shape::mesh && own != render::k_no_mesh) {
        mesh = own; // an animated copy
    } else if (shape == world::Shape::mesh) {
        if (file == nullptr || file->id == render::k_no_mesh) {
            return;
        }
        mesh = file->id;
    } else if (shape == world::Shape::kit) {
        return; // kits do not nest
    } else {
        mesh = renderer.builtin(builtin(shape));
    }
    if (!world::hangs(shape)) i.scale = t.scale;
    const bool skin_sized = shape == world::Shape::mesh; // (its skin's spread follows its size)
    i.position = t.position;
    i.rotation = t.rotation;
    i.moves = moves;
    i.seed = seed;
    // (What bends out of shape, cloth, ropes and anything with bones, takes none: by what it is, so
    // posed or not they never come and go.)
    const bool bends = world::hangs(shape) || (file != nullptr && file->skinned != nullptr);
    i.blotches = bends ? render::Blotches::none : blotches;
    const OfMesh of_mesh(out, file);
    if (file != nullptr && !file->parts.empty()) {
        // In parts, each with its look: the first the entity's own, the rest the file's. Animated, each
        // part's posed copy (all of them there, or the file's rest pose).
        const usize parts = file->parts.size();
        const bool posed = own != render::k_no_mesh && own_parts != nullptr && own_parts->size() + 1 == parts;
        static const world::Material plain;
        // An animated face: the part its wrinkles are on takes the entity's slot for them.
        const FaceWrinkles* wrinkles = posed && entity != 0 && file->skinned != nullptr ? file->skinned->wrinkles.get() : nullptr;
        for (usize p = 0; p < parts; ++p) {
            const MeshLibrary::Part& part = file->parts[p];
            i.mesh = !posed ? part.id : p == 0 ? own : (*own_parts)[p - 1];
            if (i.mesh == render::k_no_mesh) continue;
            // (Its slot taken only for a look that will name it: skin, on a mesh with uvs.)
            const auto face_of = [&](const world::Material& used) {
                return wrinkles != nullptr && part.name == wrinkles->part && file->has_uvs && used.skin.has_value()
                           ? face_slot(out, entity, file->skinned->wrinkles, *used.skin, used.maps)
                           : k_no_face;
            };
            // An animated character's skin can glow (a growth pulse): its skin looks are its own.
            const auto glow_of = [&](const world::Material& used) {
                return posed && entity != 0 && file->has_uvs && used.skin.has_value() && !used.eye ? glow_slot(out, entity)
                                                                                                 : k_no_face;
            };
            // The others keep what files do not say (how it sways, its sides and cut-out) from
            // the entity, so the whole thing moves as one.
            // A part the entity names (`looks`) takes that look whole, but for how it bends.
            const world::Material* own_look = nullptr;
            if (p > 0 && looks != nullptr) {
                for (const world::PartLook& named : *looks) {
                    if (named.name == part.name) own_look = &named.material;
                }
            }
            // (Broken glass's cut faces: glass_cut_edge.)
            world::Material cut_edge;
            const auto edge_of = [&](const world::Material& used) -> const world::Material& {
                if (!glass_cut_edge(used, part.name, cut_edge)) return used;
                return cut_edge;
            };
            if (p == 0) {
                const world::Material& whole = edge_of(m);
                i.material = material_index(whole, out, file->has_uvs, false, nullptr, nullptr, face_of(m), skin_sized, glow_of(m));
            } else if (own_look != nullptr) {
                i.material = material_index(*own_look, out, file->has_uvs, false, &m, nullptr, face_of(*own_look), skin_sized,
                                            glow_of(*own_look));
            } else if (part.hidden) {
                continue; // a clear shell: nothing is blended
            } else {
                // (The entity's surface, but for what the file cuts out: Part::surface_on.)
                world::Material surface;
                const bool entitys = part.surface_on(m, surface);
                const world::Material& used = edge_of(part.material ? *part.material : plain);
                i.material = material_index(used, out, file->has_uvs, false, &m, entitys ? &surface : nullptr, face_of(used),
                                            skin_sized, glow_of(used));
            }
            cell.instances.push_back(i);
        }
        return;
    }
    i.mesh = mesh;
    i.material = material_index(m, out, has_uvs(shape, file), false, nullptr, nullptr, k_no_face, skin_sized);
    cell.instances.push_back(i);
}

// A scattered file's parts past its first (MeshLibrary::Mesh::scattered_parts), each with the look
// an entity's would have: the file's, what files do not say from the scattered thing's `m`.
struct ScatteredPart {
    render::MeshId mesh = render::k_no_mesh;
    u32 material = 0;
    float area = 0.0f; // MeshLibrary::Part::area
};
void scattered_rest(const MeshLibrary::Mesh& file, const world::Material& m, SceneFrame& out, std::vector<ScatteredPart>& rest) {
    static const world::Material plain;
    for (usize p = 1; file.scattered_parts > 0 && p < file.parts.size(); ++p) {
        const MeshLibrary::Part& part = file.parts[p];
        if (part.hidden || part.id == render::k_no_mesh) continue;
        world::Material surface;
        const bool items = part.surface_on(m, surface);
        rest.push_back({part.id, material_index(part.material ? *part.material : plain, out, file.has_uvs, false, &m,
                                                items ? &surface : nullptr), part.area});
    }
}
// The mesh a scattered copy's own look goes on: the file's first part, or all of it (`in_parts` false:
// no room for its parts).
render::MeshId scattered_first(const MeshLibrary::Mesh& file, bool in_parts) {
    return in_parts && file.scattered_parts > 0 && file.parts.front().id != render::k_no_mesh ? file.parts.front().id : file.id;
}

// A cell's scatter placements: each item's mesh and material looked up
// once a cell (a forest cell is thousands of the same few things).
// Fallen trees (`fallen`, in point order) are drawn where they lie, after
// all the rest (so moving ones are made again in place: rebuild_fallen),
// and after them the trees with an axe's notch in them (`chopped`: so a
// deeper notch is made in place too); `fallen_only` draws those two alone.
//
// A tree whose wood is a choppable assembly (MeshLibrary::Mesh::chop) is
// drawn notched as its trunk without the notch's band, and the band at the
// notch's stage turned to where the blows came from; chopped down as its
// stump where it stood and the rest where it lies, each with its cut face (snapped by a blow
// instead: with its splintered end).
// Its other pieces (leaves) are drawn whole with what stands or lies, not
// with the stump. A tree with no such wood is drawn whole.
// A chopped-down tree's top cut into logs (sim::FallenLog) is drawn as its logs, each the
// wood's log mesh scaled to its size with its cut ends, after the fallen trees. One whose trunk
// broke again where it lies is drawn as its crown (its leaves with it) and, with the logs, its lower
// trunk, their ends splintered.
constexpr u32 k_notched_point = 0x80000000u; // in SceneFrame::Cell::fallen_points
constexpr u32 k_log_point = 0x40000000u;     // a log of the tree at the point
constexpr u32 k_logged_point = 0x20000000u;  // fallen, its top cut into logs (not drawn)
constexpr u32 k_butt_point = 0x10000000u;    // the lower trunk of a tree broken where it lies

// The points a cell draws after the rest: the fallen, their logs, then the notched.
void tail_points(const sim::FallenCell* lying, const std::vector<sim::ChoppedTree>* chopped, std::vector<u32>& out) {
    out.clear();
    if (lying != nullptr) {
        for (const sim::FallenTree& f : lying->trees) out.push_back(f.logged ? f.point | k_logged_point : f.point);
        for (const sim::FallenLog& l : lying->logs) out.push_back(l.point | (l.butt ? k_butt_point : k_log_point));
    }
    if (chopped != nullptr) {
        for (const sim::ChoppedTree& c : *chopped) {
            if (!c.felled) out.push_back(c.point | k_notched_point);
        }
    }
}

void emit_scatter(const world::Scene& scene, const ScatterPlacer::Cell& placed, const render::Renderer& renderer,
                  const MeshLibrary& meshes, SceneFrame& out, SceneFrame::Cell& cell, const sim::FallenCell* lying,
                  const std::vector<sim::ChoppedTree>* chopped, bool fallen_only = false) {
    using Chop = MeshLibrary::Mesh::Chop;
    const std::vector<sim::FallenTree>* fallen = lying != nullptr ? &lying->trees : nullptr;
    struct Piece {
        const world::KitPiece* piece = nullptr;
        render::MeshId mesh = render::k_no_mesh; // k_no_mesh: a decal (emitted as one), or nothing
        u32 material = 0;
        const Chop* chop = nullptr; // its wood can be chopped
        u32 cut_material = 0;       // the cut wood's
        std::vector<ScatteredPart> rest; // the file's other parts
    };
    struct Look {
        bool known = false;
        render::MeshId mesh = render::k_no_mesh; // k_no_mesh: draws nothing (or a kit)
        u32 material = 0;
        const Chop* chop = nullptr;
        u32 cut_material = 0;
        std::vector<ScatteredPart> rest;
        bool choppable = false; // it, or a piece of its kit
        const world::Kit* kit = nullptr;
        std::vector<Piece> pieces; // a kit's, looked up once
    };
    // (Set while a falling tree's or a rolling log's pieces are put: render::Instance::moves,
    // so each frame of the fall costs the voxel world nothing; at rest it goes in, once.)
    bool put_moving = false;
    render::Blotches put_blotches = render::Blotches::world; // (felled: `own`, they ride with it)
    // (Set where a fallen or notched tree stood: its instances are kept as holes, which draw
    // nothing, so the cell's other instances stay where they were in the list. The shadows and
    // the voxel world compare a cell made again one instance with the one before it: a list
    // shifted by a tree gone was all of it other, and a blow redid the whole cell in both.)
    bool put_hole = false;
    u32 put_seed = 0; // (the item's: render::Instance::seed, from where it stood; draw sets it)
    const auto put = [&](const world::Transform& t, render::MeshId mesh, u32 material) {
        render::Instance i;
        i.position = t.position;
        i.rotation = t.rotation;
        i.scale = t.scale;
        i.mesh = put_hole ? render::k_no_mesh : mesh;
        i.material = material;
        i.moves = put_moving;
        i.seed = put_seed;
        i.blotches = put_blotches;
        ++out.users[material];
        cell.instances.push_back(i);
    };
    // How a tree is drawn: whole; notched (`stage` of the sim's, opening toward `yaw`); only
    // what is above its cut (it fell); only its stump.
    enum class Cut : u8 { none, notched, top, stump, log, gone, crown, butt }; // (gone: a top cut into logs)
    struct Drawn {
        Cut cut = Cut::none;
        u32 stage = 0;
        float yaw = 0.0f;
        bool snapped = false; // (top, stump: its end splintered, not cut flat)
        bool whole = false;   // (crown, butt: of a tree that fell whole, from its foot, not from a cut)
    };
    const auto id_of = [](const MeshLibrary::Mesh* m) { return m != nullptr ? m->id : render::k_no_mesh; };
    const auto put_if = [&](const world::Transform& t, const MeshLibrary::Mesh* m, u32 material) {
        if (id_of(m) != render::k_no_mesh) put(t, m->id, material);
    };
    // A mesh at `t`, cut as `how` where it can be (`chop`).
    const auto put_cut_as = [&](const auto& put_cut, const world::Transform& t, render::MeshId mesh, u32 material, const Chop* chop,
                             u32 cut_material, const Drawn& how) -> void {
        if (chop == nullptr || how.cut == Cut::none) {
            if (how.cut != Cut::stump && how.cut != Cut::log && how.cut != Cut::butt) put(t, mesh, material); // (leaves go with what fell)
            return;
        }
        if (how.cut == Cut::notched) {
            put_if(t, chop->open, material);
            const u32 turns = std::max<u32>(chop->turns, 1);
            const usize stages = chop->bark.size() / turns;
            usize stage = std::min<usize>(std::max<u32>(how.stage, 1u), stages) - 1;
            if (stages > 0 && turns > 1) {
                // A trunk not round: the band made for the nearest way a notch opens, as it is.
                const float steps = how.yaw / (2.0f * 3.14159265358979f) * static_cast<float>(turns);
                const long nearest = std::lround(std::isfinite(steps) ? steps : 0.0f);
                stage += static_cast<usize>(((nearest % static_cast<long>(turns)) + static_cast<long>(turns)) % static_cast<long>(turns)) * stages;
                if (stage < chop->bark.size() && stage < chop->wood.size()) {
                    put_if(t, chop->bark[stage], material);
                    put_if(t, chop->wood[stage], cut_material);
                }
            } else if (stage < chop->bark.size() && stage < chop->wood.size()) {
                // The band turned about the trunk's middle at the cut (not the mesh's axis: a trunk leans).
                world::Transform turn;
                turn.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, how.yaw);
                const Vec3 moved = rotate(turn.rotation, chop->center);
                turn.position = {static_cast<double>(chop->center.x - moved.x), 0.0, static_cast<double>(chop->center.z - moved.z)};
                const world::Transform ring = place(t, turn);
                put_if(ring, chop->bark[stage], material);
                put_if(ring, chop->wood[stage], cut_material);
            }
        } else if (how.cut == Cut::top) {
            put_if(t, chop->top, material);
            put_if(t, how.snapped && chop->top_splinters != nullptr ? chop->top_splinters : chop->top_face, cut_material);
        } else if (how.cut == Cut::crown) {
            if (chop->crown == nullptr) { // (this wood does not break, or no more: all that fell of it)
                put_cut(put_cut, t, mesh, material, chop, cut_material, Drawn{how.whole ? Cut::none : Cut::top, 0, 0.0f, how.snapped});
                return;
            }
            put_if(t, chop->crown, material);
            put_if(t, chop->crown_splinters, cut_material);
        } else if (how.cut == Cut::butt) {
            if (chop->crown == nullptr) return;
            put_if(t, chop->butt, material);
            put_if(t, chop->butt_splinters, cut_material);
            if (how.whole) {
                put_if(t, chop->stump, material);
            } else {
                put_if(t, how.snapped && chop->top_splinters != nullptr ? chop->top_splinters : chop->top_face, cut_material);
            }
        } else if (how.cut == Cut::log) {
            put_if(t, chop->log, material);
            put_if(t, chop->log_face, cut_material);
        } else {
            put_if(t, chop->stump, material);
            put_if(t, how.snapped && chop->stump_splinters != nullptr ? chop->stump_splinters : chop->stump_face, cut_material);
        }
    };
    const auto put_cut = [&](const world::Transform& t, render::MeshId mesh, u32 material, const Chop* chop,
                             u32 cut_material, const Drawn& how) {
        put_cut_as(put_cut_as, t, mesh, material, chop, cut_material, how);
    };
    const ScatterPlacer::Layers& layers = *placed.layers;
    std::vector<usize> first(layers.size() + 1, 0);
    for (usize k = 0; k < layers.size(); ++k) first[k + 1] = first[k] + layers[k].items.size();
    std::vector<Look> looks(first.back());
    // At most what the placer counted (a kit grown since draws its old
    // points' share until the cell is placed again).
    // (A tree cut is drawn again where it lies, its holes kept, with a few more: its band or its
    // stump, and the cut wood.)
    const u32 heaviest = placed.weights.empty() ? 1u : *std::max_element(placed.weights.begin(), placed.weights.end());
    const usize cut_trees = (fallen != nullptr ? fallen->size() : 0) + (chopped != nullptr ? chopped->size() : 0);
    const usize most = cell.instances.size() + cell.decals.size() + placed.instances + (8 + usize{2} * heaviest) * cut_trees +
                       (2 + usize{2} * heaviest) * (lying != nullptr ? lying->logs.size() : 0);
    // Every point but the fallen and the notched, then those.
    const auto draw = [&](const world::ScatterPoint& p, const world::Transform& at, const Drawn& how) {
        put_seed = copy_seed(p.transform.position); // (where it stood, across: a fallen tree, the ground dented under it, keep its tone)
        const world::ScatterItem& item = layers[p.layer].items[p.item];
        Look& look = looks[first[p.layer] + p.item];
        if (!look.known) {
            look.known = true;
            // What a point of it may draw: as the placer counted. (A file in parts that came since is
            // drawn whole until the cell is placed again: more instances than counted would leave the
            // cell's last things out.)
            const usize at_item = first[p.layer] + p.item;
            const u32 room = at_item < placed.weights.size() ? placed.weights[at_item] : 1u;
            if (item.shape == world::Shape::kit) {
                look.kit = scene.find_kit(item.kit);
                if (look.kit != nullptr) {
                    u64 draws = 0;
                    for (const world::KitPiece& piece : look.kit->pieces) {
                        const MeshLibrary::Mesh* file = piece.shape == world::Shape::mesh ? meshes.find_normalized(piece.mesh) : nullptr;
                        draws += file != nullptr ? std::max(file->scattered_parts, 1u) : 1u;
                    }
                    const bool in_parts = draws <= room;
                    for (const world::KitPiece& piece : look.kit->pieces) {
                        Piece& lp = look.pieces.emplace_back();
                        lp.piece = &piece;
                        const MeshLibrary::Mesh* found = nullptr;
                        if (piece.shape == world::Shape::mesh) {
                            found = meshes.find_normalized(piece.mesh);
                            if (found != nullptr) lp.mesh = scattered_first(*found, in_parts);
                        } else if (piece.shape != world::Shape::decal) {
                            lp.mesh = renderer.builtin(builtin(piece.shape));
                        }
                        if (found != nullptr && found->chop != nullptr && found->chop->stump_face != nullptr &&
                            found->chop->stump_face->material) {
                            lp.chop = found->chop.get();
                            lp.cut_material = material_index(*found->chop->stump_face->material, out, true);
                            --out.users[lp.cut_material]; // counted per instance below
                            look.choppable = true;
                        }
                        const OfMesh of_mesh(out, found);
                        if (lp.mesh != render::k_no_mesh) {
                            // A piece whose file has too many parts to scatter is drawn whole: its
                            // first part's maps (the look pieces take from the file) belong on the
                            // whole only where the file's whole look keeps them.
                            bool maps = has_uvs(piece.shape, found);
                            if (found != nullptr && !found->parts.empty() && found->scattered_parts == 0 && found->parts.front().material &&
                                piece.material.maps == found->parts.front().material->maps) {
                                maps = maps && found->whole_material && !found->whole_material->maps.empty();
                            }
                            if (found != nullptr && found->scattered_parts > 0 && !in_parts) maps = maps && found->whole_maps;
                            lp.material = material_index(piece.material, out, maps);
                            --out.users[lp.material]; // counted per instance below
                            if (found != nullptr && in_parts) scattered_rest(*found, piece.material, out, lp.rest);
                            for (const ScatteredPart& r : lp.rest) --out.users[r.material];
                        }
                    }
                }
            }
            const MeshLibrary::Mesh* found = item.shape == world::Shape::mesh ? meshes.find_normalized(item.mesh) : nullptr;
            const bool in_parts = found != nullptr && found->scattered_parts <= room;
            const OfMesh of_mesh(out, found);
            if (item.shape == world::Shape::mesh) {
                if (found != nullptr) look.mesh = scattered_first(*found, in_parts);
            } else if (item.shape != world::Shape::decal && item.shape != world::Shape::kit) {
                look.mesh = renderer.builtin(builtin(item.shape));
            }
            if (look.mesh != render::k_no_mesh) {
                look.material = material_index(item.material, out, has_uvs(item.shape, found) &&
                                                                       (in_parts || found == nullptr || found->whole_maps));
                --out.users[look.material]; // counted per instance below
                if (in_parts) scattered_rest(*found, item.material, out, look.rest);
                for (const ScatteredPart& r : look.rest) --out.users[r.material];
            }
            if (found != nullptr && found->chop != nullptr && found->chop->stump_face != nullptr &&
                found->chop->stump_face->material) {
                look.chop = found->chop.get();
                look.cut_material = material_index(*found->chop->stump_face->material, out, true);
                --out.users[look.cut_material]; // counted per instance below
                look.choppable = true;
            }
        }
        // (Nothing of it can be cut: whole where it stands or lies, and no stump.)
        const Drawn as = look.choppable ? how : Drawn{};
        if (!look.choppable && (how.cut == Cut::stump || how.cut == Cut::log || how.cut == Cut::butt)) return;
        if (look.choppable && how.cut == Cut::gone) return;
        if (look.kit != nullptr) {
            for (const Piece& lp : look.pieces) {
                // (A log lies where it is: not where the piece sat in its kit.)
                const world::Transform t = as.cut == Cut::log ? at : place(at, lp.piece->transform);
                if (lp.mesh != render::k_no_mesh) {
                    put_cut(t, lp.mesh, lp.material, lp.chop, lp.cut_material, as);
                    for (const ScatteredPart& r : lp.rest) put_cut(t, r.mesh, r.material, nullptr, 0, as);
                } else if (lp.piece->shape == world::Shape::decal && as.cut != Cut::stump && as.cut != Cut::log && as.cut != Cut::butt && !put_hole) {
                    emit(lp.piece->shape, lp.piece->mesh, t, lp.piece->material, lp.piece->decal, renderer, meshes,
                         out, cell);
                }
            }
            return;
        }
        if (look.mesh != render::k_no_mesh) {
            put_cut(at, look.mesh, look.material, look.chop, look.cut_material, as);
            for (const ScatteredPart& r : look.rest) put_cut(at, r.mesh, r.material, nullptr, 0, as);
        }
    };
    usize next_fallen = 0, next_chopped = 0;
    for (u32 index = 0; index < placed.points.size() && !fallen_only; ++index) {
        if (cell.instances.size() + cell.decals.size() >= most) break;
        while (fallen != nullptr && next_fallen < fallen->size() && (*fallen)[next_fallen].point < index) ++next_fallen;
        bool hole = fallen != nullptr && next_fallen < fallen->size() && (*fallen)[next_fallen].point == index;
        while (chopped != nullptr && next_chopped < chopped->size() && (*chopped)[next_chopped].point < index) ++next_chopped;
        hole = hole || (chopped != nullptr && next_chopped < chopped->size() && (*chopped)[next_chopped].point == index &&
                        !(*chopped)[next_chopped].felled);
        put_hole = hole; // (drawn after the rest, below, as it lies or notched)
        draw(placed.points[index], placed.points[index].transform, {});
        put_hole = false;
    }
    cell.fallen_first = static_cast<u32>(cell.instances.size());
    cell.fallen_decals = static_cast<u32>(cell.decals.size());
    if (fallen != nullptr) {
        for (const sim::FallenTree& f : *fallen) {
            if (cell.instances.size() + cell.decals.size() >= most) break;
            if (f.point >= placed.points.size()) continue;
            const world::ScatterPoint& p = placed.points[f.point];
            put_moving = f.moving;
            put_blotches = render::Blotches::own;
            if (f.cut > 0.0f) {
                draw(p, f.at, {f.logged ? Cut::gone : f.broken > 0.0f ? Cut::crown : Cut::top, 0, 0.0f, f.snapped});
                put_moving = false;
                put_blotches = render::Blotches::world;
                draw(p, p.transform, {Cut::stump, 0, 0.0f, f.snapped});
            } else {
                draw(p, f.at, {f.broken > 0.0f ? Cut::crown : Cut::none, 0, 0.0f, false, true});
            }
            put_moving = false;
            put_blotches = render::Blotches::world;
        }
        for (const sim::FallenLog& l : lying->logs) {
            if (cell.instances.size() + cell.decals.size() >= most) break;
            put_moving = l.moving;
            put_blotches = render::Blotches::own;
            if (l.point < placed.points.size()) {
                draw(placed.points[l.point], l.at, {l.butt ? Cut::butt : Cut::log, 0, 0.0f, l.snapped, !(l.cut > 0.0f)});
            }
            put_moving = false;
            put_blotches = render::Blotches::world;
        }
    }
    if (chopped != nullptr) {
        for (const sim::ChoppedTree& c : *chopped) {
            if (cell.instances.size() + cell.decals.size() >= most) break;
            if (c.felled || c.point >= placed.points.size()) continue;
            draw(placed.points[c.point], placed.points[c.point].transform, {Cut::notched, c.stage, c.yaw});
        }
    }
}

// The cell's terrain tile, if its mesh is built (and the far ground draws
// it), and the far ground's chunks drawn from the cell.
void emit_ground(const world::Scene& scene, const TerrainMeshes* terrain, const FarGround* far,
                 world::CellCoord coord, SceneFrame& out, SceneFrame::Cell& cell) {
    cell.ground = false;
    if (terrain == nullptr) return;
    world::Material m;
    m.base_color = scene.terrain.material.base_color;
    m.roughness = scene.terrain.material.roughness;
    m.grime.copy_tone = 0.0f; // (none on the ground, layered or not)
    m.grime.noise = 0.0f;
    m.grime.ground = 0.0f;
    m.grime.seam = 0.0f;
    m.grime.streaks = 0.0f;
    m.grime.algae = 0.0f;
    const auto put = [&](render::MeshId mesh, double x, double z) {
        render::Instance i;
        i.position = {x, 0.0, z};
        i.mesh = mesh;
        i.material = material_index(m, out, false, ground_layered(scene), nullptr, nullptr, k_no_face, false, k_no_face, nullptr, true);
        i.always_mesh = true;
        i.ground = true;
        cell.instances.push_back(i);
        cell.ground = true;
    };
    const render::MeshId mesh = terrain->mesh(coord);
    if (mesh != render::k_no_mesh && scene.terrain.find(coord) != nullptr && (far == nullptr || far->draws_tile(coord))) {
        put(mesh, coord.x * world::k_cell_size, coord.z * world::k_cell_size);
    }
    if (out.roads != nullptr && cell.ground) {
        // Roads on the tile, drawn where its ground is (as part of it: rebuilt with it).
        std::vector<RoadMeshes::Piece> roads;
        out.roads->pieces(coord, roads);
        for (const RoadMeshes::Piece& p : roads) {
            if (p.mesh == render::k_no_mesh) continue;
            world::Material look;
            look.base_color = p.look->color;
            look.roughness = p.look->roughness;
            look.maps = p.look->maps;
            render::Instance i;
            i.position = {coord.x * world::k_cell_size, 0.0, coord.z * world::k_cell_size};
            i.mesh = p.mesh;
            i.material = material_index(look, out, true, false, nullptr, nullptr, k_no_face, false, k_no_face, p.look);
            i.always_mesh = true; // (as the ground under it; not the ground: its colour wins a voxel they share)
            i.laid = true;
            cell.instances.push_back(i);
        }
    }
    if (out.road_wear != nullptr && cell.ground) {
        // Cracks, patches, potholes, ruts and mud holes along its roads and trails.
        if (const std::vector<render::Decal>* wear = out.road_wear->on(coord)) {
            const usize first_wear = cell.decals.size();
            cell.decals.insert(cell.decals.end(), wear->begin(), wear->end());
            // Picture decals: their picture's maps asked of the library (refs here, ids when
            // the frame gathers them, as a decal entity's).
            for (usize k = first_wear; k < cell.decals.size(); ++k) {
                render::Decal& d = cell.decals[k];
                if (d.shape != render::DecalShape::image) continue;
                const world::WearPicture* w = out.road_wear->picture(d.color_map);
                d.color_map = d.normal_map = d.roughness_map = d.height_map = TextureLibrary::k_no_ref;
                if (w == nullptr || out.textures == nullptr) continue;
                const TextureLibrary::MaterialRefs refs = out.textures->request(w->maps);
                d.color_map = refs[0];
                d.normal_map = refs[1];
                d.roughness_map = refs[2];
                d.height_map = out.textures->request_height(w->height_map);
            }
        }
    }
    if (out.road_scars != nullptr && cell.ground) {
        // Stomps' cracks, mud and thrown chunks on the tile's roads and trails.
        std::vector<const RoadScar*>& scars = out.scar_scratch;
        scars.clear();
        out.road_scars->on(coord, scars);
        for (const RoadScar* s : scars) {
            cell.decals.insert(cell.decals.end(), s->decals.begin(), s->decals.end());
            if (out.road_scars->chunk_mesh == render::k_no_mesh || s->chunks.empty()) continue;
            world::Material look;
            look.base_color = s->chunk_color;
            look.roughness = s->roughness;
            look.maps = s->maps; // (a slab of a textured road wears its images)
            // (And is as dull as the road it came off: its roughness image's shift, no road's section.)
            RoadLook off_road;
            off_road.tiling = 0.0f;
            off_road.dry_roughness = s->dry_roughness;
            off_road.image = s->image;
            const u32 material = material_index(look, out, true, false, nullptr, nullptr, k_no_face, false, k_no_face, &off_road);
            for (const RoadChunk& c : s->chunks) {
                render::Instance i;
                i.position = c.position;
                i.rotation = c.rotation;
                i.scale = c.size;
                i.mesh = out.road_scars->chunk_mesh;
                i.material = material;
                cell.instances.push_back(i);
                if (i.material < out.users.size()) ++out.users[i.material];
            }
            if (material < out.users.size()) --out.users[material]; // (counted once a use above)
        }
    }
    if (far == nullptr) return;
    std::vector<FarGround::Piece> pieces;
    far->pieces(coord, pieces);
    for (const FarGround::Piece& p : pieces) {
        if (p.mesh == render::k_no_mesh) continue;
        const double size = world::far_tile_size(p.level);
        put(p.mesh, p.chunk.x * size, p.chunk.z * size);
    }
}

// Whether an entity's instances are kept out of the voxel world as moving
// (render::Instance::moves): swinging, walking, a ragdoll, or its body
// moving (a floating crate drifting), or its size changing (GrowthState::changing). Its kit's loose pieces: also each moving one.
bool entity_moves(const SceneFrame& out, const world::Entity& e) {
    return (e.swing.on && sim::can_swing(e.shape)) || (out.walkers != nullptr && out.walkers->contains(e.id)) ||
           (out.ragdolls != nullptr && out.ragdolls->contains(e.id)) ||
           (out.moving != nullptr && out.moving->contains(e.id)) || (out.growing != nullptr && out.growing->contains(e.id)) ||
           (out.cutscene != nullptr && out.cutscene->contains(e.id));
}

// Where its grime's blotches lie: what can move carries them, a body or a swing whether it moves now
// or not (they do not jump as a crate wakes and settles), and what else moves (a cutscene's, one
// growing) while it does.
render::Blotches entity_blotches(const world::Entity& e, bool moves) {
    return moves || e.body == world::BodyKind::dynamic || e.swing.on ? render::Blotches::own : render::Blotches::world;
}

// Where an entity is drawn (drawn_pose.h's order): grown, where GrowthState has it (one of those
// below with its size on top, the cutscene's first); else where the cutscene playing moves it; else
// the physics' pose, else its ragdoll's, else its walker's, else its swing's, else where the scene has it.
const world::Transform& drawn_at(const SceneFrame& out, const world::Entity& e) {
    const DrawnPoseMaps maps{out.grown, out.cutscene, out.poses, out.ragdolls, out.walkers, out.swings};
    const world::Transform* p = drawn_pose(maps, e.id);
    return p != nullptr ? *p : e.transform;
}

// A piece too slight for the voxel world (a post, a rail, a sign's plate): there it fills whole
// voxels, and what lies on the ground by the metre (snow, rain's wet) stopped in black squares
// under every wire and lamp arm. It is drawn as a mesh at any distance instead.
bool slight(const world::KitPiece& piece) {
    if (piece.shape != world::Shape::cube && piece.shape != world::Shape::sphere) return false;
    const Vec3 s = piece.transform.scale;
    const float thin = std::min({s.x, s.y, s.z}), middle = std::max(std::min(s.x, s.y), std::min(std::max(s.x, s.y), s.z));
    return thin < 0.08f || middle < 0.5f;
}

// A kit's pieces as emit makes them, each at its own place in the kit, for placing again and again
// (only where it stands, its size and its copy's seed differ: rebuild copies them and sets those, and
// counts their materials' users).
struct KitMade {
    struct Piece {
        u32 first_instance = 0;
        u32 instances = 0;
        u32 first_decal = 0;
        u32 decals = 0;
        bool drawn = true; // (a pre-cut file's cut pieces are not, while it is whole: world::piece_drawn)
    };
    std::vector<Piece> pieces;
    std::vector<render::Instance> instances;
    std::vector<render::Decal> decals;
    bool glass = false; // some piece of it is a pane of glass that mirrors (emit_glass): looked for per placement only then
};

// (A kit's placements that stood empty for different times are made apart: the materials differ.)
using KitsMade = std::map<std::pair<const world::Kit*, float>, KitMade>;

const KitMade& kit_made(const world::Kit& kit, std::optional<float> abandoned, KitsMade& made,
                        const render::Renderer& renderer, const MeshLibrary& meshes, SceneFrame& out) {
    const auto [it, added] = made.try_emplace(std::pair(&kit, abandoned.value_or(-1.0f)));
    KitMade& k = it->second;
    if (!added) return k;
    out.abandoned = abandoned;
    SceneFrame::Cell scratch;
    k.pieces.resize(kit.pieces.size());
    const bool whole_kit = world::has_whole(kit);
    for (usize i = 0; i < kit.pieces.size(); ++i) {
        const world::KitPiece& p = kit.pieces[i];
        KitMade::Piece& m = k.pieces[i];
        m.first_instance = static_cast<u32>(scratch.instances.size());
        m.first_decal = static_cast<u32>(scratch.decals.size());
        m.drawn = world::piece_drawn(p, whole_kit, false, false, false);
        if (!m.drawn) continue;
        out.glow_phase = static_cast<u32>((i) % 8u);
        out.carries_night_lamp = p.lamp.on && p.lamp.at_night;
        emit(p.shape, p.mesh, p.transform, p.material, p.decal, renderer, meshes, out, scratch);
        out.carries_night_lamp = false;
        out.glow_phase = 0;
        m.instances = static_cast<u32>(scratch.instances.size()) - m.first_instance;
        m.decals = static_cast<u32>(scratch.decals.size()) - m.first_decal;
        k.glass = k.glass || glass_any(p.shape, p.mesh, p.material, meshes);
    }
    out.abandoned.reset();
    // What its cut faces show is asked for now, whole as it stands, to be there when it breaks.
    if (whole_kit && kit.breakable && out.textures != nullptr) {
        std::vector<std::string_view> asked;
        for (const world::KitPiece& p : kit.pieces) {
            const MeshLibrary::Mesh* mesh = p.whole || p.shape != world::Shape::mesh ? nullptr : meshes.find_normalized(p.mesh);
            if (mesh == nullptr) continue;
            for (const MeshLibrary::Part& part : mesh->parts) {
                if (!part.material || !part.material->maps.base_color.starts_with(TextureLibrary::k_built_in_prefix)) continue;
                if (std::find(asked.begin(), asked.end(), part.material->maps.base_color) != asked.end()) continue;
                asked.push_back(part.material->maps.base_color);
                (void)out.textures->request(part.material->maps);
            }
        }
    }
    // (Made, not drawn: their materials' users are counted as they are placed.)
    for (const render::Instance& inst : scratch.instances) {
        if (inst.material < out.users.size()) --out.users[inst.material];
    }
    k.instances = std::move(scratch.instances);
    k.decals = std::move(scratch.decals);
    return k;
}

// What of a cell's instances [first, end) stands on a road (Blotches::paved: the ground's grass does not
// creep up a barrier in the middle of the tarmac). True if any changed.
bool stand_on_roads(const SceneFrame& out, SceneFrame::Cell& cell, u32 first, u32 end) {
    bool changed = false;
    for (u32 k = first; k < end && k < cell.instances.size(); ++k) {
        render::Instance& i = cell.instances[k];
        if (i.ground || i.laid || (i.blotches != render::Blotches::world && i.blotches != render::Blotches::paved)) continue;
        const render::Blotches now =
            out.roads != nullptr && out.roads->covers(i.position.x, i.position.z) ? render::Blotches::paved : render::Blotches::world;
        changed = changed || now != i.blotches;
        i.blotches = now;
    }
    return changed;
}

// A roadside prop that is a guest of the scene (road_bodies.h): whole, it is drawn with its road's others as if it
// were none, and its coming and going draws nothing again; broken, it is one of its cell's entities, and the wires
// to it go once its top is off. True if it is drawn as an entity now.
bool mind_prop(const world::Scene& scene, world::EntityId id, SceneFrame& out) {
    const world::Entity* e = scene.find_here(id);
    const std::vector<sim::PiecePose>* loose = nullptr;
    if (e != nullptr && out.piece_poses != nullptr) {
        const auto l = out.piece_poses->find(id);
        if (l != out.piece_poses->end() && !l->second.empty()) loose = &l->second;
    }
    const auto dirty = [&](world::CellCoord c) {
        if (const auto it = out.grid.find(c); it != out.grid.end()) it->second.dirty = true;
    };
    const auto was = out.props_broken.find(id);
    if (loose == nullptr) {
        if (was == out.props_broken.end()) return false;
        dirty(was->second.cell);
        for (const world::CellCoord c : was->second.wired) dirty(c);
        std::erase(out.grid[was->second.cell].ids, id);
        out.where.erase(id);
        out.props_broken.erase(was);
        return false;
    }
    // (Broken where it stood: it does not change cells.)
    SceneFrame::BrokenProp& prop = was != out.props_broken.end() ? was->second : out.props_broken[id];
    if (was == out.props_broken.end()) {
        prop.cell = world::cell_of(e->transform.position);
        SceneFrame::Cell& cell = out.grid[prop.cell];
        cell.ids.push_back(id);
        cell.dirty = true;
        out.where[id] = prop.cell;
    }
    if (const bool down = road_prop_down(scene, *e, *loose); down != prop.down) {
        prop.down = down;
        if (down && out.road_props != nullptr && out.road_props->carries_wires(e->kit)) {
            prop.wired.assign(1, prop.cell);
            out.road_props->wired_from(prop.cell, id, prop.wired);
        }
        for (const world::CellCoord c : prop.wired) dirty(c);
        if (!down) prop.wired.clear();
    }
    return true;
}

// Rebuilds a cell's instances and decals from its entities (and its
// terrain tile). False if a material lost its last user (the table should
// be compacted).
// The cell's roadside props (road_props.h): each the pieces of its kit, stood on the ground where
// its rule put it, and the wires starting in the cell (RoadWireMeshes).
void emit_road_props(const world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
                     world::CellCoord coord, SceneFrame& out, SceneFrame::Cell& cell) {
    std::vector<const RoadProp*>& props = out.prop_scratch;
    std::vector<const RoadPropWire*>& wires = out.wire_scratch;
    props.clear();
    wires.clear();
    out.road_props->on(coord, props, wires);
    const u32 level = out.road_props->level(coord);
    const float thin = level == 0 ? 0.0f : level == 1 ? 0.07f : 0.2f;
    const world::Kit* kit = nullptr;
    u32 kit_of = ~0u;
    for (const RoadProp* p : props) {
        if (p->kit != kit_of) {
            kit_of = p->kit;
            kit = scene.find_kit(out.road_props->kit_name(p->kit));
        }
        if (kit == nullptr) continue;
        // (Broken: drawn after everything else in the cell. Holes are kept where it stood, as emit_scatter
        // keeps a felled tree's: what comes after it in the list stays where it was.)
        const bool broken = out.props_broken.contains(p->id);
        const usize first = cell.instances.size(), decals = cell.decals.size(), lights = cell.lights.size();
        const std::optional<world::Transform> stood = road_prop_transform(*p, scene.terrain);
        if (!stood) continue;
        const world::Transform& at = *stood;
        // (Its lamps' shadows and its tone kept by what names it, a guest or not.)
        const world::EntityId lamp_owner = p->id;
        const bool whole_kit = world::has_whole(*kit);
        for (u32 i = 0; i < kit->pieces.size(); ++i) {
            const world::KitPiece& piece = kit->pieces[i];
            // (A pre-cut file's cut pieces are not drawn while it is whole.)
            if (!world::piece_drawn(piece, whole_kit, false, false, false)) continue;
            // (Far off, pieces well under a pixel thick at 4K are left out: a sign's digits, a pole's
            // insulators. A mesh file's own size is not known here: always drawn.)
            if (thin > 0.0f && !piece.lamp.on && (piece.shape == world::Shape::cube || piece.shape == world::Shape::sphere)) {
                const Vec3 s = piece.transform.scale;
                const float middle = std::max(std::min(s.x, s.y), std::min(std::max(s.x, s.y), s.z));
                if (middle < thin) continue;
            }
            const world::Transform t = place(at, piece.transform);
            out.glow_phase = static_cast<u32>((p->id + i + 1) % 8u);
            out.carries_night_lamp = piece.lamp.on && piece.lamp.at_night;
            emit(piece.shape, piece.mesh, t, piece.material, piece.decal, renderer, meshes, out, cell, render::k_no_mesh,
                 slight(piece), nullptr, nullptr, 0, copy_seed(p->id, i + 1));
            out.carries_night_lamp = false;
            out.glow_phase = 0;
            emit_lamp(piece.lamp, t, cell, lamp_shadow_id(piece.lamp, lamp_owner, i + 1), piece.shape);
        }
        if (!broken) continue;
        for (usize i = first; i < cell.instances.size(); ++i) cell.instances[i].mesh = render::k_no_mesh;
        cell.decals.resize(decals);
        cell.lights.resize(lights);
    }
    if (wires.empty() || level >= 2 || out.wire_meshes == nullptr) return;
    const u32 material = material_index(road_wire_material(), out);
    for (const RoadPropWire* w : wires) {
        const auto down = [&](world::EntityId id) {
            const auto it = out.props_broken.find(id);
            return it != out.props_broken.end() && it->second.down;
        };
        // (Come down with its prop: a rope of its own once that can be drawn, holes here. One too many or too far
        // to be a rope is gone at once.)
        bool fell = !out.props_broken.empty() && (down(w->a) || down(w->b));
        if (fell && out.ropes != nullptr) {
            const world::EntityId rope = road_wire_id(*w);
            fell = scene.find_here(rope) == nullptr || out.ropes->contains(rope);
            if (!fell) out.wires_waiting[rope] = coord;
        }
        const std::optional<std::pair<DVec3, DVec3>> ends = road_wire_ends(*w, scene.terrain);
        if (!ends) continue;
        const DVec3 d = ends->second - ends->first;
        const double span = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (!(span > 1e-3)) continue;
        render::Instance i;
        i.position = (ends->first + ends->second) * 0.5;
        // (+x along it: turned about up to its heading, then tipped to its rise.)
        i.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(-std::atan2(d.z, d.x))) *
                               quat_from_axis_angle({0.0f, 0.0f, 1.0f}, static_cast<float>(std::asin(std::clamp(d.y / span, -1.0, 1.0)))));
        const float size = static_cast<float>(span);
        i.scale = {size, size, size};
        i.mesh = fell ? render::k_no_mesh : out.wire_meshes->of(w->sag, span);
        i.material = material;
        i.moves = true; // (out of the voxel world: slight)
        cell.instances.push_back(i);
        if (material < out.users.size()) ++out.users[material];
    }
    if (material < out.users.size()) --out.users[material]; // (material_index counted one use)
}

bool rebuild(const world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
             const TerrainMeshes* terrain, const FarGround* far, const ScatterPlacer* scatter, world::CellCoord coord,
             SceneFrame& out, SceneFrame::Cell& cell) {
    std::vector<u32>& before = out.scratch;
    before.clear();
    for (const render::Instance& i : cell.instances) {
        if (i.material < out.users.size()) {
            --out.users[i.material];
            before.push_back(i.material);
        }
    }
    cell.instances.clear();
    cell.decals.clear();
    cell.lights.clear();
    cell.reflectors.clear();
    emit_ground(scene, terrain, far, coord, out, cell);
    cell.ground_count = static_cast<u32>(cell.instances.size());
    cell.ground_decals = static_cast<u32>(cell.decals.size());
    cell.ground_dirty = false;
    cell.prev_version = 0;
    cell.slots.clear();
    cell.moved.clear();
    std::sort(cell.ids.begin(), cell.ids.end());
    KitsMade made_kits;
    // (Broken roadside props, whose ids are past every other's, are drawn last of all.)
    const usize entities = static_cast<usize>(std::lower_bound(cell.ids.begin(), cell.ids.end(), world::k_guest_entity_base) - cell.ids.begin());
    const auto draw = [&](world::EntityId id) {
        const world::Entity* e = scene.find_here(id);
        if (e == nullptr || !e->visible) {
            return;
        }
        const world::Transform& at = drawn_at(out, *e);
        // Swinging, or walking.
        const bool moves = entity_moves(out, *e);
        const render::Blotches blotches = entity_blotches(*e, moves);
        // What it draws, for moving it in place later (rebuild_moved).
        const u32 first = static_cast<u32>(cell.instances.size());
        const usize decals = cell.decals.size();
        const usize lights = cell.lights.size();
        const usize reflectors = cell.reflectors.size();
        const auto slot = [&](bool glass = false) {
            cell.slots.push_back({id, first, static_cast<u32>(cell.instances.size()) - first, static_cast<u32>(decals),
                                  static_cast<u32>(cell.decals.size() - decals), static_cast<u32>(lights),
                                  static_cast<u32>(cell.lights.size() - lights), cell.reflectors.size() > reflectors, glass});
        };
        if (e->shape != world::Shape::kit) {
            render::MeshId own = render::k_no_mesh;
            if (out.skinned != nullptr && e->shape == world::Shape::mesh) {
                const auto s = out.skinned->find(id);
                if (s != out.skinned->end()) own = s->second;
            }
            const std::vector<render::MeshId>* own_parts = nullptr;
            if (own != render::k_no_mesh && out.skinned_parts != nullptr) {
                const auto s = out.skinned_parts->find(id);
                if (s != out.skinned_parts->end()) own_parts = &s->second;
            }
            if (out.cloth != nullptr && e->shape == world::Shape::cloth) {
                const auto c = out.cloth->find(id);
                if (c != out.cloth->end()) own = c->second;
            }
            if (out.ropes != nullptr && e->shape == world::Shape::rope) {
                const auto c = out.ropes->find(id);
                if (c != out.ropes->end()) own = c->second;
            }
            out.glow_phase = static_cast<u32>((id) % 8u);
            out.carries_night_lamp = e->lamp.on && e->lamp.at_night;
            emit(e->shape, e->mesh, at, e->material, e->decal, renderer, meshes, out, cell, own, moves, own_parts,
                 e->parts.empty() ? nullptr : &e->parts, id, copy_seed(id), blotches);
            out.carries_night_lamp = false;
            out.glow_phase = 0;
            emit_lamp(e->lamp, at, cell, lamp_shadow_id(e->lamp, id, 0), e->shape);
            if (mirror_shape(e->shape)) emit_mirror(e->mirror, at, cell);
            if (glass_mirrors(*e) && own == render::k_no_mesh) emit_glass(e->shape, e->mesh, e->material, e->parts.empty() ? nullptr : &e->parts, at, meshes, cell);
            slot();
            return;
        }
        emit_lamp(e->lamp, at, cell, lamp_shadow_id(e->lamp, id, 0), e->shape); // the placement's own, then its pieces'
        const bool guest = world::is_guest(id);
        const world::Kit* kit = scene.kit_of(*e);
        if (kit == nullptr) {
            slot();
            return;
        }
        // Loose pieces (breaking) where they fell; the rest where they stand.
        const std::vector<sim::PiecePose>* loose = nullptr;
        if (out.piece_poses != nullptr) {
            const auto l = out.piece_poses->find(id);
            if (l != out.piece_poses->end()) loose = &l->second;
        }
        if (loose == nullptr || loose->empty()) {
            if (kit->breakable) emit_mirror(e->mirror, at, cell); // (one made breakable: it shows its image till it breaks)
            // Whole: as made once this rebuild, placed (a tower's floors are one kit many times over).
            const KitMade& made = kit_made(*kit, e->material.grime.abandoned, made_kits, renderer, meshes, out);
            for (u32 i = 0; i < kit->pieces.size(); ++i) {
                const world::KitPiece& p = kit->pieces[i];
                const KitMade::Piece& m = made.pieces[i];
                if (!m.drawn || (m.instances == 0 && m.decals == 0 && !p.lamp.on)) continue;
                const world::Transform t = place(at, p.transform);
                if (p.material.glow_motion == world::GlowMotion::flicker) {
                    // (What flickers does so its own way at each placement: not the copy all of them share.)
                    out.glow_phase = static_cast<u32>((id + i + 1) % 8u);
                    out.carries_night_lamp = p.lamp.on && p.lamp.at_night;
                    emit(p.shape, p.mesh, t, p.material, p.decal, renderer, meshes, out, cell, render::k_no_mesh, moves, nullptr, nullptr, 0,
                         copy_seed(id, i + 1), blotches);
                    out.carries_night_lamp = false;
                    out.glow_phase = 0;
                    emit_lamp(p.lamp, t, cell, lamp_shadow_id(p.lamp, id, i + 1), p.shape);
                    continue;
                }
                for (u32 k = m.first_instance; k < m.first_instance + m.instances; ++k) {
                    render::Instance inst = made.instances[k];
                    inst.position = t.position;
                    inst.rotation = t.rotation;
                    if (!world::hangs(p.shape)) inst.scale = t.scale;
                    inst.moves = moves;
                    inst.seed = copy_seed(id, i + 1); // (each placement's own tone, as emit gives a loose kit's)
                    if (inst.blotches != render::Blotches::none) inst.blotches = blotches; // (this placement's: it may move)
                    ++out.users[inst.material];
                    cell.instances.push_back(inst);
                }
                for (u32 k = m.first_decal; k < m.first_decal + m.decals; ++k) {
                    render::Decal decal = made.decals[k];
                    decal.position = t.position;
                    decal.rotation = t.rotation;
                    decal.size = t.scale;
                    cell.decals.push_back(decal);
                }
                emit_lamp(p.lamp, t, cell, lamp_shadow_id(p.lamp, id, i + 1), p.shape);
                if (made.glass && e->mirror.glass && !(e->mirror.on && kit->breakable)) emit_glass(p.shape, p.mesh, p.material, nullptr, t, meshes, cell);
            }
            slot();
            return;
        }
        // (Broken, from here on: its glass has no reflectors while its pieces move in place each frame, with
        // no cell gathered again; the slot remembers it has glass, for when it stands mended.)
        usize next = 0;
        const bool whole_kit = world::has_whole(*kit);
        const bool broken = true;
        bool glassy = false;
        for (u32 i = 0; i < kit->pieces.size(); ++i) {
            const world::KitPiece& p = kit->pieces[i];
            while (loose != nullptr && next < loose->size() && (*loose)[next].piece < i) ++next;
            const bool fell = loose != nullptr && next < loose->size() && (*loose)[next].piece == i;
            // (A pre-cut file's pieces: the whole look until it breaks, cut pieces once their parent split.)
            if (!world::piece_drawn(p, whole_kit, broken, fell, fell && (*loose)[next].split)) continue;
            const world::Transform t = fell ? (*loose)[next].at : place(at, p.transform);
            out.glow_phase = static_cast<u32>((i) % 8u);
            out.carries_night_lamp = p.lamp.on && p.lamp.at_night;
            out.abandoned = e->material.grime.abandoned;
            emit(p.shape, p.mesh, t, p.material, p.decal, renderer, meshes, out, cell, render::k_no_mesh,
                 moves || (guest && slight(p)) || (fell && (*loose)[next].moving()), nullptr, nullptr, 0, copy_seed(id, i + 1),
                 fell ? render::Blotches::own : blotches);
            out.abandoned.reset();
            out.carries_night_lamp = false;
            out.glow_phase = 0;
            emit_lamp(p.lamp, t, cell, lamp_shadow_id(p.lamp, id, i + 1), p.shape);
            glassy = glassy || (e->mirror.glass && !(e->mirror.on && kit->breakable) && glass_any(p.shape, p.mesh, p.material, meshes));
        }
        slot(glassy);
    };
    for (usize n = 0; n < entities; ++n) draw(cell.ids[n]);
    cell.propped = false;
    if (out.road_props != nullptr && out.road_props->any(coord)) {
        const usize before_props = cell.instances.size() + cell.decals.size() + cell.lights.size();
        emit_road_props(scene, renderer, meshes, coord, out, cell);
        cell.propped = cell.instances.size() + cell.decals.size() + cell.lights.size() > before_props;
    }
    cell.scattered = false;
    cell.fallen_points.clear();
    if (scatter != nullptr) {
        if (const ScatterPlacer::Cell* placed = scatter->find(coord)) {
            cell.scattered = true;
            const sim::FallenCell* fallen = nullptr;
            if (out.fallen != nullptr) {
                const auto f = out.fallen->find(coord);
                if (f != out.fallen->end() && f->second.serial == placed->serial) fallen = &f->second;
            }
            const std::vector<sim::ChoppedTree>* chopped = nullptr;
            if (out.chopped != nullptr) {
                const auto c = out.chopped->find(coord);
                if (c != out.chopped->end() && c->second.serial == placed->serial) chopped = &c->second.trees;
            }
            emit_scatter(scene, *placed, renderer, meshes, out, cell, fallen, chopped);
            tail_points(fallen, chopped, cell.fallen_points);
        }
    }
    cell.fallen_end = static_cast<u32>(cell.instances.size());
    cell.fallen_decals_end = static_cast<u32>(cell.decals.size());
    for (usize n = entities; n < cell.ids.size(); ++n) draw(cell.ids[n]);
    stand_on_roads(out, cell, cell.ground_count, static_cast<u32>(cell.instances.size()));
    cell.version = new_version();
    cell.dirty = false;
    cell.fallen_dirty = false;
    ++out.cells_rebuilt;
    for (const u32 m : before) {
        if (out.users[m] == 0) {
            return false;
        }
    }
    return true;
}

// Makes a cell's ground instances again in place when their count is as
// before (the rest of the cell kept, its place too); false when it needs a
// full rebuild. `compact`: a material lost its last user.
bool rebuild_ground(const world::Scene& scene, const TerrainMeshes* terrain, const FarGround* far,
                    world::CellCoord coord, SceneFrame& out, SceneFrame::Cell& cell, bool& compact) {
    if (cell.version == 0 || !cell.placed || cell.ground_count > cell.instances.size()) {
        return false;
    }
    SceneFrame::Cell fresh;
    emit_ground(scene, terrain, far, coord, out, fresh); // counts its materials' users
    if (fresh.instances.size() != cell.ground_count || fresh.decals.size() != cell.ground_decals ||
        cell.ground_decals > cell.decals.size()) {
        for (const render::Instance& i : fresh.instances) {
            if (i.material < out.users.size()) --out.users[i.material]; // not used after all
        }
        return false;
    }
    // (The same number of scars' decals: theirs made again in place, as the instances.)
    std::copy(fresh.decals.begin(), fresh.decals.end(), cell.decals.begin());
    for (u32 k = 0; k < cell.ground_count; ++k) {
        const u32 m = cell.instances[k].material;
        if (m < out.users.size() && --out.users[m] == 0) compact = true;
        cell.instances[k] = fresh.instances[k];
        out.instances[cell.first + k] = fresh.instances[k];
    }
    cell.ground = fresh.ground;
    cell.prev_version = cell.version;
    cell.changed_first = 0;
    cell.changed_count = cell.ground_count;
    if (const u32 all = static_cast<u32>(cell.instances.size()); stand_on_roads(out, cell, cell.ground_count, all)) {
        for (u32 k = cell.ground_count; k < all; ++k) out.instances[cell.first + k] = cell.instances[k];
        cell.changed_count = all; // (a road moved under what stands there)
    }
    cell.version = new_version();
    cell.ground_dirty = false;
    ++out.cells_rebuilt;
    return true;
}

// Makes a cell's fallen trees' instances again in place when the same
// trees are fallen and they draw as many instances as before (the rest of
// the cell kept, its place too); false when it needs a full rebuild.
// `compact`: a material lost its last user.
bool rebuild_fallen(const world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
                    const ScatterPlacer* scatter, world::CellCoord coord, SceneFrame& out, SceneFrame::Cell& cell,
                    bool& compact) {
    if (cell.version == 0 || !cell.placed || !cell.scattered || scatter == nullptr || out.fallen == nullptr ||
        cell.fallen_first > cell.fallen_end || cell.fallen_end > cell.instances.size() || cell.fallen_decals != cell.fallen_decals_end) {
        return false;
    }
    const ScatterPlacer::Cell* placed = scatter->find(coord);
    if (placed == nullptr) return false;
    const sim::FallenCell* fallen = nullptr;
    if (const auto f = out.fallen->find(coord); f != out.fallen->end() && f->second.serial == placed->serial) {
        fallen = &f->second;
    }
    const std::vector<sim::ChoppedTree>* chopped = nullptr;
    if (out.chopped != nullptr) {
        const auto c = out.chopped->find(coord);
        if (c != out.chopped->end() && c->second.serial == placed->serial) chopped = &c->second.trees;
    }
    // The same trees fallen and notched as drawn (a deeper notch, a trunk rolling on: in place).
    std::vector<u32> now;
    tail_points(fallen, chopped, now);
    if (now.empty() || now != cell.fallen_points) return false;
    SceneFrame::Cell fresh;
    emit_scatter(scene, *placed, renderer, meshes, out, fresh, fallen, chopped, true); // counts its materials' users
    const usize count = cell.fallen_end - cell.fallen_first;
    if (fresh.instances.size() != count || !fresh.decals.empty()) {
        for (const render::Instance& i : fresh.instances) {
            if (i.material < out.users.size()) --out.users[i.material]; // not used after all
        }
        return false;
    }
    // Only from the first to the last that changed is the renderer told of (a wood lying
    // still with one log rolling on: that log, not every stump and top of the cell).
    usize lo = count, hi = 0;
    for (usize k = 0; k < count; ++k) {
        render::Instance& was = cell.instances[cell.fallen_first + k];
        const render::Instance& is = fresh.instances[k];
        if (was.material < out.users.size() && --out.users[was.material] == 0) compact = true;
        if (!(was.position == is.position && was.rotation == is.rotation && was.scale == is.scale && was.mesh == is.mesh &&
              was.material == is.material && was.moves == is.moves && was.seed == is.seed &&
              was.blotches == is.blotches)) {
            lo = std::min(lo, k);
            hi = k + 1;
        }
        was = is;
        out.instances[cell.first + cell.fallen_first + k] = is;
    }
    cell.fallen_dirty = false;
    if (lo >= hi) return true; // (drawn as it was)
    cell.prev_version = cell.version;
    cell.version = new_version();
    cell.changed_first = cell.fallen_first + static_cast<u32>(lo);
    cell.changed_count = static_cast<u32>(hi - lo);
    cell.fallen_dirty = false;
    ++out.cells_rebuilt;
    return true;
}

// Moves a cell's entities in `cell.moved` (only where they are drawn
// changed: a pose, a swing) in place, the rest of the cell kept, its place
// too; false when it needs a full rebuild (one draws other than it did).
// `in_place`: the cell already changed in place this frame (its ground,
// its fallen trees): the range the renderer is told of grows to hold both.
bool rebuild_moved(const world::Scene& scene, const MeshLibrary& meshes, SceneFrame& out, SceneFrame::Cell& cell,
                   bool in_place) {
    if (cell.version == 0 || !cell.placed) {
        return false;
    }
    u32 lo = ~u32{0};
    u32 hi = 0;
    bool decals_moved = false;
    bool lights_moved = false;
    const auto put = [](render::Instance& i, const world::Transform& t, bool scaled, bool moves, render::Blotches blotches) {
        i.position = t.position;
        i.rotation = t.rotation;
        if (scaled) i.scale = t.scale;
        i.moves = moves; // (moving bodies come to rest: into the voxel world again)
        if (i.blotches != render::Blotches::none) i.blotches = blotches; // (a piece knocked loose takes its own along)
    };
    const auto put_decal = [](render::Decal& d, const world::Transform& t) {
        d.position = t.position;
        d.rotation = t.rotation;
        d.size = t.scale;
    };
    for (const world::EntityId id : cell.moved) {
        const auto slot = std::lower_bound(cell.slots.begin(), cell.slots.end(), id,
                                           [](const SceneFrame::Slot& s, world::EntityId v) { return s.id < v; });
        const world::Entity* e = scene.find_here(id);
        if (slot == cell.slots.end() || slot->id != id) {
            if (e == nullptr || !e->visible) continue; // drew nothing, draws nothing
            return false;
        }
        if (e == nullptr || !e->visible || slot->first + slot->count > cell.instances.size() ||
            slot->decal_first + slot->decals > cell.decals.size() ||
            slot->light_first + slot->lights > cell.lights.size()) {
            return false;
        }
        if ((e->mirror.on && mirror_shape(e->shape)) || slot->mirrors) {
            return false; // a mirror that moves: the cell's are gathered again
        }
        const world::Transform& at = drawn_at(out, *e);
        const bool moves = entity_moves(out, *e);
        const render::Blotches blotches = entity_blotches(*e, moves);
        if (e->shape == world::Shape::kit) {
            const world::Kit* kit = scene.kit_of(*e);
            const u32 own_lamp = e->lamp.on ? 1u : 0u;
            if (kit == nullptr) {
                if (slot->count == 0 && slot->decals == 0 && slot->lights == own_lamp) {
                    if (own_lamp == 1) {
                        put_lamp(cell.lights[slot->light_first], e->lamp, at, lamp_shadow_id(e->lamp, id, 0), e->shape);
                        lights_moved = true;
                    }
                    continue;
                }
                return false;
            }
            // Each piece drew a decal or its instances, in order (as emit
            // draws them: one, one for each part of its mesh, or none while
            // its file is not there); loose ones where they fell.
            const auto instances_of = [&meshes](const world::KitPiece& p) -> u32 {
                if (p.shape == world::Shape::decal || p.shape == world::Shape::kit || world::hangs(p.shape)) return 0;
                if (p.shape != world::Shape::mesh) return 1;
                const MeshLibrary::Mesh* file = meshes.find_normalized(p.mesh);
                if (file == nullptr || file->id == render::k_no_mesh) return 0;
                return file->parts.empty() ? 1u : static_cast<u32>(file->parts.size());
            };
            // (Looked up once a piece: kept in the frame's scratch list.)
            const std::vector<sim::PiecePose>* loose = nullptr;
            if (out.piece_poses != nullptr) {
                const auto l = out.piece_poses->find(id);
                if (l != out.piece_poses->end()) loose = &l->second;
            }
            // Which pieces are drawn now (as emit draws them: a pre-cut file's whole until it breaks).
            const bool whole_kit = world::has_whole(*kit);
            const bool broken = loose != nullptr && !loose->empty();
            // (A mirror moves with it, goes as it breaks and is there again mended; one that lies broken shows none.)
            if (slot->mirrors || (slot->glass && !broken) || (e->mirror.on && kit->breakable && !broken)) return false;
            std::vector<u8>& drawn = out.piece_drawn;
            drawn.assign(kit->pieces.size(), 1);
            if (whole_kit || broken) {
                usize at_loose = 0;
                for (u32 k = 0; k < kit->pieces.size(); ++k) {
                    while (loose != nullptr && at_loose < loose->size() && (*loose)[at_loose].piece < k) ++at_loose;
                    const bool fell = loose != nullptr && at_loose < loose->size() && (*loose)[at_loose].piece == k;
                    drawn[k] = world::piece_drawn(kit->pieces[k], whole_kit, broken, fell, fell && (*loose)[at_loose].split) ? 1 : 0;
                }
            }
            std::vector<u32>& counts = out.piece_counts;
            counts.clear();
            u32 decal_pieces = 0;
            u32 piece_instances = 0;
            u32 lamp_pieces = 0;
            for (u32 k = 0; k < kit->pieces.size(); ++k) {
                const world::KitPiece& p = kit->pieces[k];
                const bool shown = drawn[k] != 0;
                decal_pieces += shown && p.shape == world::Shape::decal ? 1u : 0u;
                counts.push_back(shown ? instances_of(p) : 0u);
                piece_instances += counts.back();
                lamp_pieces += shown && p.lamp.on ? 1u : 0u;
            }
            if (slot->decals != decal_pieces || slot->count != piece_instances) return false;
            if (slot->lights != lamp_pieces + own_lamp) return false;
            usize next = 0;
            u32 instance = slot->first;
            u32 decal = slot->decal_first;
            u32 light = slot->light_first;
            if (own_lamp == 1) put_lamp(cell.lights[light++], e->lamp, at, lamp_shadow_id(e->lamp, id, 0), e->shape);
            for (u32 k = 0; k < kit->pieces.size(); ++k) {
                const world::KitPiece& p = kit->pieces[k];
                while (loose != nullptr && next < loose->size() && (*loose)[next].piece < k) ++next;
                const bool fell = loose != nullptr && next < loose->size() && (*loose)[next].piece == k;
                if (drawn[k] == 0) continue;
                const world::Transform t = fell ? (*loose)[next].at : place(at, p.transform);
                if (p.shape == world::Shape::decal) {
                    put_decal(cell.decals[decal++], t);
                } else {
                    for (u32 n = counts[k]; n > 0; --n) {
                        put(cell.instances[instance++], t, true, moves || (world::is_guest(id) && slight(p)) || (fell && (*loose)[next].moving()),
                            fell ? render::Blotches::own : blotches);
                    }
                }
                if (p.lamp.on) put_lamp(cell.lights[light++], p.lamp, t, lamp_shadow_id(p.lamp, id, k + 1), p.shape);
            }
        } else {
            if (slot->lights != (e->lamp.on ? 1u : 0u)) return false;
            if (slot->lights == 1) {
                put_lamp(cell.lights[slot->light_first], e->lamp, at, lamp_shadow_id(e->lamp, id, 0),
                         e->shape);
                lights_moved = true;
            }
            if (slot->count + slot->decals == 0) continue; // draws nothing (a mesh not loaded, a cloth with no mesh yet)
            // One decal, or its instances: one, or one for each part of its mesh, all where it is.
            if (slot->decals == 1 && slot->count == 0) {
                put_decal(cell.decals[slot->decal_first], at);
            } else if (slot->decals == 0) {
                for (u32 k = 0; k < slot->count; ++k) {
                    put(cell.instances[slot->first + k], at, !world::hangs(e->shape), moves, blotches);
                }
            } else {
                return false;
            }
        }
        decals_moved = decals_moved || slot->decals > 0;
        lights_moved = lights_moved || slot->lights > 0;
        if (slot->count > 0) {
            lo = std::min(lo, slot->first);
            hi = std::max(hi, slot->first + slot->count);
        }
    }
    cell.moved.clear();
    if (decals_moved || lights_moved) ++out.cells_rebuilt; // the frame's decals and lamps gathered again
    if (lo >= hi) {
        return true; // no instance moved
    }
    stand_on_roads(out, cell, lo, hi);
    for (u32 k = lo; k < hi; ++k) out.instances[cell.first + k] = cell.instances[k];
    if (in_place && cell.prev_version != 0) {
        // Changed from the same version as the other in-place change: one range holding both.
        const u32 end = std::max(hi, cell.changed_first + cell.changed_count);
        cell.changed_first = std::min(lo, cell.changed_first);
        cell.changed_count = end - cell.changed_first;
    } else {
        cell.prev_version = cell.version;
        cell.version = new_version();
        cell.changed_first = lo;
        cell.changed_count = hi - lo;
    }
    ++out.cells_rebuilt;
    return true;
}

// Every entity (and built terrain tile) into its cell, all of them to be
// built; an empty material table.
void start_over(const world::Scene& scene, const TerrainMeshes* terrain, const FarGround* far,
                const ScatterPlacer* scatter, SceneFrame& out) {
    out.grid.clear();
    out.where.clear();
    out.lookup.clear();
    out.materials.clear();
    out.moving_glows.clear();
    out.skin_looks.clear();
    out.skin_detail.clear();
    out.skin_displacement.clear();
    out.skin_transmission.clear();
    out.skin_masks.clear();
    out.skin_key.clear();
    out.skin_refused = false;
    out.faces.clear();
    out.skin_wrinkles.clear();
    out.glow_entities.clear();
    out.eye_looks.clear();
    out.eye_key.clear();
    out.eye_refused = false;
    out.hair_card_looks.clear();
    out.hair_card_maps.clear();
    out.hair_card_key.clear();
    out.hair_cards_refused = false;
    out.material_textures.clear();
    out.material_kind.clear();
    out.users.clear();
    out.foliage.clear();
    out.foliage_held.clear(); // (their users went with the table)
    out.foliage_coming = false;
    out.order.clear();
    out.instances.clear(); // laid out afresh
    out.free.clear();
    out.pieces.clear();
    out.figure_cells.clear(); // (built again by whoever started over)
    out.figure_versions.clear();
    for (const world::Entity& e : scene.entities()) {
        const world::CellCoord c = world::cell_of(e.transform.position);
        out.grid[c].ids.push_back(e.id);
        out.where[e.id] = c;
    }
    out.props_broken.clear();
    out.wires_waiting.clear();
    for (const auto& [id, e] : scene.guests()) {
        if (mind_prop(scene, id, out) || e.shape == world::Shape::kit) continue;
        const world::CellCoord c = world::cell_of(e.transform.position); // (a wire come down)
        out.grid[c].ids.push_back(id);
        out.where[id] = c;
    }
    if (out.road_props != nullptr) out.road_props->each_cell([&](world::CellCoord c) { out.grid[c]; });
    out.terrain_material = scene.terrain.material;
    out.ground_layered = ground_layered(scene);
    if (terrain != nullptr) {
        for (const auto& [c, heights] : scene.terrain.tiles()) {
            if (terrain->mesh(c) != render::k_no_mesh) out.grid[c];
        }
        if (far != nullptr) {
            for (const world::CellCoord c : far->piece_cells()) out.grid[c];
        }
    }
    if (scatter != nullptr) {
        for (const world::CellCoord c : scatter->cells()) out.grid[c];
    }
}

const render::Instance k_hole{{}, {}, {1.0f, 1.0f, 1.0f}, render::k_no_mesh, 0};

// Makes [first, first + count) a hole. For finding room it joins the
// holes beside it; it is sent as pieces of their own (k_piece at most),
// which keep their place and version until a cell takes them, so the
// renderer looks at a hole once, when it is made, and a cell taking part
// of one re-sends at most a piece.
constexpr u32 k_piece = 1024;
void release(SceneFrame& out, u32 first, u32 count) {
    if (count == 0) return;
    std::fill_n(out.instances.begin() + first, count, k_hole);
    for (u32 at = 0; at < count; at += k_piece) {
        out.pieces[first + at] = {std::min(k_piece, count - at), new_version()};
    }
    auto next = out.free.lower_bound(first);
    if (next != out.free.end() && next->first == first + count) {
        count += next->second.count;
        next = out.free.erase(next);
    }
    if (next != out.free.begin()) {
        const auto before = std::prev(next);
        if (before->first + before->second.count == first) {
            first = before->first;
            count += before->second.count;
            out.free.erase(before);
        }
    }
    out.free[first] = {count, 0};
}

// [first, first + count), part of a hole, taken by a cell: the pieces in
// it go, and one cut by its end leaves the rest as a new piece.
void take(SceneFrame& out, u32 first, u32 count) {
    const u32 end = first + count;
    auto it = out.pieces.lower_bound(first);
    while (it != out.pieces.end() && it->first < end) {
        const u32 piece_end = it->first + it->second.count;
        it = out.pieces.erase(it);
        if (piece_end > end) {
            out.pieces[end] = {piece_end - end, new_version()};
            break;
        }
    }
}

// Puts the cell's instances in its place, finding it a new one (the first
// hole it fits, or the end) if it has none or has outgrown it: with room to
// grow if it outgrew its place (a new cell gets none, so it fits a hole
// another cell of its size left).
void place(SceneFrame& out, SceneFrame::Cell& cell) {
    const u32 need = static_cast<u32>(cell.instances.size());
    // A place far bigger than the cell needs now (scatter thinned) is given
    // back, so its room is a hole others take.
    const bool shrink = cell.placed && cell.capacity > 4096 && need < cell.capacity / 4;
    if (!cell.placed || need > cell.capacity || shrink) {
        const bool room = cell.placed;
        if (cell.placed) release(out, cell.first, cell.capacity);
        cell.placed = true;
        cell.capacity = need == 0 || !room ? need : need + std::max<u32>(need / 4, 4);
        cell.first = static_cast<u32>(out.instances.size());
        for (auto it = out.free.begin(); it != out.free.end() && cell.capacity > 0; ++it) {
            if (it->second.count < cell.capacity) continue;
            cell.first = it->first;
            const u32 rest = it->second.count - cell.capacity;
            out.free.erase(it);
            if (rest > 0) out.free[cell.first + cell.capacity] = {rest, 0};
            take(out, cell.first, cell.capacity);
            break;
        }
        if (cell.capacity == 0) {
            cell.first = 0; // an empty place tiles anywhere, and holes never merge around it there
        } else if (cell.first == out.instances.size()) {
            out.instances.resize(out.instances.size() + cell.capacity, k_hole);
        }
    }
    std::copy(cell.instances.begin(), cell.instances.end(), out.instances.begin() + cell.first);
    std::fill_n(out.instances.begin() + cell.first + need, cell.capacity - need, k_hole);
}

// The figures' cells brought up to `draws` (null: none are drawn): each
// chunk of slots whose version is not the one it was built from is built
// again whole (64 slots: a look's instances in a pose are made once a call
// and copied to each of its figures in it, so a chunk costs a few copies), and chunks
// past the slots there are go. `lost`: a material lost its last user.
// `materials`: a chunk draws with other materials than it did (one only
// moved, or in another pose of its look, does not).
// False: nothing changed. The chunks built are left in out.figure_rebuilt,
// their places to be found.
bool follow_figures(const FigureDraws* draws, const render::Renderer& renderer, const MeshLibrary& meshes,
                    SceneFrame& out, bool& lost, bool& materials) {
    static const FigureDraws none;
    const FigureDraws& d = draws != nullptr ? *draws : none;
    const usize chunks = std::min((d.slots.size() + k_figure_chunk - 1) / k_figure_chunk, d.versions.size());
    out.figure_rebuilt.clear();
    out.figure_looks.clear();
    out.figure_tints.clear();
    out.figure_made.instances.clear();
    std::vector<u32>& before = out.scratch; // the materials that lost a user here
    before.clear();
    const auto forget = [&](SceneFrame::Cell& cell) {
        for (const render::Instance& i : cell.instances) {
            if (i.mesh == render::k_no_mesh || i.material >= out.users.size()) continue;
            --out.users[i.material];
            before.push_back(i.material);
        }
        cell.instances.clear();
    };
    bool changed = false;
    while (out.figure_cells.size() > chunks) {
        SceneFrame::Cell& cell = out.figure_cells.back();
        materials = materials || !cell.instances.empty();
        forget(cell);
        if (cell.placed) release(out, cell.first, cell.capacity);
        out.figure_cells.pop_back();
        out.figure_versions.pop_back();
        changed = true;
    }
    out.figure_cells.resize(chunks);
    out.figure_versions.resize(chunks, 0);
    static const world::DecalSettings no_decal;
    const auto drawn = [](const FigureDraw& f) {
        // (One whose first part came to nothing is not drawn: emit would draw its file, unposed.)
        return (f.look != nullptr || f.material != nullptr) && f.meshes != nullptr && !f.meshes->empty() && f.meshes->front() != render::k_no_mesh;
    };
    // The table's material for a tinted figure's first part (the look's own in its person's colour):
    // looked up once a call for each, and counted like the looks' own instances (taken off below).
    const auto tinted = [&](const FigureDraw& f, bool textured) {
        const auto [it, added] = out.figure_tints.try_emplace(f.material, 0u);
        if (added) {
            render::Instance counted = k_hole;
            counted.material = it->second =
                material_index(*f.material, out, textured, false, nullptr, nullptr, k_no_face, true);
            out.figure_made.instances.push_back(counted);
        }
        return it->second;
    };
    // What a look's figure draws in a pose: made once, each part with its look.
    const auto made = [&](const FigureDraw& f) {
        const auto it = out.figure_looks.find(f.meshes);
        if (it != out.figure_looks.end()) return it->second;
        if (f.look == nullptr) { // (a mesh by itself)
            render::Instance one;
            one.mesh = f.meshes->front();
            one.material = tinted(f, false);
            one.moves = true;
            ++out.users[one.material];
            const SceneFrame::FigureLook look{static_cast<u32>(out.figure_made.instances.size()), 1, false};
            out.figure_made.instances.push_back(one);
            out.figure_looks.emplace(f.meshes, look);
            return look;
        }
        out.figure_rest.assign(f.meshes->begin() + 1, f.meshes->end());
        const u32 first = static_cast<u32>(out.figure_made.instances.size());
        // (A pose with a mesh for each part of the file as it is now: with another number emit would
        // draw the file's own parts, unposed. Such a one draws nothing.)
        const MeshLibrary::Mesh* file = meshes.find_normalized(f.look->mesh);
        const bool fits = file != nullptr && std::max<usize>(file->parts.size(), 1) == f.meshes->size();
        if (fits) {
            emit(world::Shape::mesh, f.look->mesh, f.at, f.look->material, no_decal, renderer, meshes, out, out.figure_made,
                 f.meshes->front(), true, &out.figure_rest, &f.look->parts);
        }
        const SceneFrame::FigureLook look{first, static_cast<u32>(out.figure_made.instances.size()) - first,
                                          fits && file->has_uvs};
        out.figure_looks.emplace(f.meshes, look);
        return look;
    };
    for (usize c = 0; c < chunks; ++c) {
        if (out.figure_versions[c] == d.versions[c]) continue;
        SceneFrame::Cell& cell = out.figure_cells[c];
        const auto used = [&cell](std::vector<u32>& list) {
            list.clear();
            for (const render::Instance& i : cell.instances) {
                if (i.mesh != render::k_no_mesh) list.push_back(i.material);
            }
            std::sort(list.begin(), list.end());
            list.erase(std::unique(list.begin(), list.end()), list.end());
        };
        used(out.figure_materials_before);
        forget(cell);
        const usize first = c * k_figure_chunk, end = std::min(d.slots.size(), first + k_figure_chunk);
        u32 parts = 0;
        // Holes stand where its first figure does: a cell's instances are kept as floats about its first.
        render::Instance hole = k_hole;
        for (usize s = first; s < end; ++s) {
            if (!drawn(d.slots[s])) continue;
            if (parts == 0) hole.position = d.slots[s].at.position;
            parts = std::max(parts, made(d.slots[s]).count);
        }
        cell.instances.assign((end - first) * parts, hole);
        for (usize s = first; s < end && parts > 0; ++s) {
            const FigureDraw& f = d.slots[s];
            if (!drawn(f)) continue;
            const SceneFrame::FigureLook look = made(f);
            for (u32 k = 0; k < look.count; ++k) {
                render::Instance i = out.figure_made.instances[look.first + k];
                if (k == 0 && f.material != nullptr) i.material = tinted(f, look.textured); // (its first part: the look's own material's)
                i.position = f.at.position;
                i.rotation = f.at.rotation;
                i.scale = f.at.scale;
                ++out.users[i.material];
                cell.instances[(s - first) * parts + k] = i;
            }
        }
        used(out.figure_materials);
        materials = materials || out.figure_materials != out.figure_materials_before;
        cell.prev_version = 0;
        cell.version = new_version();
        out.figure_versions[c] = d.versions[c];
        out.figure_rebuilt.push_back(static_cast<u32>(c));
        changed = true;
    }
    // (What the looks' own instances counted: they are not drawn.)
    for (const render::Instance& i : out.figure_made.instances) {
        --out.users[i.material];
        before.push_back(i.material);
    }
    for (const u32 m : before) lost = lost || out.users[m] == 0;
    if (changed) ++out.cells_rebuilt; // (the frame's cells gathered again)
    return changed;
}

// A figures' chunk built again finds its place (one with nothing to draw has none).
void place_figures(SceneFrame& out, SceneFrame::Cell& cell) {
    if (!cell.instances.empty()) {
        place(out, cell);
        return;
    }
    if (cell.placed) release(out, cell.first, cell.capacity);
    cell.placed = false;
    cell.capacity = 0;
}

bool same_kit(const world::Kit& a, const world::Kit& b) {
    if (a.name != b.name || a.pieces.size() != b.pieces.size()) {
        return false;
    }
    if (!(a.other_cuts == b.other_cuts) && !std::equal(a.other_cuts.begin(), a.other_cuts.end(), b.other_cuts.begin(), b.other_cuts.end(),
                                                       [](const world::Kit& x, const world::Kit& y) { return x.pieces == y.pieces; })) {
        return false;
    }
    for (usize i = 0; i < a.pieces.size(); ++i) {
        const world::KitPiece& p = a.pieces[i];
        const world::KitPiece& q = b.pieces[i];
        const auto same3 = [](const auto& u, const auto& v) { return u.x == v.x && u.y == v.y && u.z == v.z; };
        if (p.shape != q.shape || p.mesh != q.mesh || !same3(p.transform.position, q.transform.position) ||
            !(p.transform.rotation == q.transform.rotation) || !same3(p.transform.scale, q.transform.scale) ||
            !same3(p.material.base_color, q.material.base_color) || p.material.roughness != q.material.roughness ||
            p.material.metallic != q.material.metallic || !same3(p.material.emissive, q.material.emissive) ||
            p.material.sway != q.material.sway || p.material.flutter != q.material.flutter ||
            p.material.two_sided != q.material.two_sided || p.material.translucency != q.material.translucency ||
            p.material.through_color != q.material.through_color ||
            p.material.glass != q.material.glass || p.material.refraction != q.material.refraction ||
            p.material.alpha_cutoff != q.material.alpha_cutoff || p.material.canopy != q.material.canopy ||
            p.material.season != q.material.season ||
            !(p.material.maps == q.material.maps) || !(p.material.skin == q.material.skin) ||
            !(p.material.eye == q.material.eye) || p.material.casts_shadow != q.material.casts_shadow ||
            p.material.glow_light != q.material.glow_light || p.material.glow_motion != q.material.glow_motion ||
            p.material.glow_dip != q.material.glow_dip || p.material.glow_speed != q.material.glow_speed ||
            p.material.glow_at_night != q.material.glow_at_night ||
            !(p.material.hair_cards == q.material.hair_cards) || p.material.surface != q.material.surface ||
            !(p.material.grime == q.material.grime) ||
            !(p.decal == q.decal) ||
            !(p.lamp == q.lamp) || p.parent != q.parent || p.whole != q.whole) {
            return false;
        }
    }
    return true;
}

// The names of kits added, removed or changed since `before`.
std::vector<std::string> changed_kits(const std::vector<world::Kit>& before, const std::vector<world::Kit>& now) {
    std::vector<std::string> names;
    std::unordered_map<std::string, const world::Kit*> old;
    for (const world::Kit& k : before) {
        old[k.name] = &k;
    }
    for (const world::Kit& k : now) {
        const auto it = old.find(k.name);
        if (it == old.end() || !same_kit(*it->second, k)) {
            names.push_back(k.name);
        }
        if (it != old.end()) {
            old.erase(it);
        }
    }
    for (const auto& [name, kit] : old) {
        names.push_back(name);
    }
    return names;
}

} // namespace

void pose_faces(SceneFrame& out, const world::Scene& scene,
                const std::function<FacePose(world::EntityId, const FaceWrinkles&)>& pose_of) {
    out.skin_wrinkles.assign(out.faces.size(), render::SkinWrinkles{});
    for (usize i = 0; i < out.faces.size(); ++i) {
        SceneFrame::Face& face = out.faces[i];
        if (face.entity == 0 || face.wrinkles == nullptr) continue;
        // (Gone, or drawn from its file's mesh again: nothing drawn names its slot any more.)
        const FacePose pose = scene.find(face.entity) != nullptr ? pose_of(face.entity, *face.wrinkles) : FacePose{};
        if (pose.weights == nullptr) {
            face = {};
            continue;
        }
        wrinkle_grid(*face.wrinkles, *pose.weights, face.shown, face.grid, pose.scale);
        render::SkinWrinkles& r = out.skin_wrinkles[i];
        if (out.textures != nullptr) {
            for (u32 set = 0; set < render::k_wrinkle_sets; ++set) {
                r.normal[set] = out.textures->id(face.maps[set]);
                r.roughness[set] = out.textures->id(face.maps[3 + set]);
                r.base_color[set] = out.textures->id(face.maps[6 + set]);
            }
        }
        r.weights = face.grid;
    }
}

usize SceneFrame::MaterialHash::operator()(const MaterialKey& k) const {
    u64 h = 1469598103934665603ull;
    for (const u32 b : k.bits) {
        h = (h ^ b) * 1099511628211ull;
    }
    return static_cast<usize>(h);
}

world::Transform place(const world::Transform& parent, const world::Transform& child) {
    world::Transform out;
    // Pieces sit within a few hundred metres of their kit: float is plenty.
    const Vec3 scaled{static_cast<float>(child.position.x) * parent.scale.x,
                      static_cast<float>(child.position.y) * parent.scale.y,
                      static_cast<float>(child.position.z) * parent.scale.z};
    const Vec3 offset = rotate(parent.rotation, scaled);
    out.position = parent.position + DVec3{offset.x, offset.y, offset.z};
    out.rotation = normalize(parent.rotation * child.rotation);
    out.scale = {parent.scale.x * child.scale.x, parent.scale.y * child.scale.y, parent.scale.z * child.scale.z};
    return out;
}

// The scene's dense scatter layers (world::ScatterLayer::dense) as the
// renderer's foliage kinds: each visible item whose mesh is here, its share
// of the layer's density by weight (at most render::k_max_foliage_kinds in
// all). A file in parts is a kind a part, alike but for mesh and look, so they grow in the same
// places. Their materials are held one user a kind, so the table keeps them.
// True when the kinds' materials changed.
bool dense_foliage(const world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
                   SceneFrame& out) {
    std::vector<u32> held;
    struct Item {
        const world::ScatterItem* item = nullptr;
        const MeshLibrary::Mesh* file = nullptr;
        render::FoliageKind kind;
    };
    std::vector<Item> items;
    out.foliage.clear();
    out.foliage_coming = false;
    // The masked layers' bits, as the mask's tiles have them (only kept out of water, with none:
    // not masked).
    const bool wet = world::has_water(scene.water);
    const bool pathed = world::has_surfaced_paths(scene.recipe);
    world::DenseMaskBits in_order;
    const world::DenseMaskBits* bits = out.mask_bits;
    if (bits == nullptr) {
        in_order.update(scene.scatter, wet, pathed);
        bits = &in_order;
    }
    for (usize index = 0; index < scene.scatter.size(); ++index) {
        const world::ScatterLayer& l = scene.scatter[index];
        if (!l.dense || !l.visible || l.items.empty()) continue;
        out.foliage_coming = true;
        u32 mask = render::k_no_foliage_mask;
        if (world::dense_layer_masked(l, wet, pathed)) {
            const i32 bit = bits->bit_of(l.name);
            if (bit < 0) continue; // (no bit yet: not drawn, never unmasked)
            mask = static_cast<u32>(bit);
        }
        double total = 0.0;
        for (const world::ScatterItem& item : l.items) total += std::max(0.0f, item.weight);
        if (!(total > 0.0)) continue;
        for (usize k = 0; k < l.items.size() && items.size() < render::k_max_foliage_kinds; ++k) {
            const world::ScatterItem& item = l.items[k];
            const MeshLibrary::Mesh* found = item.shape == world::Shape::mesh ? meshes.find_normalized(item.mesh) : nullptr;
            render::MeshId mesh = render::k_no_mesh;
            if (item.shape == world::Shape::mesh) {
                if (found != nullptr) mesh = found->id;
            } else if (item.shape != world::Shape::decal && item.shape != world::Shape::kit &&
                       !world::hangs(item.shape)) {
                mesh = renderer.builtin(builtin(item.shape));
            }
            if (mesh == render::k_no_mesh) continue; // (not loaded yet)
            render::FoliageKind f;
            f.mesh = mesh;
            // (Kept out of water alone: past the masks sent, it stands as far as the eye goes.)
            f.far_without_mask = l.area == std::nullopt && l.outline.size() < 3 && l.erase.empty();
            f.spacing = std::max(l.spacing, render::k_min_foliage_spacing);
            f.density = static_cast<float>(static_cast<double>(l.density) * std::max(0.0f, item.weight) / total);
            f.jitter = l.jitter;
            f.scale_min = item.scale_min;
            f.scale_max = item.scale_max;
            f.height_min = l.height_min;
            f.height_max = l.height_max;
            f.slope_min = l.slope_min;
            f.slope_max = l.slope_max;
            f.align = item.align;
            f.sink = item.sink;
            if (l.clump_size > 0.0f) {
                f.clump_size = l.clump_size;
                f.clumping = l.clumping;
            } else {
                f.clumping = 0.0f;
            }
            f.reach = std::min(l.reach, render::k_max_foliage_reach);
            // (Each layer's items, and two layers left at the same seed, on grids of their own.)
            f.seed = l.seed * 0x9E3779B1u + static_cast<u32>(k) * 0x85EBCA77u + static_cast<u32>(index) * 0xC2B2AE3Du;
            f.mask = mask;
            items.push_back({&item, found, f});
        }
    }
    // Each item a kind, and what room is left for the parts of those in parts: all of a file's, or it
    // is drawn whole (a plant is never its leaves alone).
    usize room = render::k_max_foliage_kinds - items.size();
    std::vector<ScatteredPart> rest;
    for (Item& i : items) {
        const u32 parts = i.file != nullptr ? i.file->scattered_parts : 0;
        const bool in_parts = parts > 0 && parts - 1 <= room;
        const OfMesh of_mesh(out, i.file);
        render::FoliageKind& f = i.kind;
        if (i.file != nullptr) f.mesh = scattered_first(*i.file, in_parts);
        f.material = material_index(i.item->material, out, has_uvs(i.item->shape, i.file) &&
                                                               (parts == 0 || in_parts || i.file->whole_maps));
        held.push_back(f.material);
        const usize first = out.foliage.size();
        out.foliage.push_back(f);
        if (!in_parts) continue;
        rest.clear();
        scattered_rest(*i.file, i.item->material, out, rest);
        // (A solid part shows a quarter of its surface at once, what is drawn from both sides half.)
        const auto shown = [&](float area, u32 material) { return area * (out.materials[material].two_sided ? 1.0f : 0.5f); };
        const float own = shown(i.file->parts.front().area, f.material);
        float all = own;
        for (const ScatteredPart& r : rest) all += shown(r.area, r.material);
        const float even = 1.0f / static_cast<float>(rest.size() + 1);
        const auto share = [&](float part) { return all > 0.0f && std::isfinite(all) ? part / all : even; };
        out.foliage.back().share = share(own);
        for (const ScatteredPart& r : rest) {
            f.mesh = r.mesh;
            f.material = r.material;
            f.share = share(shown(r.area, r.material));
            f.counts = false;
            held.push_back(r.material);
            out.foliage.push_back(f);
        }
        room -= rest.size();
        // Its shade is counted once: by its first part drawn from both sides (blades), or its first.
        for (usize k = first; k < out.foliage.size(); ++k) {
            if (!out.materials[out.foliage[k].material].two_sided) continue;
            out.foliage[first].counts = false;
            out.foliage[k].counts = true;
            for (usize each = first; each < out.foliage.size(); ++each) out.foliage[each].among_blades = true;
            break;
        }
    }
    // (Last frame's let go after this frame's are held: none drops to no users between.)
    for (const u32 m : out.foliage_held) {
        if (m < out.users.size() && out.users[m] > 0) --out.users[m];
    }
    const bool changed = held != out.foliage_held;
    out.foliage_held = std::move(held);
    return changed;
}

void scene_frame(world::Scene& scene, const render::Renderer& renderer, const MeshLibrary& meshes,
                 SceneFrame& out, TerrainMeshes* terrain, FarGround* far, ScatterPlacer* scatter,
                 const std::unordered_map<world::EntityId, world::Transform>* poses,
                 std::span<const world::EntityId> redraw,
                 const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>* piece_poses,
                 const sim::FallenTrees* fallen, std::span<const world::CellCoord> redraw_cells,
                 const std::unordered_map<world::EntityId, render::MeshId>* skinned,
                 const std::unordered_map<world::EntityId, render::MeshId>* cloth,
                 std::span<const world::EntityId> moved,
                 const std::unordered_map<world::EntityId, world::Transform>* swings,
                 const std::unordered_map<world::EntityId, world::Transform>* walkers,
                 const std::unordered_set<world::EntityId>* moving,
                 const std::unordered_map<world::EntityId, world::Transform>* ragdolls,
                 const std::unordered_map<world::EntityId, std::vector<render::MeshId>>* skinned_parts,
                 const FigureDraws* figures,
                 const std::unordered_map<world::EntityId, world::Transform>* grown,
                 const std::unordered_set<world::EntityId>* growing, const sim::ChoppedTrees* chopped) {
    out.cells_rebuilt = 0;
    out.maps_seen.clear(); // the scene may have changed since: its materials' addresses with it
    out.skin_seen.clear();
    out.hair_seen.clear();
    out.poses = poses;
    out.swings = swings;
    out.walkers = walkers;
    out.ragdolls = ragdolls;
    out.grown = grown;
    out.growing = growing;
    out.skinned = skinned;
    out.skinned_parts = skinned_parts;
    out.cloth = cloth;
    out.piece_poses = piece_poses;
    out.moving = moving;
    out.fallen = fallen;
    out.chopped = chopped;
    world::SceneChanges changes = scene.take_changes();
    for (world::SceneChanges* follower : {&out.for_followers, &out.for_animation}) {
        if (follower->all) continue;
        if (changes.all || follower->ids.size() + changes.ids.size() > (usize{1} << 20)) {
            follower->ids.clear();
            follower->ids.shrink_to_fit();
            follower->all = true;
        } else {
            follower->ids.insert(follower->ids.end(), changes.ids.begin(), changes.ids.end());
        }
    }
    const std::vector<world::CellCoord> ground = far != nullptr       ? far->take_changed()
                                                 : terrain != nullptr ? terrain->take_changed()
                                                                      : std::vector<world::CellCoord>{};
    std::vector<world::CellCoord> roads =
        out.roads != nullptr ? out.roads->take_changed() : std::vector<world::CellCoord>{};
    if (out.road_scars != nullptr) {
        // (Only cells there are: a scar dropped from a cell gone needs none made.)
        for (const world::CellCoord c : out.road_scars->take_changed()) {
            if (out.grid.count(c) != 0) roads.push_back(c);
        }
    }
    if (out.road_wear != nullptr) {
        for (const world::CellCoord c : out.road_wear->take_changed()) {
            if (out.grid.count(c) != 0) roads.push_back(c);
        }
    }
    // Cells whose roadside props changed: made again whole (their kits' pieces are not ground).
    const std::vector<world::CellCoord> props_changed =
        out.road_props != nullptr ? out.road_props->take_changed() : std::vector<world::CellCoord>{};
    bool started_over = false; // (everything built at once)
    if (changes.all || scene.identity() != out.scene_identity || meshes.version() != out.meshes_version) {
        out.scene_identity = scene.identity();
        out.meshes_version = meshes.version();
        out.kits = scene.kits;
        start_over(scene, terrain, far, scatter, out);
        if (scatter != nullptr) scatter->take_changed(); // all built anyway
        started_over = true;
    } else {
        // Terrain tiles whose mesh came, went or changed; all of them for a new look.
        for (const world::CellCoord c : ground) {
            out.grid[c].ground_dirty = true; // (a new cell is dirty anyway)
        }
        for (const world::CellCoord c : roads) out.grid[c].ground_dirty = true;
        // (New cells too: a prop stands where its ground is loaded, whether its tile is drawn from
        // this cell or by the far ground; a cell with nothing to draw goes again below.)
        for (const world::CellCoord c : props_changed) out.grid[c].dirty = true;
        // (Only what the ground's instances carry: the layers themselves go
        // to the renderer each frame, so dragging a layer's slider
        // rebuilds no cells.)
        const world::TerrainMaterial& look = scene.terrain.material;
        const bool layered = ground_layered(scene);
        if (!(look.base_color == out.terrain_material.base_color) || look.roughness != out.terrain_material.roughness ||
            layered != out.ground_layered) {
            for (auto& [coord, cell] : out.grid) cell.ground_dirty = cell.ground_dirty || cell.ground;
        }
        out.terrain_material = look;
        out.ground_layered = layered;
        // Entities added, removed, changed or moved to another cell.
        for (const world::EntityId id : changes.ids) {
            const world::Entity* e = scene.find_here(id);
            const auto was = out.where.find(id);
            // (A roadside prop: below. A wire come down with its pole is drawn as any rope.)
            if (world::is_guest(id) && (e != nullptr ? e->shape == world::Shape::kit : was == out.where.end() || out.props_broken.contains(id))) continue;
            if (was != out.where.end()) {
                SceneFrame::Cell& old = out.grid[was->second];
                old.dirty = true;
                if (e == nullptr || !(world::cell_of(e->transform.position) == was->second)) {
                    std::erase(old.ids, id);
                    out.where.erase(was);
                } else {
                    continue; // changed in place
                }
            }
            if (e != nullptr) {
                const world::CellCoord c = world::cell_of(e->transform.position);
                SceneFrame::Cell& now = out.grid[c];
                now.ids.push_back(id);
                now.dirty = true;
                out.where[id] = c;
            }
        }
        // Drawn somewhere else now (a pose moved, or went).
        for (const world::EntityId id : redraw) {
            const auto was = out.where.find(id);
            if (was != out.where.end()) out.grid[was->second].dirty = true;
            // (A wire come down, drawn from now on: the one it takes the place of is drawn with its pole's cell.)
            const auto waited = out.wires_waiting.find(id);
            if (waited == out.wires_waiting.end()) continue;
            if (const auto it = out.grid.find(waited->second); it != out.grid.end()) it->second.dirty = true;
            out.wires_waiting.erase(waited);
        }
        if (out.props_broken.empty()) out.wires_waiting.clear();
        // Roadside props broken since, or whole again.
        for (const std::span<const world::EntityId> ids : {std::span<const world::EntityId>(changes.ids), std::span<const world::EntityId>(redraw), std::span<const world::EntityId>(moved)}) {
            for (const world::EntityId id : ids) {
                if (world::is_guest(id)) mind_prop(scene, id, out);
            }
        }
        // Drawn somewhere else now, and nothing else about them changed:
        // moved in place where they can be.
        for (const world::EntityId id : moved) {
            const auto was = out.where.find(id);
            if (was != out.where.end()) {
                SceneFrame::Cell& c = out.grid[was->second];
                if (!c.dirty) c.moved.push_back(id);
            }
        }
        // Fallen trees moved, came or went.
        for (const world::CellCoord c : redraw_cells) {
            const auto it = out.grid.find(c);
            if (it != out.grid.end() && it->second.scattered) it->second.fallen_dirty = true;
        }
        // Scatter placements changed.
        if (scatter != nullptr) {
            for (const world::CellCoord c : scatter->take_changed()) out.grid[c].dirty = true;
        }
        // Kits changed: the cells placing them (entities or scatter items).
        const std::vector<std::string> kits = changed_kits(out.kits, scene.kits);
        if (!kits.empty()) {
            out.kits = scene.kits;
            const auto scatters = [&](world::CellCoord coord) {
                const ScatterPlacer::Cell* placed = scatter == nullptr ? nullptr : scatter->find(coord);
                if (placed == nullptr) return false;
                for (const world::ScatterLayer& l : *placed->layers) {
                    for (const world::ScatterItem& i : l.items) {
                        if (i.shape == world::Shape::kit && std::find(kits.begin(), kits.end(), i.kit) != kits.end()) {
                            return true;
                        }
                    }
                }
                return false;
            };
            if (out.road_props != nullptr && out.road_props->uses(kits)) {
                // (Cells not in the grid too: one whose kit was missing drew nothing and went.)
                out.road_props->each_cell([&](world::CellCoord c) {
                    if (out.road_props->uses(c, kits)) out.grid[c].dirty = true;
                });
            }
            for (auto& [coord, cell] : out.grid) {
                cell.dirty = cell.dirty || (cell.scattered && scatters(coord));
                for (usize i = 0; i < cell.ids.size() && !cell.dirty; ++i) {
                    const world::Entity* e = scene.find_here(cell.ids[i]);
                    cell.dirty = e != nullptr && e->shape == world::Shape::kit &&
                                 std::find(kits.begin(), kits.end(), e->kit) != kits.end();
                }
            }
        }
    }
    // Room ahead for scatter (it holds up to max_instances), reserved once
    // when the first placements come: growing the list doubling as cells
    // come in would copy it all in one frame, again and again.
    if (scatter != nullptr && scatter->instances() > 0 && out.scatter_room == 0) {
        out.scatter_room = out.instances.size() + scatter->max_instances + scatter->max_instances / 4;
        out.instances.reserve(out.scatter_room);
    }
    // Rebuild what changed.
    bool layout = out.order.empty();
    bool compact = false;
    std::vector<world::CellCoord>& rebuilt = out.rebuilt;
    rebuilt.clear();
    u32 fallen_rebuilds = 0;
    const u32 turns = std::min(std::exchange(out.fallen_turns, 0u), out.fallen_rebuilds_per_frame);
    std::vector<std::pair<u32, world::CellCoord>> fallen_waiting;
    usize rebuilt_instances = 0;
    out.cells_waiting = 0;
    for (auto it = out.grid.begin(); it != out.grid.end();) {
        SceneFrame::Cell& cell = it->second;
        bool in_place = false; // one change in place a frame (the renderer is told of one range)
        if (!cell.dirty && cell.ground_dirty) {
            // Only the ground: in place if it can be, else the whole cell.
            bool lost = false;
            cell.dirty = !rebuild_ground(scene, terrain, far, it->first, out, cell, lost);
            compact = compact || lost;
            in_place = !cell.dirty;
        }
        if (!cell.dirty && cell.fallen_dirty) {
            // Only fallen trees moved: in place if it can be, else the whole
            // cell (so many a frame; the rest stay waiting).
            bool lost = false;
            const u64 was = cell.version;
            if (in_place || !rebuild_fallen(scene, renderer, meshes, scatter, it->first, out, cell, lost)) {
                // (A wood going down over many frames changes the same cells each: without turns the first few
                // in the grid would take every frame, and the others' trees stand till all is over.)
                const bool turn = std::exchange(cell.fallen_turn, false);
                if (turn || fallen_rebuilds + turns < out.fallen_rebuilds_per_frame) {
                    cell.dirty = true;
                    fallen_rebuilds += turn ? 0u : 1u;
                } else {
                    ++cell.fallen_waits;
                    fallen_waiting.push_back({cell.fallen_waits, it->first});
                }
            } else {
                in_place = cell.version != was; // (the trees drawn as they were: no new version to add a move to)
            }
            compact = compact || lost;
        }
        if (!cell.dirty && !cell.moved.empty()) {
            // Only where things are drawn: in place if it can be, else the
            // whole cell.
            cell.dirty = !rebuild_moved(scene, meshes, out, cell, in_place);
        }
        // (Never one about to go: its instances' looks are counted off as it is rebuilt empty.)
        const bool going = cell.ids.empty() && !cell.ground && !cell.scattered;
        if (cell.dirty && !started_over && !going && rebuilt_instances >= out.rebuild_instances_per_frame &&
            cell.waits < SceneFrame::k_cell_most_waits) {
            ++cell.waits; // (as it was until its turn)
            ++out.cells_waiting;
        } else if (cell.dirty) {
            const bool fresh = cell.version == 0; // not laid out yet, even with no instances
            compact = !rebuild(scene, renderer, meshes, terrain, far, scatter, it->first, out, cell) || compact;
            layout = layout || fresh;
            rebuilt.push_back(it->first);
            rebuilt_instances += cell.instances.size();
            cell.waits = 0;
            cell.fallen_waits = 0;
        }
        if (cell.ids.empty() && !cell.ground && !cell.scattered && !cell.propped) {
            layout = true;
            if (cell.placed) release(out, cell.first, cell.capacity);
            it = out.grid.erase(it);
        } else {
            ++it;
        }
    }
    if (!fallen_waiting.empty()) {
        const usize next = std::min<usize>(fallen_waiting.size(), out.fallen_rebuilds_per_frame);
        std::partial_sort(fallen_waiting.begin(), fallen_waiting.begin() + static_cast<std::ptrdiff_t>(next), fallen_waiting.end(),
                          [](const auto& a, const auto& b) {
                              return std::tie(b.first, a.second.x, a.second.z) < std::tie(a.first, b.second.x, b.second.z);
                          });
        for (usize k = 0; k < next; ++k) out.grid.at(fallen_waiting[k].second).fallen_turn = true;
        out.fallen_turns = static_cast<u32>(next);
    }
    // The figures, in their own cells.
    bool figures_lost = false;
    bool figures_materials = false;
    follow_figures(figures, renderer, meshes, out, figures_lost, figures_materials);
    compact = compact || figures_lost;
    // Unused entries linger (a cell streaming out must not rebuild every
    // cell): the table is made again once they outnumber the used ones and
    // compact_unused_over.
    if (compact) {
        usize unused = 0;
        for (const u32 u : out.users) unused += u == 0 ? 1 : 0;
        compact = unused > out.compact_unused_over && unused > out.users.size() - unused;
    }
    // Skin looks full while an unused material holds one: made again, so
    // the skin drawn as plain gets its look (a few thousand materials at
    // most, only while some skin is refused).
    if (!compact && out.skin_refused) {
        // Only when that frees a look: one no used material shares.
        std::array<bool, render::k_max_skin_looks> used{};
        std::array<bool, render::k_max_skin_looks> held{};
        for (usize i = 0; i < out.users.size(); ++i) {
            const u32 look = out.material_kind[i].skin_look;
            if (look < render::k_max_skin_looks) (out.users[i] != 0 ? used : held)[look] = true;
        }
        for (usize l = 0; l < held.size() && !compact; ++l) compact = held[l] && !used[l];
        // (Kept asking while any skin is refused: a look frees when its
        // last user goes; after the table is made again it asks afresh.)
    }
    if (!compact && out.eye_refused) { // eyes, the same
        std::array<bool, render::k_max_eye_looks> used{};
        std::array<bool, render::k_max_eye_looks> held{};
        for (usize i = 0; i < out.users.size(); ++i) {
            const u32 look = out.material_kind[i].eye_look;
            if (look < render::k_max_eye_looks) (out.users[i] != 0 ? used : held)[look] = true;
        }
        for (usize l = 0; l < held.size() && !compact; ++l) compact = held[l] && !used[l];
    }
    if (!compact && out.hair_cards_refused) { // hair cards, the same
        std::array<bool, render::k_max_hair_card_looks> used{};
        std::array<bool, render::k_max_hair_card_looks> held{};
        for (usize i = 0; i < out.users.size(); ++i) {
            const u32 look = out.material_kind[i].hair_card_look;
            if (look < render::k_max_hair_card_looks) (out.users[i] != 0 ? used : held)[look] = true;
        }
        for (usize l = 0; l < held.size() && !compact; ++l) compact = held[l] && !used[l];
    }
    if (compact) {
        start_over(scene, terrain, far, scatter, out);
        out.cells_rebuilt = 0; // counted once, by the full rebuild
        for (auto it = out.grid.begin(); it != out.grid.end();) {
            rebuild(scene, renderer, meshes, terrain, far, scatter, it->first, out, it->second);
            if (it->second.ids.empty() && !it->second.ground && !it->second.scattered && !it->second.propped) {
                it = out.grid.erase(it); // a tile gone since its mesh was built
            } else {
                ++it;
            }
        }
        layout = true;
        follow_figures(figures, renderer, meshes, out, figures_lost, figures_materials);
    }
    if (layout) {
        out.order.clear();
        out.order.reserve(out.grid.size());
        for (const auto& [coord, cell] : out.grid) {
            out.order.push_back(coord);
        }
        std::sort(out.order.begin(), out.order.end(), [](const world::CellCoord& a, const world::CellCoord& b) {
            return a.z != b.z ? a.z < b.z : a.x < b.x;
        });
    }
    out.poses = nullptr; // the cells are built
    out.swings = nullptr;
    out.walkers = nullptr;
    out.ragdolls = nullptr;
    out.grown = nullptr;
    out.growing = nullptr;
    out.piece_poses = nullptr;
    out.moving = nullptr;
    out.skinned = nullptr;
    out.skinned_parts = nullptr;
    out.cloth = nullptr;
    out.ropes = nullptr;
    out.fallen = nullptr;
    out.chopped = nullptr;
    const bool foliage_materials = dense_foliage(scene, renderer, meshes, out);
    const bool layer_textures = terrain_layers(scene, out) || foliage_materials;
    // The textures drawn materials use, when that may have changed: the
    // rest leave the GPU after a while.
    if (out.textures != nullptr && (!rebuilt.empty() || compact || layer_textures || figures_materials)) {
        std::vector<u32>& used = out.scratch;
        used.clear();
        for (usize i = 0; i < out.materials.size(); ++i) {
            if (out.users[i] == 0) continue;
            for (const u32 ref : out.material_textures[i]) {
                if (ref != TextureLibrary::k_no_ref) used.push_back(ref);
            }
            const u32 look = out.material_kind[i].skin_look;
            if (look < out.skin_detail.size() && out.skin_detail[look] != TextureLibrary::k_no_ref) {
                used.push_back(out.skin_detail[look]);
            }
            if (look < out.skin_displacement.size() && out.skin_displacement[look] != TextureLibrary::k_no_ref) {
                used.push_back(out.skin_displacement[look]);
            }
            if (look < out.skin_transmission.size() && out.skin_transmission[look] != TextureLibrary::k_no_ref) {
                used.push_back(out.skin_transmission[look]);
            }
            if (look < out.skin_masks.size() && out.skin_masks[look] != TextureLibrary::k_no_ref) used.push_back(out.skin_masks[look]);
            const u32 hair = out.material_kind[i].hair_card_look;
            if (hair < out.hair_card_maps.size()) {
                for (const u32 ref : out.hair_card_maps[hair]) {
                    if (ref != TextureLibrary::k_no_ref) used.push_back(ref);
                }
            }
        }
        for (const SceneFrame::Face& face : out.faces) {
            if (face.entity == 0) continue;
            for (const u32 ref : face.maps) {
                if (ref != TextureLibrary::k_no_ref) used.push_back(ref);
            }
        }
        for (const std::array<u32, 4>& refs : out.terrain_layer_textures) {
            for (const u32 ref : refs) {
                if (ref != TextureLibrary::k_no_ref) used.push_back(ref);
            }
        }
        for (const auto& [coord, cell] : out.grid) { // image decals' (theirs are refs in the cells)
            for (const render::Decal& d : cell.decals) {
                if (d.shape != render::DecalShape::image) continue;
                for (const u32 ref : {d.color_map, d.normal_map, d.roughness_map, d.height_map}) {
                    if (ref != TextureLibrary::k_no_ref) used.push_back(ref);
                }
            }
        }
        out.textures->set_used(used);
    }
    // Only materials in use are two-sided or cut out for the renderer (one
    // lingering unused would keep its kind's raster pass on; a few thousand
    // at most).
    for (usize i = 0; i < out.materials.size(); ++i) {
        const bool used = out.users[i] > 0;
        out.materials[i].two_sided = used && out.material_kind[i].two_sided;
        // (one left out of shadows makes shadow passes read every caster's material)
        out.materials[i].casts_shadow = !used || out.material_kind[i].casts_shadow;
        // (nor is one cut out whose map, now here, has no texel under its cutoff: files often
        // mark solid surfaces as blended, and a cut-out gives up early depth)
        const bool holes = out.materials[i].base_color_texture == render::k_no_texture || out.materials[i].coverage < 1.0f;
        out.materials[i].alpha_cutoff = used && holes ? out.material_kind[i].alpha_cutoff : 0.0f;
        // (and skin: one lingering would keep skin's pass running)
        out.materials[i].skin_look = used ? out.material_kind[i].skin_look : render::k_no_skin_look;
        out.materials[i].eye_look = used ? out.material_kind[i].eye_look : render::k_no_eye_look;
        out.materials[i].hair_card_look = used ? out.material_kind[i].hair_card_look : render::k_no_hair_card_look;
        out.materials[i].glass = used && out.material_kind[i].glass;
    }
    // Textures that came (or changed) since: every material asking for them
    // draws them from now on.
    if (out.textures != nullptr && out.textures->version() != out.textures_version) {
        out.textures_version = out.textures->version();
        for (usize i = 0; i < out.materials.size(); ++i) {
            set_textures(out.materials[i], out.material_textures[i], *out.textures, out.material_kind[i].alpha_cutoff,
                         out.material_kind[i].road_dry, out.material_kind[i].glass, out.material_kind[i].road_image, out.material_kind[i].base_color);
        }
        for (usize i = 0; i < out.skin_looks.size(); ++i) {
            out.skin_looks[i].detail_normal = out.textures->id(out.skin_detail[i]);
            out.skin_looks[i].displacement = out.textures->id(out.skin_displacement[i]);
            out.skin_looks[i].transmission_map = out.textures->id(out.skin_transmission[i]);
            out.skin_looks[i].masks = out.textures->id(out.skin_masks[i]);
        }
        for (usize i = 0; i < out.hair_card_looks.size(); ++i) {
            out.hair_card_looks[i].flow_map = out.textures->id(out.hair_card_maps[i][0]);
            out.hair_card_looks[i].root_map = out.textures->id(out.hair_card_maps[i][1]);
            out.hair_card_looks[i].id_map = out.textures->id(out.hair_card_maps[i][2]);
            out.hair_card_looks[i].shine_mask = out.textures->id(out.hair_card_maps[i][3]);
        }
    }
    if (!layout && out.cells_rebuilt == 0) {
        return; // as last frame
    }
    // Each cell keeps its place in the instance list (with room to grow),
    // so cells coming, going or changing leave the others where they are:
    // a cell that outgrows its place moves, and one that goes leaves a
    // hole (instances that draw nothing) for later cells to fill.
    bool all = (out.instances.empty() && out.free.empty()) || out.grid.empty(); // nothing to keep
    if (!all) {
        for (const world::CellCoord coord : rebuilt) {
            const auto it = out.grid.find(coord);
            if (it != out.grid.end()) place(out, it->second);
        }
        for (const u32 c : out.figure_rebuilt) place_figures(out, out.figure_cells[c]);
        // Too much of the list is holes no cell has: laid out afresh, end
        // to end (each cell's own room to grow is not counted: it is at
        // most a quarter of it, and four).
        usize holes = 0;
        for (const auto& [first, block] : out.free) holes += block.count;
        all = holes > std::max(out.holes_allowed, out.instances.size() / 2) ||
              // holes push cells past what is drawn, and without them none would be
              (out.instances.size() > render::k_max_instances &&
               out.instances.size() - holes <= render::k_max_instances);
    }
    if (all) {
        out.instances.clear();
        out.free.clear();
        out.pieces.clear();
        for (const world::CellCoord coord : out.order) {
            SceneFrame::Cell& cell = out.grid.at(coord);
            cell.placed = false;
            place(out, cell);
        }
        for (SceneFrame::Cell& cell : out.figure_cells) {
            cell.placed = false;
            cell.capacity = 0;
            place_figures(out, cell);
        }
    }
    out.cells.clear();
    for (const SceneFrame::Cell& f : out.figure_cells) {
        if (f.capacity > 0) out.cells.push_back({f.first, f.capacity, f.version});
    }
    for (const auto& [coord, cell] : out.grid) {
        render::CellRange range{cell.first, cell.capacity, cell.version}; // empty ones too (decals only)
        if (cell.prev_version != 0) {
            // Changed from prev_version in its ground alone.
            range.prev_version = cell.prev_version;
            range.changed_first = cell.changed_first;
            range.changed_count = cell.changed_count;
        }
        out.cells.push_back(range);
    }
    for (const auto& [first, piece] : out.pieces) {
        out.cells.push_back({first, piece.count, piece.version});
    }
    std::sort(out.cells.begin(), out.cells.end(),
              [](const render::CellRange& a, const render::CellRange& b) {
                  return a.first != b.first ? a.first < b.first : a.count < b.count;
              });
    out.decals.clear();
    out.lights.clear();
    out.reflectors.clear();
    for (const world::CellCoord coord : out.order) {
        const SceneFrame::Cell& cell = out.grid.at(coord);
        const usize first_decal = out.decals.size();
        out.decals.insert(out.decals.end(), cell.decals.begin(), cell.decals.end());
        for (usize k = first_decal; k < out.decals.size(); ++k) { // an image's refs to this frame's ids
            render::Decal& d = out.decals[k];
            if (d.shape != render::DecalShape::image) continue;
            for (render::TextureId* map : {&d.color_map, &d.normal_map, &d.roughness_map, &d.height_map}) {
                *map = out.textures != nullptr ? out.textures->id(*map) : render::k_no_texture;
            }
        }
        out.lights.insert(out.lights.end(), cell.lights.begin(), cell.lights.end());
        out.reflectors.insert(out.reflectors.end(), cell.reflectors.begin(), cell.reflectors.end());
    }
}

float darkness_out(float sun_elevation_degrees, float cloud_cover) {
    const float cover = std::isfinite(cloud_cover) ? std::clamp(cloud_cover, 0.0f, 1.0f) : 0.0f;
    const float sun = std::isfinite(sun_elevation_degrees) ? sun_elevation_degrees : 90.0f;
    return 3.0f + 9.0f * cover * cover * cover - sun; // (an overcast sky at dusk: lamps come on well before sunset)
}

std::span<const render::LocalLight> lit_at_night(SceneFrame& frame, float darkness, double seconds) {
    // Degrees of sun over which they come up to their whole light, all together (as a street's do),
    // so each and the glow of what carries it (a material the lamps of one kit share) keep step.
    constexpr float k_warm = 0.6f;
    const float share = std::clamp(darkness / k_warm, 0.0f, 1.0f);
    for (const SceneFrame::MovingGlow& g : frame.moving_glows) {
        if (g.material >= frame.materials.size()) continue;
        // (What blinks never goes wholly out: the renderer keeps what glows listed, and a list that
        // changed at each blink would be made again each time. A thousandth is not seen.)
        constexpr float k_least = 1.0f / 1024.0f;
        const float now = g.motion == world::GlowMotion::steady ? 1.0f : std::max(world::glow_share(g.motion, g.dip, g.speed, seconds, g.phase), k_least);
        frame.materials[g.material].emissive = g.emissive * ((g.at_night ? share : 1.0f) * now);
    }
    if (!frame.moving_glows.empty()) {
        for (render::Decal& d : frame.decals) {
            if (d.glow_from != 0 && d.glow_from <= frame.materials.size()) d.emissive = frame.materials[d.glow_from - 1].emissive;
        }
    }
    const auto night = [](const render::LocalLight& l) { return l.mark == SceneFrame::k_night_lamp; };
    if (share >= 1.0f || std::none_of(frame.lights.begin(), frame.lights.end(), night)) return frame.lights;
    // (The scene's own lights stay as they are: they are gathered again only when something changes.)
    frame.lit_lights.clear();
    for (const render::LocalLight& l : frame.lights) {
        if (!night(l)) {
            frame.lit_lights.push_back(l);
        } else if (share > 0.0f) {
            frame.lit_lights.push_back(l);
            frame.lit_lights.back().intensity *= share;
        }
    }
    return frame.lit_lights;
}

render::Lighting scene_lighting(const world::Lighting& l, std::optional<float> daylight) {
    render::Lighting out;
    out.sun_direction = world::sun_direction(l);
    // Below the horizon the sun stops lighting (night); ambient remains
    // (with a clock's daylight, as much as the moon and stars give).
    const float sun = l.sun_intensity * world::sun_share(l.sun_elevation_degrees);
    const float day = daylight && std::isfinite(*daylight) ? std::clamp(*daylight, 0.0f, 1.0f) : 1.0f;
    out.sun_light = l.sun_color * sun;
    out.sky_light = l.sky_color * (l.ambient_intensity * day);
    out.ground_light = l.ground_color * (l.ambient_intensity * day);
    out.background = l.sky_color * day;
    out.exposure = l.exposure;
    return out;
}

static_assert(world::k_paint_channels == render::k_terrain_paint_channels);

TerrainPaintSync::~TerrainPaintSync() { m_jobs.wait(m_done); }

world::Terrain::Paint TerrainPaintSync::tile_paint(const world::Terrain::Paint* own, u32 samples, double x0, double z0,
                                                  double spacing, std::span<const world::SurfacedPath> paths,
                                                  std::span<const world::PathRun> runs) {
    world::Terrain::Paint out = own != nullptr ? *own : world::Terrain::Paint{};
    if (runs.empty() || samples == 0) return out;
    const usize count = usize{samples} * samples;
    std::vector<float> cover;
    std::vector<world::PathRun> of_layer;
    // Layer by layer, lowest first (most paths share one): each raised to its paths' cover, the
    // painted layers over it lowered by as much, so the trail shows over them.
    for (u32 layer = 1; layer <= world::k_paintable_layers; ++layer) {
        of_layer.clear();
        for (const world::PathRun& r : runs) {
            if (r.path < paths.size() && paths[r.path].layer == layer) of_layer.push_back(r);
        }
        if (of_layer.empty()) continue;
        cover.assign(count, 0.0f);
        world::path_cover_runs(paths, of_layer, x0, z0, spacing, samples, cover);
        for (usize k = 0; k < count; ++k) {
            const float c = cover[k];
            if (!(c > 0.0f)) continue;
            if (out.empty()) out.assign(count * world::k_paint_channels, 0);
            u8* w = out.data() + k * world::k_paint_channels;
            w[layer - 1] = std::max(w[layer - 1], static_cast<u8>(std::lround(c * 255.0f)));
            for (u32 above = layer; above < world::k_paintable_layers; ++above) {
                w[above] = static_cast<u8>(std::lround(static_cast<float>(w[above]) * (1.0f - c)));
            }
        }
    }
    return out;
}

void TerrainPaintSync::take_made(render::Renderer& renderer) {
    if (m_job == nullptr || !m_done.done()) return;
    const std::shared_ptr<Job> job = std::move(m_job);
    m_job = nullptr;
    for (usize k = 0; k < job->tiles.size(); ++k) {
        const auto it = m_waiting.find(job->tiles[k]);
        if (it == m_waiting.end() || it->second != job->counts[k]) continue; // (marked again since: painted again)
        m_waiting.erase(it);
        renderer.set_terrain_paint(job->tiles[k].x, job->tiles[k].z, std::move(job->paint[k]));
        ++m_sent;
    }
}

void TerrainPaintSync::start(const world::Terrain& terrain) {
    if (m_waiting.empty()) return;
    auto job = std::make_shared<Job>();
    job->paths = m_paths;
    job->samples = m_samples;
    job->tile_size = m_tile_size;
    job->spacing = terrain.spacing();
    std::vector<world::CellCoord> gone;
    for (const auto& [c, count] : m_waiting) {
        if (job->tiles.size() >= k_batch) break;
        const auto t = m_tiles.find(c);
        if (terrain.find(c) == nullptr || t == m_tiles.end()) {
            gone.push_back(c); // (no ground, or no path now: the terrain's paint alone, at once)
            continue;
        }
        const world::Terrain::Paint* own = terrain.paint(c);
        job->tiles.push_back(c);
        job->counts.push_back(count);
        job->runs.push_back(t->second.runs);
        job->paint.push_back(own != nullptr ? *own : world::Terrain::Paint{});
        job->own.push_back(own != nullptr ? 1 : 0);
    }
    for (const world::CellCoord c : gone) {
        m_waiting.erase(c);
        queue(c); // (with the other tiles of no path: a share an update)
    }
    if (job->tiles.empty()) return;
    m_job = job;
    m_jobs.submit(m_done, [job] {
        for (usize k = 0; k < job->tiles.size(); ++k) {
            const world::CellCoord c = job->tiles[k];
            const world::Terrain::Paint own = std::move(job->paint[k]);
            job->paint[k] = tile_paint(job->own[k] != 0 ? &own : nullptr, job->samples, c.x * job->tile_size,
                                       c.z * job->tile_size, job->spacing, *job->paths, job->runs[k]);
        }
    });
}

void TerrainPaintSync::update(world::Terrain& terrain, const world::GroundRecipe& recipe, render::Renderer& renderer) {
    m_sent = 0;
    world::TerrainChanges changes = terrain.take_paint_changes();
    const bool grid = terrain.tile_size() != m_tile_size || terrain.samples() != m_samples;
    const bool fresh = terrain.identity() != m_identity || grid;
    if (fresh) {
        m_identity = terrain.identity();
        changes.all = true;
    }
    if (grid) {
        m_tile_size = terrain.tile_size();
        m_samples = terrain.samples();
        renderer.set_terrain_paint_grid(m_tile_size, m_samples); // drops what it had
    }
    take_made(renderer);
    // The painted trails and roads (cheap each frame when they are as they were: nothing allocated).
    usize k = 0;
    bool same = true;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!s.enabled || s.kind != world::RecipeStepKind::path || s.surface == world::PathSurface::plain ||
            s.path.size() < 2 || s.layer == 0) {
            continue;
        }
        const std::vector<world::SurfacedPath>& had = *m_paths;
        if (k >= had.size() || had[k].surface != s.surface || had[k].layer != s.layer || had[k].edge != s.edge ||
            had[k].points != s.path) {
            same = false;
            break;
        }
        ++k;
    }
    same = same && k == m_paths->size();
    if (!same || grid) {
        auto all = std::make_shared<std::vector<world::SurfacedPath>>(*m_paths); // (the makers hold the old list)
        const world::PathsChange change = world::follow_surfaced_paths(*all, recipe, true);
        m_paths = std::move(all);
        if (grid) {
            for (const auto& [c, t] : m_tiles) mark(c); // (the old tiles' paint went with the grid)
            m_tiles = m_tile_size > 0.0 ? world::path_tiles(*m_paths, m_tile_size) : world::PathTiles{};
            for (const auto& [c, t] : m_tiles) mark(c);
        } else {
            for (const world::CellCoord c : world::follow_path_tiles(m_tiles, *m_paths, change, m_tile_size)) mark(c);
        }
        m_present.clear();
        m_edits = ~u64{0};
    }
    // Ground come or gone under a path: those tiles again.
    if (terrain.edits() != m_edits) {
        m_edits = terrain.edits();
        for (const auto& [c, t] : m_tiles) {
            const bool here = terrain.find(c) != nullptr;
            const auto [it, added] = m_present.try_emplace(c, here);
            if (!added && it->second != here) {
                it->second = here;
                mark(c);
            }
        }
    }
    // Tiles a path reaches are painted on the worker; the rest wait their turn here.
    const auto changed = [&](world::CellCoord c) {
        if (m_tiles.contains(c)) {
            mark(c);
        } else {
            queue(c);
        }
    };
    if (changes.all) {
        renderer.clear_terrain_paint();
        m_to_send.clear();
        m_to_send_set.clear();
        for (const auto& [cell, paint] : terrain.paints()) changed(cell);
        for (const auto& [cell, t] : m_tiles) mark(cell);
    } else {
        for (const world::CellCoord c : changes.tiles) changed(c);
    }
    usize bytes = 0;
    while (!m_to_send.empty()) {
        const world::CellCoord c = m_to_send.front();
        const world::Terrain::Paint* p = terrain.find(c) != nullptr ? terrain.paint(c) : nullptr;
        const usize cost = p != nullptr && !p->empty() ? p->size() : usize{m_samples} * m_samples * world::k_paint_channels / 16;
        if (bytes > 0 && bytes + cost > send_bytes) break; // at least one an update
        m_to_send.pop_front();
        m_to_send_set.erase(c);
        bytes += cost;
        if (m_tiles.contains(c) && terrain.find(c) != nullptr) {
            mark(c); // a path reaches it since: the worker's (which hands back only tiles with no ground)
            continue;
        }
        if (p != nullptr && !p->empty()) {
            renderer.copy_terrain_paint(c.x, c.z, *p);
        } else {
            renderer.set_terrain_paint(c.x, c.z, {});
        }
        ++m_sent;
    }
    if (m_job == nullptr) start(terrain);
}

void TerrainPaintSync::finish(world::Terrain& terrain, const world::GroundRecipe& recipe, render::Renderer& renderer) {
    usize sent = 0;
    for (;;) {
        update(terrain, recipe, renderer);
        sent += m_sent;
        if (m_job == nullptr && m_waiting.empty() && m_to_send.empty()) break;
        if (m_job != nullptr) m_jobs.wait(m_done);
    }
    m_sent = sent;
}

// (The crush texels as world::CrushMap keeps them are what the GPU reads.)
static_assert(world::k_crush_side == render::k_foliage_crush_side);
static_assert(world::k_crush_ticks == render::k_foliage_crush_ticks);
static_assert(static_cast<u32>(world::k_stand_seconds / world::k_crush_tick + 0.5f) == render::k_foliage_stand_ticks);
static_assert(world::k_max_dense_scatter_kinds == render::k_max_foliage_kinds);
static_assert(world::k_max_dense_reach == render::k_max_foliage_reach);
static_assert(world::k_dense_mask_side == render::k_foliage_mask_side);
static_assert(world::k_max_dense_masks <= render::k_max_foliage_kinds);

void FoliageGroundSync::drop(render::Renderer& renderer) {
    if (!m_heights.empty() || !m_crush.empty()) renderer.clear_foliage_ground();
    m_heights.clear();
    m_crush.clear();
}

void FoliageGroundSync::update(const world::Terrain& terrain, const world::CrushMap& crush,
                               std::span<const world::CellCoord> crushed, const DVec3& around, double reach,
                               render::Renderer& renderer, bool foliage) {
    m_sent = 0;
    reach = std::min(reach, static_cast<double>(render::k_max_foliage_reach));
    if (!(reach > 0.0) || terrain.empty() || !std::isfinite(around.x) || !std::isfinite(around.z)) {
        drop(renderer);
        return;
    }
    if (terrain.identity() != m_identity || terrain.tile_size() != m_tile_size || terrain.samples() != m_samples) {
        drop(renderer);
        m_identity = terrain.identity();
        m_tile_size = terrain.tile_size();
        m_samples = terrain.samples();
        renderer.set_foliage_ground_grid(m_tile_size, m_samples); // drops what it had
    }
    const double size = m_tile_size;
    const bool crushes = foliage && size == world::k_cell_size;
    const bool crush_starts = crushes && !m_crushes; // (foliage come since: every tile it has not been sent)
    m_crushes = crushes;
    const auto span = [&](double margin, double v, i64& lo, i64& hi) {
        lo = static_cast<i64>(std::floor((v - reach - margin) / size));
        hi = static_cast<i64>(std::floor((v + reach + margin) / size));
    };
    // Kept: within two tiles past the reach (so walking a tile's edge does not send it again and again).
    i64 kx0 = 0, kx1 = 0, kz0 = 0, kz1 = 0;
    span(2.0 * size, around.x, kx0, kx1);
    span(2.0 * size, around.z, kz0, kz1);
    const auto kept = [&](world::CellCoord c) { return c.x >= kx0 && c.x <= kx1 && c.z >= kz0 && c.z <= kz1; };
    for (auto it = m_heights.begin(); it != m_heights.end();) {
        if (kept(it->first)) {
            ++it;
            continue;
        }
        renderer.set_foliage_heights(it->first.x, it->first.z, {});
        it = m_heights.erase(it);
    }
    for (auto it = m_crush.begin(); it != m_crush.end();) {
        if (kept(*it)) {
            ++it;
            continue;
        }
        renderer.set_foliage_crush(it->x, it->z, {});
        it = m_crush.erase(it);
    }
    // Wanted: every tile a point within the reach stands on, and the one past it (a tile's last
    // samples blend into the next's first).
    const auto send_crush = [&](world::CellCoord c) {
        const world::CrushTile* t = crush.find(c);
        if (t != nullptr) {
            if (renderer.set_foliage_crush(c.x, c.z, t->texels)) {
                m_crush.insert(c);
                ++m_sent;
            }
        } else if (m_crush.erase(c) > 0) {
            renderer.set_foliage_crush(c.x, c.z, {});
            ++m_sent;
        }
    };
    i64 x0 = 0, x1 = 0, z0 = 0, z1 = 0;
    span(size, around.x, x0, x1);
    span(size, around.z, z0, z1);
    // (At most k_max_dense_reach plus a tile each way: a few hundred tiles to look at.)
    for (i64 z = z0; z <= z1; ++z) {
        for (i64 x = x0; x <= x1; ++x) {
            const world::CellCoord c{static_cast<i32>(x), static_cast<i32>(z)};
            const u64 version = terrain.version(c);
            const auto had = m_heights.find(c);
            if (version == 0) {
                if (had != m_heights.end()) {
                    renderer.set_foliage_heights(c.x, c.z, {});
                    m_heights.erase(had);
                    ++m_sent;
                }
                if (m_crush.erase(c) > 0) { // (sent again with its heights, should they come back)
                    renderer.set_foliage_crush(c.x, c.z, {});
                    ++m_sent;
                }
                continue;
            }
            if (had != m_heights.end() && had->second == version) continue;
            const world::Terrain::Heights* h = terrain.find(c);
            if (h == nullptr || !renderer.set_foliage_heights(c.x, c.z, *h)) continue;
            const bool fresh = had == m_heights.end();
            m_heights[c] = version;
            ++m_sent;
            if (fresh && crushes && crush.find(c) != nullptr) send_crush(c); // (come into the window crushed)
        }
    }
    if (!crushes) return;
    if (crush_starts) {
        for (const auto& [c, version] : m_heights) {
            if (m_crush.contains(c) || crush.find(c) != nullptr) send_crush(c);
        }
        return;
    }
    for (const world::CellCoord c : crushed) {
        if (m_heights.contains(c)) send_crush(c); // (the rest: sent when they come into the window)
    }
}

u32 scattered_copy_seed(const DVec3& standing) { return copy_seed(standing); }

} // namespace giant::editor
