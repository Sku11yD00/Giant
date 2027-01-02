#include "mesh_library.h"

#include "blockout.h"
#include "model_mesh.h"

#include "broken_images.h"
#include "giant/geometry/roughen.h"

#include "texture_library.h"

#include "cc_character.h"
#include "live_snapshot.h"

#include "giant/anim/motion.h"
#include "giant/core/jobs.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/thread_time.h"
#include "giant/geometry/assembly.h"
#include "giant/geometry/breakable.h"
#include "giant/geometry/chop.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/fbx.h"
#include "giant/geometry/gltf.h"
#include "giant/geometry/tree.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstddef>
#include <cstdio>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <numeric>
#include <mutex>
#include <new>
#include <span>
#include <sstream>
#include <string>
#include <system_error>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

void MeshLibrary::report_live(LiveReport& report) const {
    report.container("meshes", m_meshes);
    report.add_by_design("meshes resting", m_resting);
    report.cache("mesh paths", m_by_path); // (every spelling asked for, kept)
    report.container("animation lists", m_animations);
    report.cache("animation files kept", m_animation_files); // (for the session, by design)
    report.cache("animation files tried", m_tried);
}

namespace {

std::filesystem::path from_utf8(std::string_view path) {
    return std::filesystem::path(std::u8string(path.begin(), path.end()));
}

std::string to_utf8(const std::filesystem::path& path) {
    const std::u8string s = path.generic_u8string();
    return std::string(s.begin(), s.end());
}

// An image a material uses, as a map names it: "<mesh>#image<N>" for one
// inside the file (the texture cooker reads it from there), else the file
// beside it, relative to where the mesh's path is relative to. "" (with a
// warning) if it is missing or too long a path.
bool is_gltf_path(std::string_view path) {
    const auto ends = [path](std::string_view tail) {
        if (path.size() < tail.size()) return false;
        for (usize i = 0; i < tail.size(); ++i) {
            const char c = path[path.size() - tail.size() + i];
            if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != tail[i]) return false;
        }
        return true;
    };
    return ends(".glb") || ends(".gltf");
}

std::string image_path(const geometry::ImportedImage& image, const std::string& mesh_path,
                       std::vector<std::string>& warnings) {
    if (image.empty()) return {};
    std::string path;
    if (image.embedded >= 0) {
        path = mesh_path + "#image" + std::to_string(image.embedded);
    } else if (image.path.starts_with(TextureLibrary::k_built_in_prefix)) {
        return image.path; // (one the editor makes)
    } else {
        const std::filesystem::path folder = from_utf8(mesh_path).parent_path();
        path = MeshLibrary::normalize(to_utf8(folder / from_utf8(image.path)));
        std::error_code ec;
        if (!std::filesystem::is_regular_file(from_utf8(path), ec)) {
            warnings.push_back("the image " + path + " it names is missing; that map was left out");
            return {};
        }
    }
    if (path.size() > world::k_max_mesh_path_bytes) {
        warnings.push_back("an image path over " + std::to_string(world::k_max_mesh_path_bytes) +
                           " bytes was left out");
        return {};
    }
    return path;
}

// A material named as hair on cards (or the lashes, brows and beards made
// the same way): one of its name's words (parted where it is not a letter
// and where a capital follows a small letter; any case) begins with
// "hair" or is one of the others ("Hair_Cards", "EyeLashes", "eyebrows";
// not "chair", "Brown_Jacket" or "splash").
bool named_as_hair(std::string_view name) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto capital = [](char c) { return c >= 'A' && c <= 'Z'; };
    std::string word;
    const auto hair = [&] {
        if (word.starts_with("hair")) return true;
        for (const char* other : {"lash", "lashes", "eyelash", "eyelashes", "brow", "brows", "eyebrow", "eyebrows",
                                  "beard", "beards", "mustache", "moustache", "bangs", "ponytail", "wig"}) {
            if (word == other) return true;
        }
        return false;
    };
    for (usize i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (!letter(c) || (capital(c) && i > 0 && letter(name[i - 1]) && !capital(name[i - 1]))) {
            if (hair()) return true;
            word.clear();
        }
        if (letter(c)) word.push_back(capital(c) ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return hair();
}

// A blended material with no base colour map and alpha under a half: a
// clear shell (a cornea, glass), which would hide what is under it drawn
// solid.
bool clear_shell(const geometry::ImportedMaterial& m) {
    return m.blended && m.alpha < 0.4f;
}

// A material named as eyelashes: one of its name's words (parted as hair's are) is "lash",
// "lashes", "eyelash" or "eyelashes" ("Std_Eyelash", "Lash_Very_Thick", "EyeLashes").
bool named_as_lashes(std::string_view name) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto capital = [](char c) { return c >= 'A' && c <= 'Z'; };
    std::string word;
    const auto lash = [&] { return word == "lash" || word == "lashes" || word == "eyelash" || word == "eyelashes"; };
    for (usize i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (!letter(c) || (capital(c) && i > 0 && letter(name[i - 1]) && !capital(name[i - 1]))) {
            if (lash()) return true;
            word.clear();
        }
        if (letter(c)) word.push_back(capital(c) ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return lash();
}

} // namespace

// (By a least-squares plane of height over the uvs.)
float uv_up_angle(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 material) {
    // (Two passes: the means, then the centred products, so a flat mesh's slope is exactly none.)
    const auto each = [&](auto&& f) {
        for (usize t = 0; t < triangle_materials.size() && 3 * t + 2 < mesh.indices.size(); ++t) {
            if (triangle_materials[t] != material) continue;
            for (usize k = 0; k < 3; ++k) {
                const geometry::Vertex& v = mesh.vertices[mesh.indices[3 * t + k]];
                f(static_cast<double>(v.uv.u), static_cast<double>(v.uv.v), static_cast<double>(v.position.y));
            }
        }
    };
    double mu = 0, mv = 0, my = 0, n = 0;
    each([&](double u, double v, double y) { mu += u, mv += v, my += y, n += 1; });
    if (n < 3) return std::numeric_limits<float>::quiet_NaN();
    mu /= n, mv /= n, my /= n;
    double cuu = 0, cvv = 0, cuv = 0, cuy = 0, cvy = 0, cyy = 0;
    each([&](double u, double v, double y) {
        u -= mu, v -= mv, y -= my;
        cuu += u * u, cvv += v * v, cuv += u * v, cuy += u * y, cvy += v * y, cyy += y * y;
    });
    const double det = cuu * cvv - cuv * cuv;
    if (!(det > 1e-12 * std::max(cuu * cvv, 1e-30))) return std::numeric_limits<float>::quiet_NaN();
    const double a = (cuy * cvv - cvy * cuv) / det; // height a unit of u
    const double b = (cvy * cuu - cuy * cuv) / det; // and of v
    // (What the plane explains of the height: none, or rounding's alone, says nothing.)
    if (!(a * cuy + b * cvy > 1e-10 * cyy) || !(cyy > 0.0)) return std::numeric_limits<float>::quiet_NaN();
    return static_cast<float>(std::atan2(a, b) * 180.0 / 3.14159265358979323846);
}

std::array<float, 2> uv_opening(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 eye,
                                u16 shell, float lid_angle) {
    constexpr float none = std::numeric_limits<float>::quiet_NaN();
    if (!std::isfinite(lid_angle)) return {none, none};
    const auto each = [&](u16 material, auto&& f) {
        for (usize t = 0; t < triangle_materials.size() && 3 * t + 2 < mesh.indices.size(); ++t) {
            if (triangle_materials[t] != material) continue;
            for (usize k = 0; k < 3; ++k) f(mesh.vertices[mesh.indices[3 * t + k]]);
        }
    };
    const auto at = [](const geometry::Vertex& v) {
        return std::array<double, 3>{static_cast<double>(v.position.x), static_cast<double>(v.position.y),
                                     static_cast<double>(v.position.z)};
    };
    // The eye's plane: its mesh's place as a uv's (P = mean + (u - mu) eu + (v - mv) ev, least squares),
    // from its front (within 0.35 of the uvs' centre, where the opening lies: a whole eyeball's back,
    // curving away, would flatten it); a mesh with too little there, from all of it.
    usize front = 0;
    each(eye, [&](const geometry::Vertex& v) {
        const double u = v.uv.u - 0.5, w = v.uv.v - 0.5;
        if (u * u + w * w <= 0.35 * 0.35) ++front;
    });
    const auto fitted = [&](const geometry::Vertex& v) {
        const double u = v.uv.u - 0.5, w = v.uv.v - 0.5;
        return front < 3 || u * u + w * w <= 0.35 * 0.35;
    };
    const auto each_fitted = [&](auto&& f) {
        each(eye, [&](const geometry::Vertex& v) {
            if (fitted(v)) f(v);
        });
    };
    double mu = 0, mv = 0, n = 0;
    std::array<double, 3> mp{};
    each_fitted([&](const geometry::Vertex& v) {
        mu += v.uv.u, mv += v.uv.v, n += 1;
        for (usize k = 0; k < 3; ++k) mp[k] += at(v)[k];
    });
    if (n < 3) return {none, none};
    mu /= n, mv /= n;
    for (double& c : mp) c /= n;
    double cuu = 0, cvv = 0, cuv = 0;
    std::array<double, 3> cup{}, cvp{};
    each_fitted([&](const geometry::Vertex& v) {
        const double u = v.uv.u - mu, w = v.uv.v - mv;
        cuu += u * u, cvv += w * w, cuv += u * w;
        for (usize k = 0; k < 3; ++k) cup[k] += u * (at(v)[k] - mp[k]), cvp[k] += w * (at(v)[k] - mp[k]);
    });
    const double det = cuu * cvv - cuv * cuv;
    if (!(det > 1e-12 * std::max(cuu * cvv, 1e-30))) return {none, none};
    std::array<double, 3> eu{}, ev{};
    for (usize k = 0; k < 3; ++k) {
        eu[k] = (cup[k] * cvv - cvp[k] * cuv) / det;
        ev[k] = (cvp[k] * cuu - cup[k] * cuv) / det;
    }
    const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const double guu = dot(eu, eu), gvv = dot(ev, ev), guv = dot(eu, ev);
    const double g = guu * gvv - guv * guv;
    if (!(g > 1e-12 * std::max(guu * gvv, 1e-300))) return {none, none};
    // Each shell vertex set onto it, measured along the lid's way.
    const double radians = static_cast<double>(lid_angle) * 3.14159265358979323846 / 180.0;
    const double up_u = std::sin(radians), up_v = std::cos(radians);
    double top = -std::numeric_limits<double>::infinity(), bottom = std::numeric_limits<double>::infinity();
    each(shell, [&](const geometry::Vertex& v) {
        const std::array<double, 3> p = at(v);
        const std::array<double, 3> d{p[0] - mp[0], p[1] - mp[1], p[2] - mp[2]};
        const double ru = dot(eu, d), rv = dot(ev, d);
        const double u = mu + (ru * gvv - rv * guv) / g, w = mv + (rv * guu - ru * guv) / g;
        const double along = (u - 0.5) * up_u + (w - 0.5) * up_v;
        top = std::max(top, along), bottom = std::min(bottom, along);
    });
    if (!std::isfinite(top) || !std::isfinite(bottom)) return {none, none};
    return {static_cast<float>(top), static_cast<float>(bottom)};
}

namespace {

// A clear shell named as glass (one of its name's words, parted as hair's
// are, is one of these: "Window_Glass", "carWindshield", "Bottle"; not
// "eyeglasses" frames, a cornea or "Glassdoor"): drawn as see-through glass.
bool named_as_glass(std::string_view name) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto capital = [](char c) { return c >= 'A' && c <= 'Z'; };
    std::string word;
    const auto glass = [&] {
        for (const char* one : {"glass", "window", "windows", "windshield", "windscreen", "visor", "bottle", "bottles",
                                "pane", "panes", "jar", "glazing"}) {
            if (word == one) return true;
        }
        return false;
    };
    for (usize i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (!letter(c) || (capital(c) && i > 0 && letter(name[i - 1]) && !capital(name[i - 1]))) {
            if (glass()) return true;
            word.clear();
        }
        if (letter(c)) word.push_back(capital(c) ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return glass();
}

// A material named as leaves ("MI_Maple_Leaf_Master", "PineNeedles", "foliage_02"; not "leaflet_paper"
// only because that too would be right, nor "leather"): a word of its name, parted as for hair, is
// one of these.
bool named_as_leaves(std::string_view name) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto capital = [](char c) { return c >= 'A' && c <= 'Z'; };
    std::string word;
    const auto leaves = [&] {
        for (const char* other : {"leaf", "leafs", "leaves", "foliage", "needle", "needles", "frond", "fronds", "petal", "petals"}) {
            if (word == other) return true;
        }
        return false;
    };
    for (usize i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (!letter(c) || (capital(c) && i > 0 && letter(name[i - 1]) && !capital(name[i - 1]))) {
            if (leaves()) return true;
            word.clear();
        }
        if (letter(c)) word.push_back(capital(c) ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return leaves();
}

// `part`: a look that keeps what the file says of its surface: a cut-out or
// blended material with a base colour map is cut out by the map's alpha (at
// the file's cutoff or, blended, at 0.4; from both sides if the file says
// so), leaves (said by the file, or a cut-out named so) are lit as leaves,
// and one named as hair is hair cards (lit as hair, from both sides).
// `cut_out`: it is. Not `part`: a skinned file's own look, a body's.
// `own`: the file's own look, which entities take: never hair cards.
// `shell`: a clear shell that is not drawn. One named as glass (any part,
// or the file's only look) is see-through glass instead, tinted by the
// file's colour as far as its alpha says (a clearer one tints less); not
// without `maps` (a look for the whole file that covers too little of it).
world::Material file_material(const geometry::ImportedMaterial& m, const std::string& mesh_path, bool maps,
                              std::vector<std::string>& warnings, bool part = false, bool* cut_out = nullptr,
                              bool shell = false, bool own = false) {
    world::Material out;
    out.base_color = m.base_color;
    out.roughness = m.roughness;
    out.metallic = m.metallic;
    out.emissive = m.emissive;
    // What it is made of, by its name and its images' (what breaks it how, how it sounds struck).
    // (Not by the images the editor makes: a chunk of who knows what shows plaster's crumb, and is no plaster.)
    const std::string_view base_image = m.base_color_image.path;
    const bool made_here = base_image.starts_with(TextureLibrary::k_built_in_prefix);
    const std::string_view images[] = {made_here ? std::string_view{} : base_image, made_here ? std::string_view{} : std::string_view(m.normal_image.path),
                                       m.roughness_metal_image.path, m.occlusion_image.path, m.roughness_image.path, m.metallic_image.path};
    // (A metallic factor with a map is the map's scale, not what the whole is: only one alone says.)
    const bool metal_mapped = m.names_roughness_metal || !m.metallic_image.empty();
    out.surface = world::guess_surface(m.name, images, metal_mapped || !m.says_metallic ? 0.0f : m.metallic, clear_shell(m) && named_as_glass(m.name));
    if (maps) {
        out.maps.base_color = image_path(m.base_color_image, mesh_path, warnings);
        out.maps.normal = image_path(m.normal_image, mesh_path, warnings);
        out.maps.roughness_metal = image_path(m.roughness_metal_image, mesh_path, warnings);
        out.maps.occlusion = image_path(m.occlusion_image, mesh_path, warnings);
        // An FBX's maps of one thing each (glTF's packed one is none of these).
        if (out.maps.roughness_metal.empty()) {
            out.maps.roughness = image_path(m.roughness_image, mesh_path, warnings);
            out.maps.metallic = image_path(m.metallic_image, mesh_path, warnings);
            if (!out.maps.roughness.empty()) out.roughness = 1.0f; // (as painted)
            if (!out.maps.metallic.empty()) out.metallic = 1.0f;
        }
        if (!out.maps.base_color.empty()) out.maps.opacity = image_path(m.opacity_image, mesh_path, warnings);
        out.maps.emissive = image_path(m.emissive_image, mesh_path, warnings);
    }
    // The colour of the light through it, where the file says one (glTF's diffuse transmission):
    // all the light the colour says comes through (translucency 1), tinted by it and its map.
    // (A colour of none lets none through: no light from behind to look up.)
    if (m.through_tinted && std::max({m.through_color.x, m.through_color.y, m.through_color.z}) > 0.0f) {
        out.through_color = m.through_color;
        out.translucency = 1.0f;
        if (maps) out.maps.through = image_path(m.through_image, mesh_path, warnings);
    }
    // glTF's metallic factor defaults to 1 and exporters leave it so when
    // the map says where the metal is: without the map, all of it would be.
    if (m.names_roughness_metal && out.maps.roughness_metal.empty() && out.metallic > 0.0f) {
        out.metallic = 0.0f;
        warnings.push_back("\"" + m.name + "\"'s metallic-roughness map was left out, so it is drawn as a non-metal");
    }
    // An emissive map says where it glows: without the map, all of it would.
    if (m.names_emissive && out.maps.emissive.empty() && (out.emissive.x > 0.0f || out.emissive.y > 0.0f || out.emissive.z > 0.0f)) {
        out.emissive = {};
        warnings.push_back("\"" + m.name + "\"'s emissive map " + (maps ? "could not be read" : "is left out of this look") +
                           ", so it gives off no light: give the entity or its part maps.emissive, or an emissive for "
                           "an even glow");
    }
    // Glass by the file's own word (KHR_materials_transmission, as Blender writes glass, whatever its
    // alpha mode or name): tinted by its colour (and map), bending what is behind as a solid one does
    // (KHR_materials_volume) or as a pane.
    if (maps && m.transmission >= 0.5f) {
        out.glass = true;
        out.two_sided = true;
        out.metallic = 0.0f;
        // Bent by how thick it is: a 2.5 mm tumbler wall barely (0.05), a 2.5 cm glass block or
        // a solid paperweight fully (0.5). A cup's walls are thin, so it must not lens like a ball.
        out.refraction = std::clamp(m.thickness * 20.0f, 0.05f, 0.5f);
        out.surface = world::Surface::glass;
        return out; // (its colour map, if any, tints what shows through: stained glass)
    }
    if (maps && clear_shell(m) && named_as_glass(m.name)) {
        const float tint = std::clamp(m.alpha * 2.5f, 0.0f, 1.0f);
        out.glass = true;
        out.two_sided = true;
        out.metallic = 0.0f;
        out.maps.through.clear(); // (glass draws none: kept, it would only cost cooking)
        out.through_color.reset();
        out.translucency = 0.0f;
        out.base_color = {1.0f + (m.base_color.x - 1.0f) * tint, 1.0f + (m.base_color.y - 1.0f) * tint,
                          1.0f + (m.base_color.z - 1.0f) * tint};
        out.maps.base_color.clear(); // (its alpha is the file's clearness, not a tint)
        return out;
    }
    if (m.cut_out) {
        const bool hair = named_as_hair(m.name) && !out.maps.base_color.empty();
        if (shell) {
            warnings.push_back("\"" + m.name + "\" is a clear shell (blended, nearly all clear): not drawn, as nothing is "
                               "blended, unless the entity gives the part a look");
        } else if (part && !out.maps.base_color.empty() && !(own && (hair || clear_shell(m)))) {
            // (glTF's alpha is the map's times the factor's: the cutoff is the map's share of it.)
            out.alpha_cutoff = m.blended ? 0.4f : std::clamp(m.alpha_cutoff / std::max(m.alpha, 0.05f), 0.05f, 0.95f);
            out.two_sided = m.two_sided;
            if (cut_out != nullptr) *cut_out = true;
            if (hair) {
                out.hair_cards = world::HairCardLook{};
                out.two_sided = true;
                out.metallic = 0.0f;
                // (Eyelashes cast no shadow: world::Material::casts_shadow.)
                out.casts_shadow = !named_as_lashes(m.name);
            } else if (m.blended) {
                warnings.push_back("\"" + m.name + "\" is blended in its file: drawn cut out where its colour map's alpha "
                                   "is under 0.4, solid elsewhere (nothing is blended); give the " +
                                   (own ? "entity" : "part") + " an alpha_cutoff to move it");
            }
        } else if (!maps && !m.base_color_image.empty()) {
            warnings.push_back("\"" + m.name + "\" is a cut-out among other materials, none of them most of the file: one look "
                               "for all of it has no maps, so it is drawn solid; place it as an entity, or scatter files of "
                               "one material each");
        } else if (out.maps.base_color.empty()) {
            warnings.push_back("\"" + m.name + "\" is a cut-out or blended material with no base colour map to cut it out "
                               "by: drawn solid");
        } else if (hair) {
            warnings.push_back("\"" + m.name + "\" looks like hair on cards but is the file's own look (its only or first "
                               "part), which takes the entity's: give the entity hair_cards, two_sided and an alpha_cutoff");
        } else {
            warnings.push_back("\"" + m.name + "\" is a cut-out or blended material drawn solid (it is the file's own "
                               "look, which takes the entity's surface): give the entity an alpha_cutoff");
        }
    }
    // Leaves: both sides, the sun through them and no mirrors, as an assembly's leaf parts
    // (read_assembly), but lit as modelled: `canopy` only marks them as leaves (shaded as layers).
    // A crown's 0.5 turns the normals out from the middle of the thing, which is right for a tree
    // and darkens a tuft's foot and the far rim of a flat ground cover.
    if (part && !shell && !out.hair_cards && (m.leaves || (out.alpha_cutoff > 0.0f && named_as_leaves(m.name)))) {
        out.two_sided = true;
        // (The file's own colour of the light through it says how much too, none included: above.)
        if (!m.through_tinted) out.translucency = m.through > 0.0f ? m.through : 0.35f;
        out.canopy = 0.05f;
        out.roughness = std::max(out.roughness, 0.6f);
        if (m.leaves) out.surface = world::Surface::foliage; // (whatever its name was taken for: "Maple" is no wood here)
    }
    return out;
}

} // namespace

u32 MeshLibrary::Skinned::find_clip(std::string_view name) const {
    for (u32 i = 0; i < clips.size(); ++i) {
        if (clips[i].name == name) return i;
    }
    // An added clip by its name with its file's, whatever name it took (taking other files off can
    // give it back its plain one).
    for (u32 i = 0; i < clip_file_names.size() && i < clips.size(); ++i) {
        if (!clip_file_names[i].empty() && clip_file_names[i] == name) return i;
    }
    return anim::k_no_clip;
}

const std::string& MeshLibrary::Skinned::clip_file(u32 clip) const {
    static const std::string k_own;
    return clip < clip_files.size() ? clip_files[clip] : k_own;
}

std::string MeshLibrary::not_skinned(const std::string& path) {
    return path + " is not skinned: it has no skeleton to add clips to";
}

namespace {

// `text` cut to at most `bytes`, on a UTF-8 character's start.
std::string cut_name(std::string text, usize bytes) {
    if (text.size() <= bytes) return text;
    while (bytes > 0 && (static_cast<u8>(text[bytes]) & 0xC0) == 0x80) --bytes;
    text.resize(bytes);
    return text;
}

// "walk" with its file's name, "walk (walk_02)" (from "moves/walk_02.fbx"), at most
// anim::k_max_clip_name_bytes; `number` past 1: "walk (walk_02 2)".
std::string clip_with_file(const std::string& name, const std::string& file, int number = 1) {
    std::string stem = to_utf8(from_utf8(file).stem());
    if (number > 1) stem += " " + std::to_string(number);
    const std::string suffix = " (" + cut_name(stem, anim::k_max_clip_name_bytes / 2) + ")";
    return cut_name(name, anim::k_max_clip_name_bytes - suffix.size()) + suffix;
}

// The first few of a skeleton's joint names, for saying what it has.
std::string some_names(const anim::Skeleton& skeleton) {
    std::string out;
    for (usize j = 0; j < skeleton.names.size() && j < 4; ++j) out += (j > 0 ? ", \"" : "\"") + skeleton.names[j] + "\"";
    return skeleton.names.size() > 4 ? out + "..." : out;
}

// Why the file's clips are not an animation of the character's rig (empty: they are): its hips
// and feet (anim::find_motion_joints) are named as the character's, or the character has joints
// of the names of at least half the joints its clips move. (A name or two in common, "Armature"
// or "RootNode", is not enough: every bone's channel would be dropped.)
std::string rig_problem(const MeshLibrary::AnimationFile& file, const anim::Skeleton& character,
                        const std::string& character_path) {
    const auto name_of = [](const anim::Skeleton& s, u32 j) -> std::string_view {
        return j < s.names.size() ? std::string_view(s.names[j]) : std::string_view();
    };
    const anim::MotionJoints ours = anim::find_motion_joints(file.skeleton);
    const anim::MotionJoints hers = anim::find_motion_joints(character);
    if (ours.found() && hers.found() && name_of(file.skeleton, ours.hips) == name_of(character, hers.hips) &&
        name_of(file.skeleton, ours.left_foot) == name_of(character, hers.left_foot) &&
        name_of(file.skeleton, ours.right_foot) == name_of(character, hers.right_foot)) {
        return {};
    }
    std::set<std::string_view> names(character.names.begin(), character.names.end());
    std::set<u32> moved;
    for (const anim::Clip& clip : file.clips) {
        for (const anim::Channel& c : clip.channels) {
            if (c.path != anim::Path::morph && c.joint < file.skeleton.names.size()) moved.insert(c.joint);
        }
    }
    const usize hers_too = static_cast<usize>(
        std::count_if(moved.begin(), moved.end(), [&](u32 j) { return names.contains(file.skeleton.names[j]); }));
    if (!moved.empty() && hers_too * 2 >= moved.size()) return {};
    return "it is not an animation of " + character_path + "'s rig: its hips and feet are not named as the character's, and " +
           std::to_string(hers_too) + " of the " + std::to_string(moved.size()) +
           " joints it moves are named as the character's (half are needed; its joints: " + some_names(file.skeleton) +
           "; the character's: " + some_names(character) + ")";
}

// Reads an animation file for its clips (kept by no one: the caller keeps it); none with why.
std::optional<MeshLibrary::AnimationFile> read_animations(const std::string& file, std::string& error) {
    const std::filesystem::path path = from_utf8(file);
    geometry::ImportResult read =
        geometry::is_fbx_path(path) ? geometry::import_fbx_animations(path) : geometry::import_gltf_animations(path);
    if (!read.ok()) {
        error = read.error;
        return std::nullopt;
    }
    if (!read.skinned || read.skinned->skeleton.size() == 0) {
        error = "the file has no skeleton";
        return std::nullopt;
    }
    if (read.skinned->clips.empty()) {
        error = "the file has no animation clips";
        return std::nullopt;
    }
    MeshLibrary::AnimationFile f;
    f.skeleton = std::move(read.skinned->skeleton);
    f.clips = std::move(read.skinned->clips);
    for (const geometry::MorphTarget& t : read.skinned->mesh.morphs) f.morphs.push_back(t.name);
    f.warnings = std::move(read.warnings);
    log_info("editor", "read the animations of " + file + ": " + std::to_string(f.clips.size()) + " clips of " +
                           std::to_string(f.skeleton.size()) + " joints");
    return f;
}

} // namespace

const MeshLibrary::AnimationFile* MeshLibrary::animation_file(const std::string& file, std::string& error) {
    if (const auto it = m_animation_files.find(file); it != m_animation_files.end()) return &it->second;
    if (const auto it = m_tried.find(file); it != m_tried.end()) return &it->second;
    std::optional<AnimationFile> read = read_animations(file, error);
    if (!read) return nullptr;
    return &(m_tried[file] = std::move(*read));
}

void MeshLibrary::add_animation_clips(Skinned& skinned, const std::vector<std::string>& files,
                                      std::vector<AddedAnimations>& report, bool keep) {
    // Its own clips (of no animation file), as its file gave them.
    std::vector<anim::Clip> own;
    for (u32 c = 0; c < skinned.clips.size(); ++c) {
        if (skinned.clip_file(c).empty()) own.push_back(std::move(skinned.clips[c]));
    }
    skinned.clips = std::move(own);
    skinned.clip_files.assign(skinned.clips.size(), std::string());
    skinned.clip_file_names.assign(skinned.clips.size(), std::string());
    std::set<std::string> taken;
    for (const anim::Clip& c : skinned.clips) taken.insert(c.name);
    const std::vector<geometry::MorphTarget>& targets = skinned.clusters().morphs;
    const anim::MotionJoints joints = anim::find_motion_joints(skinned.skeleton);
    report.clear();
    std::vector<u32> morphs;
    for (const std::string& file : files) {
        AddedAnimations& added = report.emplace_back();
        added.file = file;
        const AnimationFile* f = animation_file(file, added.error);
        if (f == nullptr) continue;
        if (std::string problem = rig_problem(*f, skinned.skeleton, "the character"); !problem.empty()) {
            added.error = std::move(problem);
            continue;
        }
        // Its joints by name, once for all its clips; its morph weight channels to the character's
        // targets of the same name.
        const anim::JointMap map = anim::map_joints_by_name(f->skeleton, skinned.skeleton);
        morphs.assign(f->morphs.size(), anim::k_no_joint);
        for (usize t = 0; t < f->morphs.size(); ++t) {
            for (usize u = 0; u < targets.size(); ++u) {
                if (targets[u].name == f->morphs[t]) {
                    morphs[t] = static_cast<u32>(u);
                    break;
                }
            }
        }
        // (Its own names first, so one of its clips is not named for another of its own.)
        std::set<std::string> its_names;
        for (const anim::Clip& clip : f->clips) its_names.insert(cut_name(clip.name, anim::k_max_clip_name_bytes));
        for (const anim::Clip& clip : f->clips) {
            if (skinned.clips.size() >= anim::k_max_clips) {
                added.warnings.push_back("the character has " + std::to_string(anim::k_max_clips) +
                                         " clips, the most it may: the rest were left out");
                break;
            }
            anim::Retargeted made = anim::retarget(clip, f->skeleton, skinned.skeleton, map, morphs);
            if (const std::string problem = anim::validate(made.clip, skinned.skeleton, targets.size()); !problem.empty()) {
                added.warnings.push_back(problem + ": left out");
                continue;
            }
            // Its own name, unless the character's or an earlier file's clips have it: then with
            // its file's (numbered on only if that is taken too). Never named for a later file's.
            const std::string plain = cut_name(made.clip.name, anim::k_max_clip_name_bytes);
            const std::string with_file = clip_with_file(made.clip.name, file);
            std::string name = taken.contains(plain) ? with_file : plain;
            for (int k = 2; name != plain && (taken.contains(name) || its_names.contains(name)); ++k) {
                name = clip_with_file(made.clip.name, file, k);
            }
            taken.insert(name);
            made.clip.name = name;
            // (A walk exported in place given the travel its feet show: the matcher walks her with it.)
            anim::travel_in_place(skinned.skeleton, made.clip, joints);
            added.dropped += made.dropped;
            added.clips.push_back(name);
            skinned.clips.push_back(std::move(made.clip));
            skinned.clip_files.push_back(file);
            skinned.clip_file_names.push_back(with_file);
        }
        if (added.dropped > 0) {
            std::string why = std::to_string(added.dropped) + " channels of joints or blend shapes the character lacks";
            if (map.duplicates > 0) {
                why += " or of joints named as one before them in the file (" + std::to_string(map.duplicates) +
                       " such joints: the first of each name is used)";
            }
            added.warnings.push_back(why + " were left out");
        }
        if (keep && !added.clips.empty()) {
            if (auto tried = m_tried.extract(file)) m_animation_files.insert(std::move(tried));
        }
    }
}

void MeshLibrary::give_animations(Mesh& mesh) {
    if (mesh.skinned == nullptr) return;
    // (A copy of its skeleton and clips, its body shared: entities animating the one there keep it
    // until they follow this one.)
    auto next = std::make_shared<Skinned>(*mesh.skinned);
    const auto it = m_animations.find(mesh.path);
    add_animation_clips(*next, it != m_animations.end() ? it->second : std::vector<std::string>{}, mesh.added_animations, true);
    mesh.skinned = std::move(next);
    ++m_version;
    for (const AddedAnimations& added : mesh.added_animations) {
        if (!added.error.empty()) log_warning("editor", mesh.path + ": the animations of " + added.file + " were not added: " + added.error);
        for (const std::string& w : added.warnings) log_warning("editor", mesh.path + ": " + added.file + ": " + w);
    }
}

void MeshLibrary::follow_animations(const world::Scene& scene) {
    if (scene.character_animations_stamp() == m_followed) return;
    m_followed = scene.character_animations_stamp();
    std::vector<world::CharacterAnimations> normalized = scene.character_animations();
    normalize_animations(normalized);
    std::map<std::string, std::vector<std::string>> wanted;
    for (world::CharacterAnimations& c : normalized) wanted[c.mesh] = std::move(c.files);
    std::vector<std::string> changed;
    for (const auto& [mesh, files] : wanted) {
        const auto it = m_animations.find(mesh);
        if (it == m_animations.end() || it->second != files) changed.push_back(mesh);
    }
    for (const auto& [mesh, files] : m_animations) {
        if (!wanted.contains(mesh)) changed.push_back(mesh);
    }
    m_animations = std::move(wanted);
    for (const std::string& path : changed) {
        if (const auto it = m_by_path.find(path); it != m_by_path.end()) give_animations(*it->second);
    }
    // (Files no list names now stay read: an undo or redo puts them back without the disk.)
    forget_tried();
}

std::vector<MeshLibrary::AddedAnimations> MeshLibrary::try_animations(const Mesh& character, const std::vector<std::string>& files) {
    std::vector<AddedAnimations> report;
    if (character.skinned == nullptr) return report;
    Skinned trial = *character.skinned;
    add_animation_clips(trial, files, report, false);
    return report;
}

bool MeshLibrary::is_animation_file(std::string_view file) const {
    const std::string path = normalize(file);
    return std::any_of(m_animations.begin(), m_animations.end(), [&](const auto& c) {
        return std::find(c.second.begin(), c.second.end(), path) != c.second.end();
    });
}

std::vector<std::string> MeshLibrary::reload_animations(std::string_view file, std::string& error) {
    const std::string path = normalize(file);
    std::optional<AnimationFile> read = read_animations(path, error);
    if (!read) return {};
    m_animation_files[path] = std::move(*read);
    std::vector<std::string> characters;
    for (const auto& [mesh, files] : m_animations) {
        if (std::find(files.begin(), files.end(), path) == files.end()) continue;
        characters.push_back(mesh);
        if (const auto it = m_by_path.find(mesh); it != m_by_path.end()) give_animations(*it->second);
    }
    return characters;
}

namespace {

// "@tree/<kind>/<seed>/<wood|leaves>" (MeshLibrary::k_tree_prefix): a tree made from rules.
struct TreeName {
    geometry::TreeKind kind = geometry::TreeKind::broadleaf;
    u32 seed = 0;
    bool leaves = false;
};

constexpr float k_most_box_mm = 1.0e7f;

// A box as an import (MeshLibrary::k_box_prefix): all of one material, which the kit's pieces say the look of.
geometry::ImportResult box_import(const Vec3& size) {
    geometry::ImportResult out;
    out.mesh = geometry::make_cube();
    for (geometry::Vertex& v : out.mesh.vertices) v.position = {v.position.x * size.x, v.position.y * size.y, v.position.z * size.z};
    out.has_uvs = true;
    out.triangle_materials.assign(out.mesh.indices.size() / 3, 0);
    out.materials.emplace_back();
    out.materials.back().triangles = out.triangle_materials.size();
    return out;
}

// A wedge as an import (MeshLibrary::k_wedge_prefix): a cube's corners moved, its top's normals tipped.
geometry::ImportResult wedge_import(const MeshLibrary::Wedge& w) {
    geometry::ImportResult out;
    out.mesh = geometry::make_cube();
    // (A point's height is a hair, not nothing: no triangle of it is without area.)
    const float from = std::max(w.from, 0.0005f);
    const float to = std::max(w.to, 0.0005f);
    const Vec3 up = normalize_or_zero(Vec3{from - to, w.width, 0.0f});
    for (geometry::Vertex& v : out.mesh.vertices) {
        const float along = v.position.x + 0.5f;
        const float high = v.position.y > 0.0f ? from + (to - from) * along : 0.0f;
        if (v.normal.y > 0.5f) v.normal = up;
        v.position = {along * w.width, high, v.position.z * w.depth};
        if (!w.mapped) continue;
        const double px = static_cast<double>(v.position.x), py = static_cast<double>(v.position.y);
        v.uv = {static_cast<float>(w.uv[0] * px + w.uv[1] * py + w.uv[2]), static_cast<float>(w.uv[3] * px + w.uv[4] * py + w.uv[5])};
        // (The way u grows across the face, for a normal map; mirrored where the picture is.)
        const double det = w.uv[0] * w.uv[4] - w.uv[1] * w.uv[3];
        if (std::abs(det) < 1e-12) continue;
        const Vec3 du = normalize_or_zero(Vec3{static_cast<float>(w.uv[4] / det), static_cast<float>(-w.uv[3] / det), 0.0f});
        const Vec3 dv = Vec3{static_cast<float>(-w.uv[1] / det), static_cast<float>(w.uv[0] / det), 0.0f};
        const Vec3 along_face = normalize_or_zero(du - v.normal * dot(du, v.normal));
        if (length(along_face) < 0.5f) continue; // (a face end on to the picture: the cube's own)
        v.tangent = along_face;
        v.bitangent_sign = dot(cross(v.normal, along_face), dv) <= 0.0f ? 1.0f : -1.0f; // (v runs down the picture)
    }
    out.has_uvs = true;
    out.triangle_materials.assign(out.mesh.indices.size() / 3, 0);
    out.materials.emplace_back();
    out.materials.back().triangles = out.triangle_materials.size();
    return out;
}

std::optional<TreeName> tree_name(std::string_view path) {
    if (!path.starts_with(MeshLibrary::k_tree_prefix)) return std::nullopt;
    std::string_view rest = path.substr(MeshLibrary::k_tree_prefix.size());
    const usize a = rest.find('/');
    if (a == std::string_view::npos) return std::nullopt;
    const usize b = rest.find('/', a + 1);
    if (b == std::string_view::npos) return std::nullopt;
    TreeName name;
    const std::optional<geometry::TreeKind> kind = geometry::tree_kind_from_string(rest.substr(0, a));
    if (!kind) return std::nullopt;
    name.kind = *kind;
    const std::string_view seed = rest.substr(a + 1, b - a - 1);
    const auto [end, ec] = std::from_chars(seed.data(), seed.data() + seed.size(), name.seed);
    if (seed.empty() || ec != std::errc{} || end != seed.data() + seed.size()) return std::nullopt;
    const std::string_view part = rest.substr(b + 1);
    if (part != "wood" && part != "leaves") return std::nullopt;
    name.leaves = part == "leaves";
    return name;
}

// A made tree's own look: bark, or leaves drawn from both sides, lit as one crown, the sun
// shining through, fluttering in the wind (the whole tree's sway is its entity's).
world::Material tree_look(const TreeName& name) {
    world::Material look;
    if (!name.leaves) {
        look.base_color = {0.11f, 0.08f, 0.06f};
        look.roughness = 0.9f;
        // The twigs tremble with their leaves, a hair's breadth (2 mm at most). And by it the voxel
        // world takes the wood for part of the crown (VoxelScene::leafy_of): else a far tree's
        // voxels that hold wood alone stand as bark-coloured boxes. (Only in voxels as coarse as
        // the far field shows, voxel::k_crown_voxel: in finer ones a trunk is a solid thing with
        // its own light, or the trunks drawn come out pale grey, lit by the open sky.)
        look.flutter = 0.02f;
        return look;
    }
    look.base_color = name.kind == geometry::TreeKind::conifer ? Vec3{0.07f, 0.15f, 0.05f} : Vec3{0.12f, 0.25f, 0.06f};
    look.roughness = 0.7f;
    look.two_sided = true;
    look.translucency = 0.35f;
    look.canopy = 0.5f;
    look.flutter = 1.0f;
    return look;
}


// An assembly to import: its parts and placements (one material's), the look, its leaves.
struct AssemblySource {
    geometry::Assembly assembly;
    std::optional<world::Material> look;
    u32 leaf_triangles = 0; // every part's, when all are leaves alike (the far mesh merges leaves then)
    std::vector<std::string> warnings;
};

// "@assembly/<kind>/<seed>/<wood|leaves>": as a tree's name, its own prefix.
std::optional<TreeName> assembly_tree_name(std::string_view path) {
    if (!path.starts_with(MeshLibrary::k_assembly_prefix)) return std::nullopt;
    const std::string as_tree = std::string(MeshLibrary::k_tree_prefix) + std::string(path.substr(MeshLibrary::k_assembly_prefix.size()));
    return tree_name(as_tree);
}

std::optional<AssemblySource> read_assembly(const std::string& path, std::string& error) {
    if (const std::optional<TreeName> tree = assembly_tree_name(path)) {
        // The last tree grown kept: its wood and leaves are asked for one after the other, and
        // growing one is most of their cost.
        static std::mutex kept_mutex;
        static std::optional<std::pair<std::pair<geometry::TreeKind, u32>, geometry::AssemblyTree>> kept;
        AssemblySource source;
        {
            const std::lock_guard<std::mutex> lock(kept_mutex);
            const std::pair<geometry::TreeKind, u32> key{tree->kind, tree->seed};
            if (!kept || kept->first != key) kept.emplace(key, geometry::make_assembly_tree(tree->kind, tree->seed));
            source.assembly = tree->leaves ? kept->second.leaves : kept->second.wood;
        }
        source.look = tree_look(*tree);
        if (tree->leaves && !source.assembly.leaf_triangles.empty()) source.leaf_triangles = source.assembly.leaf_triangles[0];
        return source;
    }
    if (path.starts_with(MeshLibrary::k_assembly_prefix)) {
        error = "not an assembly tree's name (\"@assembly/<broadleaf or conifer>/<seed>/<wood or leaves>\")";
        return std::nullopt;
    }
    const usize bar = path.find('|');
    const std::string file = path.substr(0, bar);
    std::ifstream in(from_utf8(file), std::ios::binary);
    if (!in) {
        error = "could not open the file";
        return std::nullopt;
    }
    std::stringstream text;
    text << in.rdbuf();
    const geometry::AssemblyFileResult read = geometry::parse_assembly_file(text.str());
    if (!read.error.empty()) {
        error = read.error;
        return std::nullopt;
    }
    const std::vector<std::string> materials = geometry::assembly_materials(read.file);
    const std::string wanted = bar == std::string::npos ? (materials.empty() ? std::string() : materials.front()) : path.substr(bar + 1);
    if (std::find(materials.begin(), materials.end(), wanted) == materials.end()) {
        error = "it has no parts of material \"" + wanted + "\"";
        return std::nullopt;
    }
    AssemblySource source;
    source.assembly.far_error = read.file.far_error;
    const std::filesystem::path folder = from_utf8(file).parent_path();
    std::vector<u32> part_of(read.file.parts.size(), ~0u);
    std::string first_look_name;
    for (usize p = 0; p < read.file.parts.size(); ++p) {
        const geometry::AssemblyFilePart& part = read.file.parts[p];
        if (part.material != wanted) continue;
        // (Beside the file or under its folder only: no absolute paths, nothing up and out of it.)
        const std::filesystem::path relative = from_utf8(part.mesh).lexically_normal();
        if (relative.empty() || relative.is_absolute() || relative.has_root_path() || *relative.begin() == "..") {
            error = "part \"" + part.name + "\" (" + part.mesh + "): meshes must be beside the assembly file or in a folder under it";
            return std::nullopt;
        }
        const std::filesystem::path mesh = folder / relative;
        geometry::ImportResult imported = geometry::is_fbx_path(mesh) ? geometry::import_fbx_file(mesh) : geometry::import_gltf_file(mesh);
        if (!imported.ok() || imported.mesh.indices.empty()) {
            error = "part \"" + part.name + "\" (" + part.mesh + "): " + (imported.ok() ? std::string("no triangles") : imported.error);
            return std::nullopt;
        }
        // A mesh file with a material of the part's material's name gives the part only that
        // material's triangles (a branch of twig and leaves in one file is a part of each); a
        // file with none so named is the part whole.
        usize own = 0;
        if (!part.material.empty()) {
            for (usize m = 0; m < imported.materials.size(); ++m) {
                if (imported.materials[m].name != part.material) continue;
                own = m;
                if (imported.materials.size() > 1 || imported.default_material_triangles > 0) {
                    imported.mesh = geometry::part_of(imported.mesh, imported.triangle_materials, static_cast<u16>(m));
                }
                break;
            }
            if (imported.mesh.indices.empty()) {
                error = "part \"" + part.name + "\" (" + part.mesh + "): no triangles of material \"" + part.material + "\"";
                return std::nullopt;
            }
        }
        if (!source.look && !imported.materials.empty()) {
            // (As a part: cut out by its map where its file says so.)
            source.look = file_material(imported.materials[own], to_utf8(mesh), true, source.warnings, true);
            // Leaves by their name (a pack's "..._Leaf_..." material): lit from both sides, light
            // through them, and one rounded crown as the engine's own trees' leaves are, which
            // also makes them layers to the shading (samples.slang: a pixel of leaf over leaf is
            // shaded once or twice, not three times; the owner's machine, 2026-12-21: a wood of a
            // Fab maple with none of this cost 31 ms of 47 in shading from above at 4K).
            // (Or said by the file: a material the export marked as leaves, with how much light
            // comes through them.)
            const geometry::ImportedMaterial& file_look = imported.materials[own];
            if ((named_as_leaves(file_look.name) || file_look.leaves) && !source.look->glass && !source.look->hair_cards) {
                source.look->two_sided = true;
                if (source.look->translucency <= 0.0f && !file_look.through_tinted) source.look->translucency = file_look.through > 0.0f ? file_look.through : 0.35f;
                source.look->canopy = 0.5f;
                // And no leaf is a mirror: an Unreal leaf's "roughness amount" (0.34 on that maple)
                // scales a map it does not carry here, and read as its roughness it gave every
                // leaf a pixel a cone through the voxel world and a ray across the screen (the
                // owner's machine, 2026-12-21, with the layers above in: still 31 ms of 46, and
                // 5 ms with reflections off). From 0.6 a surface asks for neither (resolve.slang).
                source.look->roughness = std::max(source.look->roughness, 0.6f);
            }
        } else if (source.look && !imported.materials.empty() && !source.assembly.parts.empty() &&
                   imported.materials[own].name != first_look_name) {
            source.warnings.push_back("part \"" + part.name + "\" has its own look (\"" + imported.materials[own].name +
                                      "\"); drawn with \"" + first_look_name + "\" (one look a material group)");
        }
        if (first_look_name.empty() && !imported.materials.empty()) first_look_name = imported.materials[own].name;
        // A pack's leaves are leaves to the levels of detail too: as a joined surface nothing of a
        // twig of separate leaves can be collapsed, so a far crown kept every leaf it has (the
        // owner's machine, 2026-12-23: a wood of 2,304 Fab maples from above drew 13 million
        // triangles into 2 million pixels). As pieces they merge two by two, the cover kept.
        const bool leaves = !imported.materials.empty() &&
                            (named_as_leaves(imported.materials[own].name) || imported.materials[own].leaves);
        const u32 leaf = leaves ? geometry::leaf_pieces(imported.mesh) : 0u;
        if (leaves && leaf == 0) {
            source.warnings.push_back("part \"" + part.name + "\": its leaves are not separate pieces of one size, so they "
                                      "will hardly thin far away (leaves that touch each other or their twig, or of unlike "
                                      "triangle counts)");
        }
        part_of[p] = static_cast<u32>(source.assembly.parts.size());
        source.assembly.parts.push_back(std::move(imported.mesh));
        source.assembly.leaf_triangles.push_back(leaf);
    }
    // (The far mesh, every part joined, merges leaves only when all its parts' leaves are alike.)
    if (!source.assembly.leaf_triangles.empty() && source.assembly.leaf_triangles.front() > 0 &&
        std::all_of(source.assembly.leaf_triangles.begin(), source.assembly.leaf_triangles.end(),
                    [&](u32 n) { return n == source.assembly.leaf_triangles.front(); })) {
        source.leaf_triangles = source.assembly.leaf_triangles.front();
    } else if (std::any_of(source.assembly.leaf_triangles.begin(), source.assembly.leaf_triangles.end(), [](u32 n) { return n > 0; })) {
        source.warnings.push_back("its leaf parts' leaves are of unlike triangle counts: the far mesh keeps every leaf");
    }
    for (const geometry::AssemblyPlacement& at : read.file.placements) {
        if (part_of[at.part] == ~0u) continue;
        geometry::AssemblyPlacement mine = at;
        mine.part = part_of[at.part];
        source.assembly.placements.push_back(mine);
    }
    if (source.assembly.placements.empty()) {
        error = "nothing of material \"" + wanted + "\" is placed";
        return std::nullopt;
    }
    return source;
}

} // namespace

// "<assembly>#chop/<what>".
struct ChopName {
    std::string base;
    std::string what;
};
std::optional<ChopName> chop_name(std::string_view path) {
    const usize at = path.rfind(MeshLibrary::k_chop_marker);
    if (at == std::string_view::npos) return std::nullopt;
    return ChopName{std::string(path.substr(0, at)), std::string(path.substr(at + MeshLibrary::k_chop_marker.size()))};
}

// An assembly's trunk cut for chopping: the first part placed once that crosses the cut (moved
// by its placement, so the cut is level in the assembly's space).
struct ChopSource {
    u32 part = 0;
    geometry::ChopMeshes meshes;
    geometry::BreakMeshes broken; // and again where it breaks once down (not ok: it does not)
};
// Null: no trunk an axe can cut.
std::shared_ptr<const ChopSource> chop_source(const geometry::Assembly& a) {
    auto made = std::make_shared<ChopSource>();
    std::vector<u32> placed(a.parts.size(), 0);
    for (const geometry::AssemblyPlacement& at : a.placements) {
        if (at.part < placed.size()) ++placed[at.part];
    }
    for (u32 p = 0; p < a.parts.size() && !made->meshes.ok; ++p) {
        if (placed[p] != 1) continue;
        for (const geometry::AssemblyPlacement& at : a.placements) {
            if (at.part != p) continue;
            geometry::TriangleMesh trunk;
            geometry::place_part(a.parts[p], at, trunk);
            made->meshes = geometry::make_chop_meshes(trunk);
            made->part = p;
            if (!made->meshes.ok) continue;
            std::vector<float> limbs;
            for (const geometry::AssemblyPlacement& limb : a.placements) {
                if (limb.part != p) limbs.push_back(limb.position.y);
            }
            made->broken = geometry::make_break_meshes(trunk, made->meshes.cut, std::move(limbs));
        }
    }
    return made->meshes.ok ? made : nullptr;
}

// What an assembly's chop meshes are ("<assembly>#chop/<this>"), of a trunk whose notch opens
// `turns` ways; the two that draw the whole tree first.
// (`breaks`: with a fallen trunk's two parts, the crown's as big as the whole tree's, third.)
std::vector<std::string> chop_whats(u32 turns, bool breaks) {
    std::vector<std::string> whats{"open", "top"};
    if (breaks) whats.insert(whats.end(), {"crown", "butt", "crown_splinters", "butt_splinters"});
    whats.insert(whats.end(), {"stump", "stump_face", "top_face", "stump_splinters", "top_splinters", "log", "log_face"});
    for (u32 turn = 0; turn < turns; ++turn) {
        const std::string turned = turn == 0 ? std::string() : "t" + std::to_string(turn);
        for (u32 stage = 1; stage < geometry::k_chop_stages; ++stage) {
            whats.push_back("bark" + std::to_string(stage) + turned);
            whats.push_back("wood" + std::to_string(stage) + turned);
        }
    }
    return whats;
}

// The pale wood a cut shows.
world::Material cut_wood_look() {
    world::Material look;
    // Its end grain (rings, heart and sapwood: an image the texture library makes) as a tint of
    // the wood's plain colour, which is what a cut shows until the image is cooked.
    look.base_color = {TextureLibrary::k_cut_wood[0], TextureLibrary::k_cut_wood[1], TextureLibrary::k_cut_wood[2]};
    look.maps.base_color = std::string(TextureLibrary::k_end_grain);
    look.roughness = 0.8f;
    return look;
}

// Turns an assembly read for "<base>#chop/<what>" into what that draws: for open and top the
// assembly with its trunk cut (it stays one); else a plain mesh into `mesh` with its look
// (`assembly` is let go). False with why.
bool apply_chop(const ChopName& name, const AssemblySource& from, const ChopSource* source, std::optional<AssemblySource>& assembly, geometry::TriangleMesh& mesh,
                std::optional<world::Material>& look, std::string& error, std::array<float, 2>& cut_heights) {
    if (source == nullptr) {
        error = "the assembly has no trunk to chop (a part placed once that stands through " +
                std::to_string(geometry::k_chop_height) + " m)";
        return false;
    }
    const geometry::ChopMeshes& c = source->meshes;
    const geometry::BreakMeshes& broken = source->broken;
    const bool crown = name.what == "crown", butt = name.what == "butt";
    if ((crown || butt || name.what.ends_with("_splinters")) && !broken.ok && !name.what.starts_with("stump") && !name.what.starts_with("top")) {
        error = "its trunk has no height fit to break at once it is down";
        return false;
    }
    if (name.what == "open" || name.what == "top" || crown || butt) {
        // (Only these draw the assembly: the stump, faces and notches are meshes of their
        // own, and never copy a trunk of millions of triangles to throw it away.)
        const bool top = name.what == "top";
        assembly.emplace();
        assembly->look = from.look;
        assembly->leaf_triangles = from.leaf_triangles;
        assembly->warnings = from.warnings;
        geometry::Assembly& a = assembly->assembly;
        a.leaf_triangles = from.assembly.leaf_triangles;
        a.far_error = from.assembly.far_error;
        // (Its whole trunk, the most of it by far, is not copied to be thrown away.)
        for (usize p = 0; p < from.assembly.parts.size(); ++p) {
            a.parts.push_back(p == source->part ? (top ? c.top : crown ? broken.crown : butt ? broken.butt : c.open) : from.assembly.parts[p]);
        }
        // (What grows between the cut and the break is the lower trunk's, all above it the crown's.)
        const float under = top || butt ? c.cut.center.y : crown ? broken.at.center.y : -std::numeric_limits<float>::infinity();
        const float over = butt ? broken.at.center.y : std::numeric_limits<float>::infinity();
        std::vector<geometry::AssemblyPlacement> kept;
        for (geometry::AssemblyPlacement at : from.assembly.placements) {
            if (at.part == source->part) {
                at = geometry::AssemblyPlacement{source->part}; // (the trunk was cut where it stands)
            } else if (at.position.y < under || at.position.y >= over) {
                continue; // (what grows under the cut stays with the stump: not drawn)
            }
            kept.push_back(at);
        }
        a.placements = std::move(kept);
        if (crown || butt) { // (of the tree's parts, those on it: most are not on the lower trunk)
            std::vector<u32> now(a.parts.size(), ~0u);
            std::vector<geometry::TriangleMesh> parts;
            std::vector<u32> leaves;
            for (geometry::AssemblyPlacement& at : a.placements) {
                if (now[at.part] == ~0u) {
                    now[at.part] = static_cast<u32>(parts.size());
                    parts.push_back(std::move(a.parts[at.part]));
                    leaves.push_back(at.part < a.leaf_triangles.size() ? a.leaf_triangles[at.part] : 0u);
                }
                at.part = now[at.part];
            }
            a.parts = std::move(parts);
            a.leaf_triangles = std::move(leaves);
            const u32 trunk = now[source->part];
            cut_heights = {under, butt ? over : under};
            a.locked.assign(a.parts.size(), {});
            a.locked[trunk] = geometry::locks_at(a.parts[trunk], cut_heights[0], cut_heights[1]);
            return true;
        }
        // Its cut edges stay where the notch's band and the cut faces meet them, at every detail.
        a.locked.assign(a.parts.size(), {});
        a.locked[source->part] = geometry::locks_at(a.parts[source->part], c.cut.center.y, c.over.center.y);
        cut_heights = {c.cut.center.y, c.over.center.y};
        return true;
    }
    const std::optional<world::Material> bark = from.look;
    const auto stage_of = [&](std::string_view prefix) -> const geometry::NotchMeshes* {
        if (!name.what.starts_with(prefix)) return nullptr;
        // "<stage>", or "<stage>t<turn>" for a trunk not round (turn 1 on).
        std::string_view digits = std::string_view(name.what).substr(prefix.size());
        u32 stage = 0, turn = 0;
        if (const usize t = digits.find('t'); t != std::string_view::npos) {
            const std::string_view turned = digits.substr(t + 1);
            const auto [end, ec] = std::from_chars(turned.data(), turned.data() + turned.size(), turn);
            if (turned.empty() || ec != std::errc{} || end != turned.data() + turned.size() || turn == 0) return nullptr;
            digits = digits.substr(0, t);
        }
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), stage);
        if (digits.empty() || ec != std::errc{} || end != digits.data() + digits.size()) return nullptr;
        const usize stages = c.notches.size() / std::max<u32>(c.turns, 1);
        if (stage < 1 || stage > stages || turn >= std::max<u32>(c.turns, 1)) return nullptr;
        return &c.notches[turn * stages + stage - 1];
    };
    if (name.what == "stump") {
        mesh = c.stump;
        look = bark;
    } else if (name.what == "stump_face") {
        mesh = c.stump_face;
        look = cut_wood_look();
    } else if (name.what == "top_face") {
        mesh = c.top_face;
        look = cut_wood_look();
    } else if (name.what == "stump_splinters") {
        mesh = c.stump_splinters;
        look = cut_wood_look();
    } else if (name.what == "top_splinters") {
        mesh = c.top_splinters;
        look = cut_wood_look();
    } else if (name.what == "butt_splinters") {
        mesh = broken.butt_splinters;
        look = cut_wood_look();
    } else if (name.what == "crown_splinters") {
        mesh = broken.crown_splinters;
        look = cut_wood_look();
    } else if (name.what == "log") {
        mesh = geometry::make_log();
        look = bark;
    } else if (name.what == "log_face") {
        mesh = geometry::make_log_ends();
        look = cut_wood_look();
    } else if (const geometry::NotchMeshes* n = stage_of("bark")) {
        mesh = n->bark;
        look = bark;
    } else if (const geometry::NotchMeshes* n2 = stage_of("wood")) {
        mesh = n2->wood;
        look = cut_wood_look();
    } else {
        error = "no such chop mesh (open, top, crown, butt, crown_splinters, butt_splinters, stump, stump_face, top_face, stump_splinters, top_splinters, log, log_face, bark<stage>, wood<stage>, either with t<turn> for a trunk not round)";
        return false;
    }
    assembly.reset();
    return true;
}

namespace {
bool valid_utf8(std::string_view text) {
    for (usize i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const usize more = c < 0x80 ? 0 : (c >= 0xc2 && c < 0xe0) ? 1 : (c >= 0xe0 && c < 0xf0) ? 2 : (c >= 0xf0 && c < 0xf5) ? 3 : 4;
        if (more == 4 || i + more >= text.size() + (more == 0 ? 1 : 0)) return false;
        u32 point = more == 0 ? c : more == 1 ? c & 0x1fu : more == 2 ? c & 0x0fu : c & 0x07u;
        for (usize k = 1; k <= more; ++k) {
            const unsigned char next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xc0u) != 0x80u) return false;
            point = (point << 6) | (next & 0x3fu);
        }
        if ((more == 2 && point < 0x800u) || (more == 3 && point < 0x10000u) || point > 0x10ffffu ||
            (point >= 0xd800u && point <= 0xdfffu)) {
            return false;
        }
        i += more + 1;
    }
    return true;
}
} // namespace

std::string MeshLibrary::box_path(const Vec3& size) {
    const auto mm = [](float side) { return std::to_string(static_cast<u32>(std::clamp(std::round(std::fabs(side) * 1000.0f), 1.0f, k_most_box_mm))); };
    return std::string(k_box_prefix) + mm(size.x) + "x" + mm(size.y) + "x" + mm(size.z);
}

std::optional<Vec3> MeshLibrary::box_size(std::string_view path) {
    if (!path.starts_with(k_box_prefix)) return std::nullopt;
    const char* at = path.data() + k_box_prefix.size();
    const char* const end = path.data() + path.size();
    std::array<u32, 3> mm{};
    for (usize i = 0; i < 3; ++i) {
        if (i > 0 && (at == end || *at++ != 'x')) return std::nullopt;
        if (at == end || *at == '0') return std::nullopt; // (one name a box: no "0012")
        const auto [next, failed] = std::from_chars(at, end, mm[i]);
        if (failed != std::errc{} || static_cast<float>(mm[i]) > k_most_box_mm) return std::nullopt;
        at = next;
    }
    if (at != end) return std::nullopt;
    return Vec3{static_cast<float>(mm[0]) * 0.001f, static_cast<float>(mm[1]) * 0.001f, static_cast<float>(mm[2]) * 0.001f};
}

std::string MeshLibrary::wedge_path(const Wedge& w) {
    const auto mm = [](float side, float least) { return std::to_string(static_cast<u32>(std::clamp(std::round(std::fabs(side) * 1000.0f), least, k_most_box_mm))); };
    // (A height at one end at least: a sliver rounds to a millimetre there, not to no wedge.)
    const bool sliver = std::round(std::fabs(w.from) * 1000.0f) < 1.0f && std::round(std::fabs(w.to) * 1000.0f) < 1.0f;
    std::string path = std::string(k_wedge_prefix) + mm(w.width, 1.0f) + "x" + mm(w.from, 0.0f) + "x" + mm(w.to, sliver ? 1.0f : 0.0f) + "x" + mm(w.depth, 1.0f);
    if (!w.mapped) return path;
    for (usize i = 0; i < 6; ++i) {
        // (Millionths; where the picture starts, c and f, within one repeat; no number: none.)
        double v = std::isfinite(w.uv[i]) ? std::round(std::clamp(w.uv[i], -1000.0, 1000.0) * 1000000.0) : 0.0;
        if (i == 2 || i == 5) v = v - std::floor(v / 1000000.0) * 1000000.0;
        path += (i == 0 ? "~" : "_") + std::to_string(static_cast<i32>(v));
    }
    return path;
}

std::optional<MeshLibrary::Wedge> MeshLibrary::wedge_size(std::string_view path) {
    if (!path.starts_with(k_wedge_prefix)) return std::nullopt;
    const char* at = path.data() + k_wedge_prefix.size();
    const char* const end = path.data() + path.size();
    std::array<u32, 4> mm{};
    for (usize i = 0; i < 4; ++i) {
        if (i > 0 && (at == end || *at++ != 'x')) return std::nullopt;
        if (at == end || (*at == '0' && at + 1 != end && at[1] != 'x')) return std::nullopt; // (one name a wedge: no "0012")
        const auto [next, failed] = std::from_chars(at, end, mm[i]);
        if (failed != std::errc{} || static_cast<float>(mm[i]) > k_most_box_mm) return std::nullopt;
        at = next;
    }
    // (A width and a depth, and a height at one end at least.)
    if (mm[0] == 0 || mm[3] == 0 || (mm[1] == 0 && mm[2] == 0)) return std::nullopt;
    Wedge wedge{static_cast<float>(mm[0]) * 0.001f, static_cast<float>(mm[1]) * 0.001f, static_cast<float>(mm[2]) * 0.001f,
                static_cast<float>(mm[3]) * 0.001f};
    if (at == end) return wedge;
    // Its picture's mapping: six whole numbers (one name a mapping: no "+5", no "007", c and f within a repeat).
    if (*at++ != '~') return std::nullopt;
    for (usize i = 0; i < 6; ++i) {
        if (i > 0 && (at == end || *at++ != '_')) return std::nullopt;
        if (at == end || *at == '+') return std::nullopt;
        const char* const digits = *at == '-' ? at + 1 : at;
        if (digits == end || (*digits == '0' && (digits != at || (digits + 1 != end && digits[1] != '_')))) return std::nullopt;
        i32 value = 0;
        const auto [next, failed] = std::from_chars(at, end, value);
        if (failed != std::errc{} || value < -1000000000 || value > 1000000000) return std::nullopt;
        if ((i == 2 || i == 5) && (value < 0 || value > 999999)) return std::nullopt;
        wedge.uv[i] = static_cast<double>(value) * 0.000001;
        at = next;
    }
    if (at != end) return std::nullopt;
    wedge.mapped = true;
    return wedge;
}

std::optional<std::string> MeshLibrary::stretched_path(std::string_view mesh, Vec3 by, Vec3 about) {
    if (mesh.find(k_stretch_marker) != std::string_view::npos) return std::nullopt;
    u32 parts[3];
    const float factors[3] = {by.x, by.y, by.z};
    for (usize i = 0; i < 3; ++i) {
        const float f = std::isfinite(factors[i]) ? std::clamp(std::fabs(factors[i]), 0.0001f, 10000.0f) : 1.0f;
        parts[i] = static_cast<u32>(std::lround(static_cast<double>(f) * 10000.0));
    }
    if (parts[0] == 10000 && parts[1] == 10000 && parts[2] == 10000) return std::string(mesh);
    std::string path = std::string(mesh) + std::string(k_stretch_marker) + std::to_string(parts[0]) + "x" + std::to_string(parts[1]) + "x" + std::to_string(parts[2]);
    i32 mm[3];
    const float point[3] = {about.x, about.y, about.z};
    for (usize i = 0; i < 3; ++i) mm[i] = std::isfinite(point[i]) ? static_cast<i32>(std::lround(static_cast<double>(std::clamp(point[i], -100000.0f, 100000.0f)) * 1000.0)) : 0;
    if (mm[0] != 0 || mm[1] != 0 || mm[2] != 0) path += "@" + std::to_string(mm[0]) + "_" + std::to_string(mm[1]) + "_" + std::to_string(mm[2]);
    return path;
}

std::optional<MeshLibrary::Stretched> MeshLibrary::stretched_name(std::string_view path) {
    const usize at = path.rfind(k_stretch_marker);
    if (at == std::string_view::npos || at == 0) return std::nullopt;
    const char* from = path.data() + at + k_stretch_marker.size();
    const char* const end = path.data() + path.size();
    u32 parts[3] = {};
    for (usize i = 0; i < 3; ++i) {
        if (i > 0 && (from == end || *from++ != 'x')) return std::nullopt;
        if (from == end || *from == '0') return std::nullopt; // (one name a stretch: no "0012", and none by nothing)
        const auto [next, failed] = std::from_chars(from, end, parts[i]);
        if (failed != std::errc{} || parts[i] == 0 || parts[i] > 100000000u) return std::nullopt;
        from = next;
    }
    if (parts[0] == 10000 && parts[1] == 10000 && parts[2] == 10000) return std::nullopt;
    i32 mm[3] = {};
    if (from != end) {
        if (*from++ != '@') return std::nullopt;
        for (usize i = 0; i < 3; ++i) {
            if (i > 0 && (from == end || *from++ != '_')) return std::nullopt;
            if (from == end || *from == '+') return std::nullopt;
            const char* const digits = *from == '-' ? from + 1 : from;
            if (digits == end || (*digits == '0' && (digits != from || (digits + 1 != end && digits[1] != '_')))) return std::nullopt;
            const auto [next, failed] = std::from_chars(from, end, mm[i]);
            if (failed != std::errc{} || mm[i] < -100000000 || mm[i] > 100000000) return std::nullopt;
            from = next;
        }
        if (from != end || (mm[0] == 0 && mm[1] == 0 && mm[2] == 0)) return std::nullopt;
    }
    return Stretched{std::string(path.substr(0, at)),
                     {static_cast<float>(parts[0]) * 0.0001f, static_cast<float>(parts[1]) * 0.0001f, static_cast<float>(parts[2]) * 0.0001f},
                     {static_cast<float>(mm[0]) * 0.001f, static_cast<float>(mm[1]) * 0.001f, static_cast<float>(mm[2]) * 0.001f}};
}

namespace {
// Stretches `mesh` by `by` along its axes, its picture kept its size and what `about` shows kept (MeshLibrary::k_stretch_marker).
void stretch_keeping_picture(geometry::TriangleMesh& mesh, Vec3 by, Vec3 about) {
    // The picture's run across each corner's faces: how u and v change a metre along x, y and z there (the
    // faces' own, weighed by their size; a corner on a seam is the file's two corners, each with its side's).
    struct Run {
        double u[3] = {}, v[3] = {}, weight = 0.0;
    };
    std::vector<Run> runs(mesh.vertices.size());
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const u32 i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
        if (i0 >= mesh.vertices.size() || i1 >= mesh.vertices.size() || i2 >= mesh.vertices.size()) continue;
        const geometry::Vertex& a = mesh.vertices[i0];
        const geometry::Vertex& b = mesh.vertices[i1];
        const geometry::Vertex& c = mesh.vertices[i2];
        const double e1[3] = {static_cast<double>(b.position.x) - static_cast<double>(a.position.x), static_cast<double>(b.position.y) - static_cast<double>(a.position.y),
                              static_cast<double>(b.position.z) - static_cast<double>(a.position.z)};
        const double e2[3] = {static_cast<double>(c.position.x) - static_cast<double>(a.position.x), static_cast<double>(c.position.y) - static_cast<double>(a.position.y),
                              static_cast<double>(c.position.z) - static_cast<double>(a.position.z)};
        const double g11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2], g12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2],
                     g22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
        const double det = g11 * g22 - g12 * g12; // (four times its area, squared)
        if (!(det > 1e-24) || !std::isfinite(det)) continue;
        const double area = std::sqrt(det);
        const double du1 = static_cast<double>(b.uv.u) - static_cast<double>(a.uv.u), du2 = static_cast<double>(c.uv.u) - static_cast<double>(a.uv.u);
        const double dv1 = static_cast<double>(b.uv.v) - static_cast<double>(a.uv.v), dv2 = static_cast<double>(c.uv.v) - static_cast<double>(a.uv.v);
        // (The run in the triangle's plane: e1 and e2 weighed so that it gives du1 along e1 and du2 along e2.)
        const double au = (g22 * du1 - g12 * du2) / det, bu = (g11 * du2 - g12 * du1) / det;
        const double av = (g22 * dv1 - g12 * dv2) / det, bv = (g11 * dv2 - g12 * dv1) / det;
        for (const u32 i : {i0, i1, i2}) {
            Run& run = runs[i];
            for (usize k = 0; k < 3; ++k) {
                run.u[k] += area * (au * e1[k] + bu * e2[k]);
                run.v[k] += area * (av * e1[k] + bv * e2[k]);
            }
            run.weight += area;
        }
    }
    const double factors[3] = {static_cast<double>(by.x), static_cast<double>(by.y), static_cast<double>(by.z)};
    for (usize i = 0; i < mesh.vertices.size(); ++i) {
        geometry::Vertex& v = mesh.vertices[i];
        const double at[3] = {static_cast<double>(v.position.x) - static_cast<double>(about.x), static_cast<double>(v.position.y) - static_cast<double>(about.y),
                              static_cast<double>(v.position.z) - static_cast<double>(about.z)};
        if (runs[i].weight > 0.0) {
            double du = 0.0, dv = 0.0;
            for (usize k = 0; k < 3; ++k) {
                const double moved = at[k] * (factors[k] - 1.0);
                du += runs[i].u[k] / runs[i].weight * moved;
                dv += runs[i].v[k] / runs[i].weight * moved;
            }
            if (std::isfinite(du) && std::isfinite(dv)) v.uv = {static_cast<float>(static_cast<double>(v.uv.u) + du), static_cast<float>(static_cast<double>(v.uv.v) + dv)};
        }
        v.position = {v.position.x * by.x, v.position.y * by.y, v.position.z * by.z};
        // (A face's normal by the stretch's inverse, what lies along it by the stretch.)
        const Vec3 normal = normalize_or_zero(Vec3{v.normal.x / by.x, v.normal.y / by.y, v.normal.z / by.z});
        if (length(normal) > 0.5f) v.normal = normal;
        const Vec3 tangent = normalize_or_zero(Vec3{v.tangent.x * by.x, v.tangent.y * by.y, v.tangent.z * by.z});
        if (length(tangent) > 0.5f) v.tangent = tangent;
    }
}
} // namespace

std::optional<geometry::ImportResult> MeshLibrary::made_import(std::string_view path) {
    if (const std::optional<Vec3> box = box_size(path)) return box_import(*box);
    if (const std::optional<Wedge> wedge = wedge_size(path)) return wedge_import(*wedge);
    if (const std::optional<Block> block = block_from_path(path); block && block_problem(*block).empty()) return block_import(*block);
    if (const std::optional<Stretched> stretched = stretched_name(path)) {
        const std::filesystem::path file = from_utf8(stretched->mesh);
        geometry::ImportResult read = geometry::is_fbx_path(file) ? geometry::import_fbx_file(file) : geometry::import_gltf_file(file);
        if (!read.ok() || read.skinned) return std::nullopt;
        stretch_keeping_picture(read.mesh, stretched->by, stretched->about);
        return read;
    }
    return std::nullopt;
}

bool MeshLibrary::is_assembly_file(std::string_view path) {
    const std::string_view file = path.substr(0, path.find('|'));
    return file.size() > k_assembly_extension.size() &&
           ascii_lower(file.substr(file.size() - k_assembly_extension.size())) == k_assembly_extension;
}

std::vector<std::string> MeshLibrary::whole_file_paths(std::string_view path, std::string& error) {
    error.clear();
    const std::string file = normalize(path.substr(0, path.find('|')));
    if (path.find('|') != std::string_view::npos || tree_name(path) || path.starts_with(k_assembly_prefix) ||
        path.starts_with(k_box_prefix) || path.starts_with(k_wedge_prefix) || !is_assembly_file(file)) {
        return {normalize(path)};
    }
    std::ifstream in(from_utf8(file), std::ios::binary);
    if (!in) {
        error = "could not open the file";
        return {};
    }
    std::stringstream text;
    text << in.rdbuf();
    const geometry::AssemblyFileResult read = geometry::parse_assembly_file(text.str());
    if (!read.error.empty()) {
        error = read.error;
        return {};
    }
    // A material's name is the rest of a mesh path and a kit piece's name: one that neither can
    // carry is said here (a kit of it would save and not load again, or load another material).
    std::vector<std::string> paths;
    const std::vector<std::string> materials = geometry::assembly_materials(read.file);
    for (usize i = 0; i < materials.size(); ++i) {
        const std::string& material = materials[i];
        if (material.empty()) {
            if (i != 0) {
                error = "some parts name a material and later ones none (a file whole needs a name for each, or none first)";
                return {};
            }
            paths.push_back(file);
            continue;
        }
        const char* wrong = nullptr;
        if (material.size() > world::k_max_name_bytes) wrong = "is longer than a name may be";
        else if (!valid_utf8(material)) wrong = "is not UTF-8 text";
        else if (material.find_first_of("\\/#|") != std::string::npos) wrong = "has one of \\ / # |";
        else if (std::any_of(material.begin(), material.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; })) wrong = "has a control character";
        if (wrong != nullptr) {
            error = "material " + std::to_string(i + 1) + " of its parts' " + wrong;
            return {};
        }
        paths.push_back(file + "|" + material);
    }
    if (paths.empty()) paths.push_back(file);
    return paths;
}

std::string MeshLibrary::normalize(std::string_view path) {
    if (tree_name(path) || path.starts_with(k_assembly_prefix)) return std::string(path);
    std::string slashes(path);
    std::replace(slashes.begin(), slashes.end(), '\\', '/');
    return to_utf8(from_utf8(slashes).lexically_normal());
}

void MeshLibrary::normalize_animations(std::vector<world::CharacterAnimations>& lists) {
    std::map<std::string, std::vector<std::string>> by_mesh;
    for (const world::CharacterAnimations& c : lists) {
        std::vector<std::string>& files = by_mesh[normalize(c.mesh)];
        for (const std::string& f : c.files) {
            std::string file = normalize(f);
            if (std::find(files.begin(), files.end(), file) == files.end()) files.push_back(std::move(file));
        }
    }
    lists.clear();
    for (auto& [mesh, files] : by_mesh) lists.push_back({mesh, std::move(files)});
}

const MeshLibrary::Mesh* MeshLibrary::find(std::string_view path) const {
    return find_normalized(normalize(path));
}

const MeshLibrary::Mesh* MeshLibrary::find_normalized(const std::string& path) const {
    const auto it = m_by_path.find(path);
    return it == m_by_path.end() ? nullptr : it->second;
}

// What an assembly's chop meshes are made from: the assembly as read and its trunk cut, held by
// the import they belong to (never written once made: several threads read it).
struct MeshLibrary::ChopWork {
    std::shared_ptr<const AssemblySource> assembly;
    std::shared_ptr<const ChopSource> cut;
};

// An import with all that takes time done and nothing of the library or the renderer touched:
// made on any thread (prepare), given to both on the main one (commit).
struct MeshLibrary::Prepared {
    std::string path;
    std::string error; // not empty: it failed, and nothing else here counts
    std::unique_ptr<Mesh> mesh; // its record, without the renderer's ids, its skin and its chop meshes
    std::shared_ptr<Skinned> skinned; // still to be given the clips of its animation files
    std::shared_ptr<render::PreparedMesh> whole; // null without a renderer
    std::vector<std::shared_ptr<render::PreparedMesh>> parts;          // of mesh->parts, in their order
    bool assembly = false;
    std::vector<std::shared_ptr<render::PreparedMesh>> assembly_parts;
    std::vector<geometry::AssemblyPlacement> placements;
    float far_error = 0.0f;
    // A choppable assembly: its chop meshes, by what each is, in the order chop_whats gives.
    bool choppable = false;
    u32 turns = 1;
    float break_at = 0.0f; // Mesh::Chop::break_at
    std::vector<std::pair<std::string, std::unique_ptr<Prepared>>> chops;
    std::string steps; // how long each step took
    float seconds = 0.0f;
    // Handed to the renderer so far (upload_next); `up`: all of it.
    usize chops_up = 0;
    usize parts_up = 0;
    usize skins_up = 0;
    bool placed = false;
    bool up = false;
    float handing = 0.0f; // seconds of the main thread's
};

struct MeshLibrary::Job {
    std::string path;
    bool again = false;
    std::chrono::steady_clock::time_point asked = std::chrono::steady_clock::now();
    std::atomic<bool> stop{false};
    std::atomic<u32> made{0}, meshes{0};
    std::unique_ptr<Prepared> prepared;            // made, being handed over
    bool done = false;
    Loaded loaded;
    std::optional<CutAsk> cut; // a cut and its pieces (cut_later), not a file
    std::shared_ptr<const CutMade> cut_made; // written by its thread, read once `making` is there
    std::filesystem::file_time_type written{};
    std::uintmax_t bytes = 0;
    bool alone = false; // no other beside it (known once it starts)
    float seconds = 0.0f;                          // done: what it took
    std::chrono::steady_clock::time_point ended{};
    bool ahead = false; // nobody waits for it yet: after all that is waited for
    bool up = false;    // in poll: the renderer has all of it
    bool waking = false; // a resting mesh read again (wake): its stretches are not read again with it
    // Not valid: waiting for its turn, or made. (Last: its end waits for the thread, which uses the rest.)
    std::future<std::unique_ptr<Prepared>> making;
    ~Job() { stop.store(true); } // (its future's own end waits for the thread)
};

void MeshLibrary::give_model(const std::string& path) {
    if (!is_model_path(path) || !m_model_source) return;
    {
        const std::lock_guard lock(m_models_mutex);
        if (m_models.contains(path)) return;
    }
    std::optional<geometry::ImportResult> made = m_model_source(path);
    if (!made) return;
    const std::lock_guard lock(m_models_mutex);
    if (!m_models.emplace(path, std::make_shared<const geometry::ImportResult>(std::move(*made))).second) return;
    // Every edit is a new version: only the newest are kept (a version is needed only until its mesh is made, and
    // the model source makes the scene's own again if asked).
    m_model_order.push_back(path);
    while (m_model_order.size() > k_kept_models) {
        m_models.erase(m_model_order.front());
        m_model_order.pop_front();
    }
}

std::shared_ptr<const geometry::ImportResult> MeshLibrary::given_model(const std::string& path) const {
    const std::lock_guard lock(m_models_mutex);
    const auto it = m_models.find(path);
    return it == m_models.end() ? nullptr : it->second;
}

void MeshLibrary::superseded(const std::string& path, const world::Scene& scene) {
    if (!is_model_path(path) && !is_block_path(path)) return;
    std::erase(m_superseded, path);
    m_superseded.push_back(path);
    if (m_superseded.size() < k_spare_made * 2) return;
    // (All but the newest at once: one look through the scene for many.)
    const auto keep = m_superseded.end() - static_cast<std::ptrdiff_t>(k_spare_made);
    std::unordered_set<std::string_view> old(m_superseded.begin(), keep);
    const auto used = [&](const std::string& mesh) {
        if (mesh.starts_with('@')) old.erase(mesh);
    };
    for (const world::Entity& e : scene.entities()) used(e.mesh);
    for (const world::Kit& k : scene.kits) {
        for (const world::KitPiece& p : k.pieces) used(p.mesh);
    }
    for (const world::ScatterLayer& l : scene.scatter) {
        for (const world::ScatterItem& i : l.items) used(i.mesh);
    }
    for (const world::BuildingSet& s : scene.building_sets) {
        for (const world::BuildingPiece& p : s.pieces) used(p.mesh);
    }
    for (const world::Prefab& p : scene.prefabs) {
        for (const world::Entity& e : p.parts) used(e.mesh);
    }
    bool any = false;
    for (const std::string_view one : old) {
        const std::string file(one);
        forget_loading(file);
        if (job(file) != nullptr) continue; // (on its way: somebody asked for it)
        const auto it = m_by_path.find(file);
        if (it == m_by_path.end()) continue;
        release(*it->second);
        std::erase_if(m_meshes, [&](const std::unique_ptr<Mesh>& m) { return m.get() == it->second; });
        m_by_path.erase(it);
        any = true;
    }
    m_superseded.erase(m_superseded.begin(), keep);
    if (any) ++m_made_version;
}

MeshLibrary::Loaded MeshLibrary::load_made(std::string_view path) {
    m_making_quietly = (is_model_path(path) || is_block_path(path)) && job(std::string(path)) == nullptr;
    const Loaded out = load(path);
    m_making_quietly = false;
    return out;
}

MeshLibrary::Loaded MeshLibrary::load(std::string_view path) {
    give_model(normalize(path));
    if (path.starts_with('@')) std::erase(m_superseded, path); // (drawn again)
    if (const Mesh* mesh = find(path); mesh != nullptr && !mesh->resting) {
        return {mesh, {}};
    }
    const std::string file = normalize(path);
    if (Mesh* const resting = const_cast<Mesh*>(find_normalized(file)); resting != nullptr) {
        // Put to rest: read again now, over its entry (one on its way is finished instead).
        if (Job* const on_its_way = job(file); on_its_way != nullptr && !on_its_way->done) return finish(*on_its_way);
        forget_loading(file);
        const Loaded woken = import(file, resting);
        if (woken.mesh == nullptr) log_warning("editor", file + ": could not be read again after resting: " + woken.error);
        return woken;
    }
    // (On its way already: what is made of it is not made twice.)
    if (Job* const on_its_way = job(file); on_its_way != nullptr && !on_its_way->done) return finish(*on_its_way);
    forget_loading(file); // (it failed before: tried again now)
    return import(file, nullptr);
}

MeshLibrary::Loaded MeshLibrary::reload(std::string_view path) {
    const std::string file = normalize(path);
    give_model(file);
    // (One on its way may have read the file before it changed: let go, and read anew.)
    let_go(file);
    const Loaded again = import(file, const_cast<Mesh*>(find_normalized(file)));
    // Its stretches (a building piece's cuts: k_stretch_marker) are the file's too: made again from it as it is now.
    std::vector<std::string> stretches;
    for (const std::unique_ptr<Mesh>& m : m_meshes) {
        if (const std::optional<Stretched> of = stretched_name(m->path); of && of->mesh == file) stretches.push_back(m->path);
    }
    if (!stretches.empty()) forget_cuts();
    for (const std::string& stretch : stretches) {
        let_go(stretch);
        const Loaded made = import(stretch, const_cast<Mesh*>(find_normalized(stretch)));
        if (made.mesh == nullptr) log_warning("editor", stretch + ": not made again from its file: " + made.error);
    }
    if (!stretches.empty()) forget_cuts();
    // (And those on their way, which may have read it before it changed.)
    std::vector<std::string> on_their_way;
    for (const std::unique_ptr<Job>& j : m_jobs) {
        if (const std::optional<Stretched> of = stretched_name(j->path); of && of->mesh == file && !j->done) on_their_way.push_back(j->path);
    }
    for (const std::string& stretch : on_their_way) {
        let_go(stretch);
        (void)load_later(stretch, true);
    }
    return again;
}

void MeshLibrary::read_file_objects(const std::string& file, std::span<const std::string> objects, bool reload) {
    const std::string base = normalize(file);
    std::vector<std::string> wanted;
    for (const std::string& o : objects) {
        const std::string path = base + "|" + o;
        if ((reload || find(path) == nullptr) && !m_read_objects.contains(path)) wanted.push_back(o);
    }
    if (wanted.empty()) return;
    std::vector<geometry::ImportResult> read = geometry::import_gltf_nodes(from_utf8(base), wanted);
    for (usize i = 0; i < wanted.size(); ++i) m_read_objects[base + "|" + wanted[i]] = std::move(read[i]);
}

// "<file>#cut/<style>/<pieces>/<under>/<seed>/<stamp>/<piece>": what is asked, and which piece.
std::optional<MeshLibrary::CutAsk> cut_name(std::string_view path, u32& piece, std::string& error) {
    const usize at = path.rfind(MeshLibrary::k_cut_marker);
    if (at == std::string_view::npos) return std::nullopt;
    MeshLibrary::CutAsk ask;
    ask.file = std::string(path.substr(0, at));
    std::vector<std::string_view> parts;
    std::string_view rest = path.substr(at + MeshLibrary::k_cut_marker.size());
    for (usize slash = rest.find('/'); slash != std::string_view::npos; slash = rest.find('/')) {
        parts.push_back(rest.substr(0, slash));
        rest = rest.substr(slash + 1);
    }
    parts.push_back(rest);
    const auto number = [](std::string_view text, auto& out, int base) {
        const auto [end, failed] = std::from_chars(text.data(), text.data() + text.size(), out, base);
        // (As it is written: "04" would be another name for 4.)
        return failed == std::errc{} && end == text.data() + text.size() && !text.empty() && (base == 16 || text.size() == 1 || text[0] != '0');
    };
    // (The style, and what a person said it is made of: "chunks" or "chunks+stone".)
    const std::string_view style = parts[0].substr(0, parts[0].find('+'));
    if (style.size() < parts[0].size()) {
        ask.made_of = world::surface_from_string(parts[0].substr(style.size() + 1));
        if (!ask.made_of) parts.clear();
    }
    if (parts.size() != 6 || !geometry::break_style_from_string(style, ask.style) || !number(parts[1], ask.pieces, 10) ||
        !number(parts[2], ask.under, 10) || !number(parts[3], ask.seed, 10) || !number(parts[4], ask.stamp, 16) || ask.stamp == 0 ||
        !number(parts[5], piece, 10)) {
        error = "not a cut piece's name (\"<file>#cut/<style>[+<surface>]/<pieces>/<under>/<seed>/<stamp>/<piece>\")";
        return MeshLibrary::CutAsk{};
    }
    return ask;
}

namespace {

// One material's triangles of a mesh of several, as clusters. `seams`: which of its corners lie
// on seams, if asked for.
geometry::ClusterMesh part_clusters_of(const geometry::TriangleMesh& mesh, const std::vector<u16>& materials, u16 material,
                                       const std::vector<u8>& seam_vertices, std::vector<u8>* seams = nullptr) {
    // Where it meets the other parts it keeps every corner at every level, so
    // the parts never crack apart however coarse each is drawn.
    std::vector<u8> on = geometry::part_seams(mesh, materials, material, seam_vertices);
    // (A corner where two parts meet grows one way in both: the whole mesh's
    // normals count there, or a hard edge between two materials would open.)
    geometry::ClusterMesh made =
        geometry::build_clusters(geometry::part_of(mesh, materials, material), on, geometry::Growing{true, mesh.vertices});
    if (seams != nullptr) *seams = std::move(on);
    return made;
}

// The files read to be cut and the cuts made, kept while a kit's or a scene's pieces are asked for
// one after another (forget_cuts lets them go): a few of each, the oldest gone first.
// What a file is on the disk: when written and how long (nothing for one that is not there).
std::pair<std::filesystem::file_time_type, std::uintmax_t> on_disk(const std::string& file) {
    std::error_code error;
    const std::filesystem::path path = from_utf8(file);
    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    if (error) return {};
    const auto written = std::filesystem::last_write_time(path, error);
    return error ? std::pair<std::filesystem::file_time_type, std::uintmax_t>{} : std::pair{written, bytes};
}

// The file a mesh of this name is read from ("file|object", a stretch: its file).
std::string file_of(const std::string& path) {
    if (const std::optional<MeshLibrary::Stretched> of = MeshLibrary::stretched_name(path)) return of->mesh;
    return path.substr(0, path.find('|'));
}
struct CutSource {
    std::string file;
    u64 stamp = 0;
    std::shared_ptr<const geometry::ImportResult> read;
    std::pair<std::filesystem::file_time_type, std::uintmax_t> disk; // as it was read
};
constexpr usize k_cuts_kept = 4;
constexpr usize k_cut_hulls = 12; // convex parts of a piece, at most (world::k_max_hull_parts)
static_assert(k_cut_hulls <= world::k_max_hull_parts);
std::mutex g_cut_mutex;
std::condition_variable g_cut_read;     // one of these is read
std::vector<std::string> g_cut_reading; // files being read now, on whichever thread
std::vector<CutSource> g_cut_sources;
std::vector<std::shared_ptr<const MeshLibrary::CutMade>> g_cuts;

u64 stamp_of(const geometry::TriangleMesh& mesh, const std::vector<u16>& materials) {
    u64 h = 1469598103934665603ull ^ geometry::k_cut_version;
    const auto add = [&h](const void* data, usize bytes) {
        const u8* p = static_cast<const u8*>(data);
        usize i = 0;
        for (; i + 8 <= bytes; i += 8) {
            u64 v;
            std::memcpy(&v, p + i, 8);
            h = (h ^ v) * 1099511628211ull;
            h ^= h >> 29;
        }
        for (; i < bytes; ++i) h = (h ^ p[i]) * 1099511628211ull;
        h = (h ^ bytes) * 1099511628211ull;
    };
    static_assert(sizeof(geometry::Vertex) == 48); // (no padding)
    add(mesh.vertices.data(), mesh.vertices.size() * sizeof(geometry::Vertex));
    add(mesh.indices.data(), mesh.indices.size() * sizeof(u32));
    add(materials.data(), materials.size() * sizeof(u16));
    return h == 0 ? 1 : h;
}

// A mesh file as it is to be cut, read once for all that ask. Empty `read` with why.
CutSource cut_source(const std::string& file, bool fresh, std::string& error) {
    const auto disk = on_disk(file); // (before it is read: one written meanwhile is read again)
    // (Several cuts of one file are made side by side: one reads it, the others wait for that.)
    {
        std::unique_lock<std::mutex> lock(g_cut_mutex);
        g_cut_read.wait(lock, [&] { return std::find(g_cut_reading.begin(), g_cut_reading.end(), file) == g_cut_reading.end(); });
        if (!fresh) {
            for (const CutSource& s : g_cut_sources)
                if (s.file == file && s.disk == disk) return s;
        }
        g_cut_reading.push_back(file);
    }
    struct Done {
        const std::string& file;
        ~Done() {
            {
                const std::lock_guard<std::mutex> lock(g_cut_mutex);
                std::erase(g_cut_reading, file);
            }
            g_cut_read.notify_all();
        }
    } const done{file};
    const std::optional<Vec3> box = MeshLibrary::box_size(file);
    if (!box && (file.find('|') != std::string::npos || file.find(MeshLibrary::k_cut_marker) != std::string::npos ||
        file.find(MeshLibrary::k_chop_marker) != std::string::npos || file.starts_with('@') || MeshLibrary::is_assembly_file(file))) {
        error = "only a mesh file is cut (not an object of one, an assembly or a tree)";
        return {};
    }
    const std::filesystem::path path = from_utf8(file);
    auto read = std::make_shared<geometry::ImportResult>(box ? box_import(*box) : geometry::is_fbx_path(path) ? geometry::import_fbx_file(path) : geometry::import_gltf_file(path));
    if (!read->ok()) {
        error = read->error;
        return {};
    }
    if (read->skinned) {
        error = "a skinned mesh does not break (cut a still one)";
        return {};
    }
    CutSource source{file, stamp_of(read->mesh, read->triangle_materials), read, disk};
    const std::lock_guard<std::mutex> lock(g_cut_mutex);
    std::erase_if(g_cut_sources, [&](const CutSource& s) { return s.file == file; });
    if (g_cut_sources.size() >= k_cuts_kept) g_cut_sources.erase(g_cut_sources.begin());
    g_cut_sources.push_back(source);
    return source;
}

// A box cut as glass: its cut faces are a part of their own (MeshLibrary::cut).
// (Not one said to be of something else and cut in shards all the same.)
bool glass_edged(const MeshLibrary::CutAsk& ask) {
    return ask.style == geometry::BreakStyle::shards && (!ask.made_of || *ask.made_of == world::Surface::glass) && MeshLibrary::box_size(ask.file).has_value();
}
// A shard of such a box under this long has no edge part: a sliver's edge is not seen, and it would be one more thing drawn.
constexpr float k_least_edged = 0.05f; // metres

// The piece's materials in use, most triangles first (at a tie the file's order, none last), as
// an import lists them.
std::vector<MeshLibrary::CutMade::Piece::Part> parts_of(const std::vector<u16>& materials) {
    std::map<u16, u32> count; // (none is the largest number)
    for (const u16 m : materials) ++count[m];
    std::vector<MeshLibrary::CutMade::Piece::Part> parts;
    for (const auto& [material, triangles] : count) {
        parts.emplace_back();
        parts.back().material = material;
        parts.back().triangles = triangles;
    }
    std::stable_sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.triangles > b.triangles; });
    return parts;
}

// This thread makes meshes in the background (MeshLibrary::start): those it asks to help are few and behind the frame's.
thread_local bool t_background = false;

// Cuts and makes every piece ready: its middle, hulls, material and clusters.
bool make_cut(const geometry::ImportResult& read, u16 inside, MeshLibrary::CutMade& made, std::string& error) {
    // (Asked for by hand the person waits for it: on every core but one.)
    JobSystem jobs(t_background ? 2 : 0, t_background ? JobSystem::Pace::deferred : JobSystem::Pace::normal);
    const MeshLibrary::CutAsk& ask = made.ask;
    geometry::CutResult cut = geometry::cut_mesh(read.mesh, read.triangle_materials, inside, ask.style, ask.pieces, ask.under, ask.seed, &jobs);
    if (!cut.ok()) {
        error = cut.error;
        return false;
    }
    const geometry::Roughen rough(read.mesh, ask.style);
    made.open_pieces = cut.open_pieces;
    made.pieces.resize(cut.pieces.size());
    jobs.parallel_for(made.pieces.size(), 1, [&](usize begin, usize end) {
        for (usize i = begin; i < end; ++i) {
            geometry::CutPiece& c = cut.pieces[i];
            MeshLibrary::CutMade::Piece& p = made.pieces[i];
            p.parent = c.parent;
            p.level = c.level;
            Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
            Vec3 high = low * -1.0f;
            for (const u32 v : c.mesh.indices) {
                const Vec3& q = c.mesh.vertices[v].position;
                low = {std::min(low.x, q.x), std::min(low.y, q.y), std::min(low.z, q.z)};
                high = {std::max(high.x, q.x), std::max(high.y, q.y), std::max(high.z, q.z)};
            }
            p.middle = (low + high) * 0.5f;
            if (glass_edged(ask) && std::max({high.x - low.x, high.y - low.y, high.z - low.z}) < k_least_edged) {
                for (u16& m : c.triangle_materials) m = m == inside ? u16{0} : m;
            }
            // (Its hulls without its teeth: those of two pieces that meet would reach into each other.)
            geometry::TriangleMesh smooth = c.mesh;
            for (geometry::Vertex& v : smooth.vertices) v.position = v.position - p.middle;
            for (const std::vector<Vec3>& part : geometry::convex_parts(smooth, k_cut_hulls)) {
                if (part.size() < 4) continue;
                p.hull_parts.push_back(static_cast<u32>(part.size()));
                p.hull.insert(p.hull.end(), part.begin(), part.end());
            }
            if (p.hull_parts.size() == 1) p.hull_parts.clear();
            // (Before its middle is taken off: two that meet read the same places to the last bit.)
            rough.apply(c.mesh, c.triangle_materials, inside);
            for (geometry::Vertex& v : c.mesh.vertices) v.position = v.position - p.middle;
            // What most of its outside is of.
            std::vector<double> area(static_cast<usize>(inside) + 1, 0.0);
            for (usize t = 0; t < c.triangle_materials.size(); ++t) {
                const u16 m = c.triangle_materials[t];
                if (m >= inside) continue;
                const Vec3& a = c.mesh.vertices[c.mesh.indices[t * 3]].position;
                area[m] += static_cast<double>(length(cross(c.mesh.vertices[c.mesh.indices[t * 3 + 1]].position - a, c.mesh.vertices[c.mesh.indices[t * 3 + 2]].position - a)));
            }
            const auto most = std::max_element(area.begin(), area.end());
            p.material = *most > 0.0 ? static_cast<u16>(most - area.begin()) : inside;
            p.parts = parts_of(c.triangle_materials);
            if (p.parts.size() >= 2) {
                const std::vector<u8> seam_vertices = geometry::seam_vertices(c.mesh, c.triangle_materials);
                for (MeshLibrary::CutMade::Piece::Part& part : p.parts) part.clusters = part_clusters_of(c.mesh, c.triangle_materials, part.material, seam_vertices);
            }
            p.clusters = geometry::build_clusters(c.mesh);
            c = {}; // (its triangles are in the clusters now)
        }
    });
    // (Cut from the middle of a wall, with no outside: what it was cut from is of. The busiest else.)
    for (MeshLibrary::CutMade::Piece& p : made.pieces)
        if (p.material == inside) p.material = p.parent < made.pieces.size() && made.pieces[p.parent].material != inside ? made.pieces[p.parent].material : u16{0};
    return true;
}

// A cut kept on disk. The name says all it was made by (what the file's triangles were and the
// cutter's version are in the stamp); its last eight bytes are the rest's checksum.
constexpr u32 k_kept_cut_version = 1; // the layout, and what make_cut works out beside the cut
struct KeptCut {
    u32 version = k_kept_cut_version;
    u32 pieces = 0;
    u32 open_pieces = 0;
    u32 materials = 0;
};
struct KeptPiece {
    u32 parent = 0;
    u32 level = 0;
    Vec3 middle;
    u32 material = 0;
    u32 hull = 0;
    u32 hull_parts = 0;
    u32 parts = 0;
};
static_assert(sizeof(KeptCut) == 16 && sizeof(KeptPiece) == 36);

std::string kept_cut_name(const MeshLibrary::CutAsk& ask) {
    std::array<char, 16> stamp{};
    const auto end = std::to_chars(stamp.data(), stamp.data() + stamp.size(), ask.stamp, 16);
    return "cut-" + std::string(geometry::to_string(ask.style)) + "-" + std::to_string(ask.pieces) + "-" + std::to_string(ask.under) + "-" +
           std::to_string(ask.seed) + "-" + std::string(stamp.data(), end.ptr) + "-" + std::to_string(geometry::k_cluster_build_version) + "-" +
           std::to_string(k_kept_cut_version);
}

void put_bytes(std::vector<u8>& out, const void* data, usize bytes) {
    const u8* p = static_cast<const u8*>(data);
    out.insert(out.end(), p, p + bytes);
}
template <typename T>
bool take_item(std::span<const u8>& in, T& item) {
    if (in.size() < sizeof(T)) return false;
    std::memcpy(&item, in.data(), sizeof(T));
    in = in.subspan(sizeof(T));
    return true;
}
template <typename T>
bool take_items(std::span<const u8>& in, usize count, std::vector<T>& items) {
    if (count > in.size() / sizeof(T)) return false;
    items.resize(count);
    if (count > 0) std::memcpy(items.data(), in.data(), count * sizeof(T));
    in = in.subspan(count * sizeof(T));
    return true;
}
void put_clusters(std::vector<u8>& out, const geometry::ClusterMesh& mesh) {
    const std::vector<u8> bytes = ClusterCache::pack(mesh);
    const u64 size = bytes.size();
    put_bytes(out, &size, sizeof(size));
    put_bytes(out, bytes.data(), bytes.size());
}
bool take_clusters(std::span<const u8>& in, geometry::ClusterMesh& mesh) {
    u64 size = 0;
    if (!take_item(in, size) || size > in.size() || !ClusterCache::unpack(in.first(static_cast<usize>(size)), mesh)) return false;
    in = in.subspan(static_cast<usize>(size));
    return true;
}

std::vector<u8> pack_cut(const MeshLibrary::CutMade& made, u16 inside) {
    std::vector<u8> out;
    KeptCut head;
    head.pieces = static_cast<u32>(made.pieces.size());
    head.open_pieces = made.open_pieces;
    head.materials = inside;
    put_bytes(out, &head, sizeof(head));
    for (const MeshLibrary::CutMade::Piece& p : made.pieces) {
        const KeptPiece k{p.parent, p.level, p.middle, p.material, static_cast<u32>(p.hull.size()), static_cast<u32>(p.hull_parts.size()),
                          static_cast<u32>(p.parts.size())};
        put_bytes(out, &k, sizeof(k));
        put_bytes(out, p.hull.data(), p.hull.size() * sizeof(Vec3));
        put_bytes(out, p.hull_parts.data(), p.hull_parts.size() * sizeof(u32));
        put_clusters(out, p.clusters);
        for (const MeshLibrary::CutMade::Piece::Part& part : p.parts) {
            const std::array<u32, 2> about{part.material, part.triangles};
            put_bytes(out, about.data(), sizeof(about));
            if (p.parts.size() >= 2) put_clusters(out, part.clusters);
        }
    }
    const u64 sum = ClusterCache::checksum(out);
    put_bytes(out, &sum, sizeof(sum));
    return out;
}

// False (and `made` without pieces) for no bytes, or bytes that are not a cut of this file: it is
// then cut anew.
bool unpack_cut(std::span<const u8> in, u16 inside, MeshLibrary::CutMade& made) {
    const auto bad = [&made] {
        made.pieces.clear();
        made.open_pieces = 0;
        return false;
    };
    if (in.size() < sizeof(u64)) return bad();
    u64 sum = 0;
    std::memcpy(&sum, in.data() + in.size() - sizeof(sum), sizeof(sum));
    in = in.first(in.size() - sizeof(sum));
    if (ClusterCache::checksum(in) != sum) return bad();
    KeptCut head;
    if (!take_item(in, head) || head.version != k_kept_cut_version || head.materials != inside || head.pieces < 2 ||
        head.pieces > in.size() / sizeof(KeptPiece) || head.open_pieces > head.pieces) {
        return bad();
    }
    made.pieces.resize(head.pieces);
    made.open_pieces = head.open_pieces;
    for (u32 i = 0; i < head.pieces; ++i) {
        MeshLibrary::CutMade::Piece& p = made.pieces[i];
        KeptPiece k;
        if (!take_item(in, k)) return bad();
        if ((k.parent != geometry::k_cut_no_parent && k.parent >= i) || k.level < 1 || k.level > 2 || k.material > inside || k.parts == 0 ||
            k.parts > usize{inside} + 2 || k.hull_parts > k_cut_hulls || !std::isfinite(k.middle.x + k.middle.y + k.middle.z)) {
            return bad();
        }
        p.parent = k.parent;
        p.level = k.level;
        p.middle = k.middle;
        p.material = static_cast<u16>(k.material);
        if (!take_items(in, k.hull, p.hull) || !take_items(in, k.hull_parts, p.hull_parts) || !take_clusters(in, p.clusters)) return bad();
        for (const Vec3& q : p.hull)
            if (!std::isfinite(q.x + q.y + q.z)) return bad();
        u64 points = 0;
        for (const u32 n : p.hull_parts) points += n;
        if (!p.hull_parts.empty() && points != p.hull.size()) return bad();
        p.parts.resize(k.parts);
        for (MeshLibrary::CutMade::Piece::Part& part : p.parts) {
            std::array<u32, 2> about{};
            if (!take_item(in, about) || (about[0] > inside && about[0] != geometry::k_default_material) || about[1] == 0) return bad();
            part.material = static_cast<u16>(about[0]);
            part.triangles = about[1];
            if (k.parts >= 2 && !take_clusters(in, part.clusters)) return bad();
        }
    }
    return in.empty() || bad();
}

} // namespace

std::optional<MeshLibrary::CutAsk> MeshLibrary::cut_ask(std::string_view path) {
    u32 piece = 0;
    std::string why;
    std::optional<CutAsk> ask = cut_name(path, piece, why);
    return ask && why.empty() ? ask : std::nullopt;
}

std::string MeshLibrary::cut_path(const CutAsk& ask, u32 piece) {
    std::array<char, 16> stamp{};
    const auto end = std::to_chars(stamp.data(), stamp.data() + stamp.size(), ask.stamp, 16);
    return ask.file + std::string(k_cut_marker) + geometry::to_string(ask.style) +
           (ask.made_of ? "+" + std::string(world::to_string(*ask.made_of)) : std::string()) + "/" + std::to_string(ask.pieces) + "/" +
           std::to_string(ask.under) + "/" + std::to_string(ask.seed) + "/" + std::string(stamp.data(), end.ptr) + "/" + std::to_string(piece);
}

u64 MeshLibrary::cut_stamp(const std::string& file) {
    std::string ignored;
    return cut_source(normalize(file), false, ignored).stamp;
}

void MeshLibrary::forget_cuts() {
    const std::lock_guard<std::mutex> lock(g_cut_mutex);
    g_cut_sources.clear();
    g_cuts.clear();
}

std::shared_ptr<const MeshLibrary::CutMade> MeshLibrary::cut(const CutAsk& asked, bool fresh, std::string& error) {
    CutAsk ask = asked;
    ask.file = normalize(ask.file);
    if (fresh) {
        const std::lock_guard<std::mutex> lock(g_cut_mutex);
        std::erase_if(g_cuts, [&](const auto& c) { return c->ask.file == ask.file; }); // (their looks may be the old file's)
    }
    const CutSource source = cut_source(ask.file, fresh, error);
    if (source.read == nullptr) return nullptr;
    if (ask.stamp != 0 && ask.stamp != source.stamp) {
        error = "its file has changed since it was cut (make the kit again: create_kit with replace)";
        return nullptr;
    }
    ask.stamp = source.stamp;
    {
        const std::lock_guard<std::mutex> lock(g_cut_mutex);
        for (const auto& c : g_cuts)
            if (c->ask == ask) return c;
    }
    auto made = std::make_shared<CutMade>();
    made->ask = ask;
    made->source = source.read;
    {
        Vec3 lo{1.0e30f, 1.0e30f, 1.0e30f}, hi{-1.0e30f, -1.0e30f, -1.0e30f};
        for (const geometry::Vertex& v : source.read->mesh.vertices) {
            lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
            hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
        }
        made->grain_up = hi.y - lo.y >= std::max(hi.x - lo.x, hi.z - lo.z);
    }
    const geometry::ImportResult& read = *source.read;
    if (read.materials.size() + 1 >= geometry::k_default_material) {
        error = "too many materials to give the cut faces one of their own";
        return nullptr;
    }
    // A box's cut faces are of what the box is of, but for glass (cut in shards: a pane, a mirror): its
    // shards' edges are a part of their own, "Inside Glass", clear glass whatever the pane was given
    // (a mirror's silver is on its face, not through it), so lying shards show their edges.
    const u16 inside = box_size(ask.file) && !glass_edged(ask) ? u16{0} : static_cast<u16>(read.materials.size());
    const std::string kept_name = kept_cut_name(ask);
    if (!unpack_cut(m_clusters.kept(kept_name), inside, *made)) {
        const auto start = std::chrono::steady_clock::now();
        if (!make_cut(read, inside, *made, error)) return nullptr;
        const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        m_clusters.keep(kept_name, pack_cut(*made, inside));
        log_info("editor", "cut " + ask.file + " into " + std::to_string(made->pieces.size()) + " pieces (" + geometry::to_string(ask.style) +
                               ", " + std::to_string(seconds) + " s)");
    }
    std::shared_ptr<const CutMade> out = made;
    const std::lock_guard<std::mutex> lock(g_cut_mutex);
    if (g_cuts.size() >= k_cuts_kept) g_cuts.erase(g_cuts.begin());
    g_cuts.push_back(out);
    return out;
}

namespace {

// A cut piece as an import of its own, its triangles already in clusters: its materials (the
// file's in use and "Inside", the cut faces' (what such a thing shows broken: broken_look; else a copy
// of the look its outside has; named for it)),
// most triangles first, as its parts are.
// `inside`: the cut faces' place in that list (unchanged with none).
geometry::ImportResult cut_piece_import(const MeshLibrary::CutMade& made, u32 piece, std::optional<u16>& inside) {
    geometry::ImportResult out;
    out.has_uvs = made.source->has_uvs;
    const MeshLibrary::CutMade::Piece& p = made.pieces[piece];
    const std::vector<geometry::ImportedMaterial>& file = made.source->materials;
    bool broken = false; // (its cut faces are drawn with images of their own)
    for (const MeshLibrary::CutMade::Piece::Part& part : p.parts) {
        if (part.material == geometry::k_default_material) {
            out.default_material_triangles = part.triangles;
            continue;
        }
        const u16 of = part.material < file.size() ? part.material : p.material;
        geometry::ImportedMaterial m = of < file.size() ? file[of] : geometry::ImportedMaterial{};
        if (part.material == file.size()) {
            if (glass_edged(made.ask)) {
                // (Clear and named as glass: read as see-through glass, as a file's window is.)
                m = {};
                m.name = "Glass";
                m.blended = true;
                m.alpha = 0.15f;
            }
            const std::string_view images[] = {m.base_color_image.path, m.normal_image.path, m.roughness_metal_image.path};
            const bool glass = clear_shell(m) && named_as_glass(m.name);
            const world::Surface surface =
                made.ask.made_of ? *made.ask.made_of
                                 : world::guess_surface(m.name, images, m.says_metallic && !m.names_roughness_metal && m.metallic_image.empty() ? m.metallic : 0.0f, glass);
            inside = static_cast<u16>(out.materials.size());
            m.name = m.name.empty() ? "Inside" : "Inside " + m.name; // (so glass is glass inside too)
            broken = broken_look(m, surface, made.ask.style, made.grain_up) || broken;
        }
        m.triangles = part.triangles;
        out.materials.push_back(std::move(m));
    }
    out.has_uvs = out.has_uvs || broken;
    return out;
}

// The part of a cut piece an import's material (its place in cut_piece_import's list, or none) is.
const MeshLibrary::CutMade::Piece::Part* cut_part(const MeshLibrary::CutMade::Piece& piece, u16 material) {
    u16 at = 0;
    for (const MeshLibrary::CutMade::Piece::Part& part : piece.parts) {
        if (part.material == geometry::k_default_material) {
            if (material == geometry::k_default_material) return &part;
        } else if (at++ == material) {
            return &part;
        }
    }
    return nullptr;
}

} // namespace

std::optional<geometry::ImportResult> MeshLibrary::take_read(const std::string& path, bool again) {
    const usize bar = path.find('|');
    if (bar == std::string::npos || !is_gltf_path(path.substr(0, bar))) return std::nullopt;
    const std::string file = path.substr(0, bar);
    if (!m_read_objects.contains(path) && geometry::is_breakable_gltf(from_utf8(file))) {
        // (A scene's pre-cut kit loading: its other pieces are asked for next, so all of the
        // file's are read now, once, rather than the file once a piece. Another file's left
        // unasked are let go.)
        std::erase_if(m_read_objects, [&](const auto& o) { return !o.first.starts_with(file + "|"); });
        const geometry::BreakableFile pieces = geometry::read_breakable_gltf(from_utf8(file));
        std::vector<std::string> names;
        for (const geometry::BreakablePiece& b : pieces.pieces) names.push_back(b.name);
        if (std::find(names.begin(), names.end(), path.substr(bar + 1)) != names.end()) read_file_objects(file, names, again);
    }
    const auto read = m_read_objects.find(path);
    if (read == m_read_objects.end()) return std::nullopt;
    std::optional<geometry::ImportResult> out(std::move(read->second));
    m_read_objects.erase(read);
    return out;
}

std::unique_ptr<MeshLibrary::Prepared> MeshLibrary::prepare(const std::string& asked, const ChopWork* work, Job* job,
                                                                std::optional<geometry::ImportResult> object) {
    auto out = std::make_unique<Prepared>();
    out->path = asked;
    // A mesh stretched with its picture kept its size: read as the mesh itself (`path` from here), then stretched.
    const std::optional<Stretched> stretched = stretched_name(asked);
    const std::string& path = stretched ? stretched->mesh : asked;
    const auto fail = [&](std::string why) {
        out->error = std::move(why);
        out->mesh.reset();
        out->chops.clear();
        return std::move(out);
    };
    const auto stopped = [job] { return job != nullptr && job->stop.load(std::memory_order_relaxed); };
    if (path.empty() || path == ".") return fail("no file given");
    const auto start = std::chrono::steady_clock::now();
    // How long each step took, said with a slow import (over a second) so what to speed is known.
    auto lap = start;
    std::string& steps = out->steps;
    const auto step = [&](const char* name) {
        const auto now = std::chrono::steady_clock::now();
        char text[48];
        std::snprintf(text, sizeof(text), "%s%s %.2f", steps.empty() ? "" : ", ", name, std::chrono::duration<double>(now - lap).count());
        steps += text;
        lap = now;
    };
    // A piece of a mesh file cut to break: the file's, read and cut once for all its pieces.
    u32 cut_piece = 0;
    std::optional<u16> cut_faces; // its material that is the cut faces'
    std::string cut_why;
    std::optional<CutAsk> cut_ask = cut_name(path, cut_piece, cut_why);
    if (cut_ask && !cut_why.empty()) {
        // (A file in a folder that happens to be named so is a file.)
        std::error_code ignored;
        if (!std::filesystem::exists(from_utf8(path), ignored)) return fail(path + ": " + cut_why);
        cut_ask.reset();
    }
    const std::filesystem::path file = from_utf8(cut_ask ? cut_ask->file : path);
    const std::optional<TreeName> tree = tree_name(path);
    // "file.glb|object": an object of a glTF alone (a pre-cut breakable file's piece). Its look
    // reads the file's own images (`look_path`).
    std::string node_file;
    std::string node_name;
    if (const usize bar = path.find('|'); bar != std::string::npos && is_gltf_path(path.substr(0, bar))) {
        node_file = path.substr(0, bar);
        node_name = path.substr(bar + 1);
    }
    const std::string& look_path = cut_ask ? cut_ask->file : node_file.empty() ? path : node_file;
    u32 leaf_triangles = 0;
    geometry::ImportResult imported;
    std::shared_ptr<const AssemblySource> assembly; // what is drawn as one (null: a plain mesh)
    std::shared_ptr<const CutMade> cut_made;
    u64 stamp = 0;
    const std::optional<ChopName> chop = chop_name(path);
    const std::string& source_path = chop ? chop->base : path;
    std::optional<world::Material> chop_look;
    std::vector<u8> chop_locks;
    std::array<float, 2> cut_heights{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
    // A choppable tree's chop meshes, being made on other threads beside the whole one here.
    std::vector<std::future<std::vector<std::unique_ptr<Prepared>>>> chopping;
    std::vector<std::string> whats;
    if (source_path.starts_with(k_assembly_prefix) || is_assembly_file(source_path)) {
        std::string why;
        // (A chop mesh reads what its tree's import holds; asked for alone, it reads and cuts anew.)
        ChopWork own;
        if (work == nullptr) {
            std::optional<AssemblySource> read = read_assembly(source_path, why);
            if (!read) return fail(path + ": " + why);
            own.assembly = std::make_shared<const AssemblySource>(std::move(*read));
        } else {
            own = *work;
        }
        const AssemblySource& read = *own.assembly;
        step("file");
        if (stopped()) return fail(path + ": stopped");
        leaf_triangles = read.leaf_triangles;
        imported.warnings.insert(imported.warnings.end(), read.warnings.begin(), read.warnings.end());
        if (work == nullptr && (chop || leaf_triangles == 0)) own.cut = chop_source(read.assembly);
        if (chop) {
            std::optional<AssemblySource> cut;
            if (!apply_chop(*chop, read, own.cut.get(), cut, imported.mesh, chop_look, why, cut_heights)) return fail(path + ": " + why);
            if (cut) assembly = std::make_shared<const AssemblySource>(std::move(*cut));
            // (A piece of the cut trunk keeps its open edges in place: they meet the other pieces'.)
            if (!assembly) {
                chop_locks = chop->what.ends_with("_splinters") ? geometry::locks_on_face(imported.mesh)
                                                                 : geometry::locks_on_edges(imported.mesh);
            }
        } else {
            assembly = own.assembly;
            if (own.cut != nullptr) {
                out->choppable = true;
                out->turns = std::max<u32>(own.cut->meshes.turns, 1);
                if (own.cut->broken.ok) out->break_at = own.cut->broken.at.center.y;
                whats = chop_whats(out->turns, own.cut->broken.ok);
                if (job != nullptr) job->meshes.store(static_cast<u32>(whats.size()) + 1, std::memory_order_relaxed);
                // Its cut trees (two, and the crown of one broken), each as long to make as the whole
                // one, on a thread each; the many small ones (a notch's bands) shared between two more.
                std::array<std::vector<std::string>, 5> hands;
                const usize big = own.cut->broken.ok ? 3 : 2;
                for (usize w = 0; w < whats.size(); ++w) hands[w < big ? w : 3 + (w / 2) % 2].push_back(whats[w]);
                for (std::vector<std::string>& hand : hands) {
                    if (hand.empty()) continue; // (no crown)
                    const auto make = [this, own, base = path, hand = std::move(hand), job] {
                        if (job != nullptr) defer_this_thread(); // (the frame's threads first)
                        std::vector<std::unique_ptr<Prepared>> made;
                        for (const std::string& what : hand) made.push_back(prepare(base + std::string(k_chop_marker) + what, &own, job));
                        return made;
                    };
                    try {
                        chopping.push_back(std::async(std::launch::async, make));
                    } catch (const std::system_error&) {
                        chopping.push_back(std::async(std::launch::deferred, make)); // (no thread to be had: on this one, when waited for)
                    }
                }
            }
        }
        step("cut");
        if (assembly) {
            imported.mesh = geometry::assembly_far_mesh(assembly->assembly, nullptr, [this](const geometry::TriangleMesh& part, float error, u32 leaf, std::span<const u8> locked) {
                return m_clusters.simplify(part, error, leaf, locked);
            });
        }
        step("far mesh");
        // (The whole cut tree's far mesh too: its trunk stands where it was cut, so the heights hold.)
        if (assembly && std::isfinite(cut_heights[0])) {
            chop_locks = geometry::locks_at(imported.mesh, cut_heights[0], cut_heights[1]);
        }
        imported.has_uvs = true;
    } else if (chop) {
        return fail(path + ": only an assembly has chop meshes");
    } else if (tree) {
        geometry::TreeMeshes made = geometry::make_tree(tree->kind, tree->seed);
        imported.mesh = std::move(tree->leaves ? made.leaves : made.wood);
        imported.has_uvs = true;
        leaf_triangles = tree->leaves ? made.leaf_triangles : 0;
    } else if (path.starts_with(k_tree_prefix)) {
        return fail(path + ": not a tree's name (\"@tree/<broadleaf or conifer>/<seed>/<wood or leaves>\")");
    } else {
        if (!node_file.empty()) {
            // One piece of a pre-cut file ("house.glb|L1_wall_03"): that object alone, in its own
            // frame (`object`: read with the others of its file, by take_read, else now).
            imported = object ? std::move(*object) : geometry::import_gltf_node(from_utf8(node_file), node_name);
        } else if (cut_ask) {
            cut_made = cut(*cut_ask, false, cut_why);
            if (cut_made == nullptr) return fail(path + ": " + cut_why);
            if (cut_piece >= cut_made->pieces.size()) {
                return fail(path + ": the cut has " + std::to_string(cut_made->pieces.size()) + " pieces");
            }
            imported = cut_piece_import(*cut_made, cut_piece, cut_faces);
        } else {
            const bool model = is_model_path(path);
            const std::shared_ptr<const geometry::ImportResult> given = model ? given_model(path) : nullptr;
            if (model && given == nullptr) return fail(path + ": no such model (or an older version of it)");
            const std::optional<Vec3> box = box_size(path);
            if (!box && path.starts_with(k_box_prefix)) return fail(path + ": not a box's name (\"@box/<width>x<height>x<depth>\", whole millimetres)");
            const std::optional<Block> block = block_from_path(path);
            if (!block && is_block_path(path)) return fail(path + ": not a block's name (\"@block/<shape>/<width>x<height>x<depth>\", whole millimetres; add_block makes them)");
            if (block) {
                if (std::string why = block_problem(*block); !why.empty()) return fail(path + ": " + why);
            }
            const std::optional<Wedge> wedge = wedge_size(path);
            if (!wedge && path.starts_with(k_wedge_prefix)) {
                return fail(path + ": not a wedge's name (\"@wedge/<width>x<height>x<height>x<depth>\", whole millimetres, and its mapping if any)");
            }
            // (A file read to be stretched is read once for all its stretches: the cuts' kept copy.)
            std::string kept_why;
            const CutSource kept = stretched && !box && !wedge && !block && !model && !is_assembly_file(path) ? cut_source(path, false, kept_why) : CutSource{};
            if (kept.read != nullptr) imported = *kept.read;
            else imported = given ? *given
                       : block   ? block_import(*block)
                       : box     ? box_import(*box)
                       : wedge ? wedge_import(*wedge)
                       : geometry::is_fbx_path(file) ? geometry::import_fbx_file(file) : geometry::import_gltf_file(file);
            if (imported.ok()) stamp = stamp_of(imported.mesh, imported.triangle_materials);
        }
    }
    if (!imported.ok()) {
        return fail(path + ": " + imported.error);
    }
    if (stretched) {
        if (imported.skinned || assembly != nullptr || tree || chop || cut_ask) {
            return fail(asked + ": only a still mesh of a file is stretched with its picture kept (not a character, a tree, an assembly or a cut piece)");
        }
        stretch_keeping_picture(imported.mesh, stretched->by, stretched->about);
        stamp = 0;
    }
    step("read");
    // Its parts: with two or more materials in use, each one's triangles as a mesh of its own.
    struct PartSource {
        u16 material = geometry::k_default_material;
        u64 triangles = 0;
    };
    // A Character Creator character: its export's JSON beside the FBX says the rest of each
    // material (the maps the FBX has no place for, and which is skin, an eye, teeth, hair).
    std::optional<CcCharacter> cc;
    std::string cc_why;
    if (geometry::is_fbx_path(file)) cc = read_cc_character_beside(file, cc_why);
    const std::string folder = to_utf8(file.parent_path());
    const auto cc_of = [&](u16 material) -> const CcMaterial* {
        return cc && material != geometry::k_default_material ? cc->find(imported.materials[material].name) : nullptr;
    };
    // What of it is not drawn at all is no part (it would be posed and counted for nothing):
    // the lids' shade and the tear line, which the eye's look gives; the eyeball under a cornea
    // drawn as the eye; a cornea with no colour map (the eyeball is then the eye).
    std::vector<u8> undrawn(imported.materials.size(), 0);
    if (cc) {
        for (usize m = 0; m < imported.materials.size() && m < geometry::k_default_material; ++m) {
            const CcMaterial* material = cc_of(static_cast<u16>(m));
            if (material == nullptr) continue;
            const std::string& name = imported.materials[m].name;
            if (material->shader == CcShader::eye_occlusion || material->shader == CcShader::tearline) {
                undrawn[m] = 1;
            } else if (material->shader == CcShader::eye && cc_is_cornea(name)) {
                if (cc_is_file(folder, imported.materials[m].base_color_image.path) || cc_is_file(folder, material->base_color)) {
                    const std::string eyeball = cc_eyeball_of(name);
                    for (usize other = 0; other < imported.materials.size(); ++other) {
                        if (other != m && imported.materials[other].name == eyeball) undrawn[other] = 1;
                    }
                } else {
                    undrawn[m] = 1;
                }
            }
        }
    }
    std::vector<PartSource> sources;
    for (usize m = 0; m < imported.materials.size() && m < geometry::k_default_material; ++m) {
        if (undrawn[m] == 0) sources.push_back({static_cast<u16>(m), imported.materials[m].triangles});
    }
    if (imported.default_material_triangles > 0) {
        sources.push_back({geometry::k_default_material, imported.default_material_triangles});
    }
    // Most triangles first (a named material before the default at a tie; else the file's order).
    std::stable_sort(sources.begin(), sources.end(),
                     [](const PartSource& a, const PartSource& b) { return a.triangles > b.triangles; });
    // A cut piece's own look is its outside's, however much of it is cut face (a tint goes on that, and
    // what it is made of is asked of it).
    if (cut_made != nullptr && !sources.empty()) {
        const auto inside = [&](const PartSource& s) { return cut_faces && s.material == *cut_faces; };
        const auto outside = std::find_if(sources.begin(), sources.end(), [&](const PartSource& s) { return s.triangles > 0 && !inside(s); });
        if (inside(sources.front()) && outside != sources.end()) std::rotate(sources.begin(), outside, outside + 1);
    }
    // But never hair on cards first where anything else could be: the first part takes the
    // entity's own look and surface, and a hairstyle can have more triangles than the body.
    const auto hair_cards = [&](const PartSource& s) {
        return s.material != geometry::k_default_material && s.triangles > 0 && imported.materials[s.material].cut_out &&
               named_as_hair(imported.materials[s.material].name);
    };
    if (!sources.empty() && hair_cards(sources.front())) {
        const auto other = std::find_if(sources.begin(), sources.end(),
                                        [&](const PartSource& s) { return s.triangles > 0 && !hair_cards(s); });
        if (other != sources.end()) std::rotate(sources.begin(), other, other + 1);
    }
    // A character's own look is its skin (the biggest of it); never hair or what an opacity
    // map cuts out, which only the JSON may say.
    if (cc) {
        const auto skin = std::find_if(sources.begin(), sources.end(), [&](const PartSource& s) {
            const CcMaterial* material = cc_of(s.material);
            return s.triangles > 0 && material != nullptr && material->shader == CcShader::skin;
        });
        const auto uncut = std::find_if(sources.begin(), sources.end(), [&](const PartSource& s) {
            const CcMaterial* material = cc_of(s.material);
            return s.triangles > 0 && !hair_cards(s) &&
                   (material == nullptr || (material->shader != CcShader::hair && material->opacity.empty()));
        });
        const auto first = skin != sources.end() ? skin : uncut;
        if (first != sources.end()) std::rotate(sources.begin(), first, first + 1);
    }
    const bool in_parts = sources.size() >= 2 && sources.size() <= k_max_parts &&
                          imported.triangle_materials.size() == imported.mesh.indices.size() / 3;
    std::vector<geometry::ClusterMesh> part_clusters;
    std::vector<std::string> seam_warnings;
    std::unordered_map<u16, float> areas; // of the parts, by material (none for a cut piece, never scattered)
    std::unordered_map<u16, std::pair<Vec3, Vec3>> boxes; // and their boxes (Part::box_min, box_max)
    if (in_parts && imported.triangle_materials.size() * 3 == imported.mesh.indices.size()) {
        for (usize t = 0; t < imported.triangle_materials.size(); ++t) {
            const auto at = [&](usize corner) { return imported.mesh.vertices[imported.mesh.indices[t * 3 + corner]].position; };
            const float area = 0.5f * length(cross(at(1) - at(0), at(2) - at(0)));
            if (std::isfinite(area)) areas[imported.triangle_materials[t]] += area;
            auto [box, first] = boxes.try_emplace(imported.triangle_materials[t], at(0), at(0));
            (void)first;
            for (usize corner = 0; corner < 3; ++corner) {
                const Vec3 q = at(corner);
                box->second.first = {std::min(box->second.first.x, q.x), std::min(box->second.first.y, q.y), std::min(box->second.first.z, q.z)};
                box->second.second = {std::max(box->second.second.x, q.x), std::max(box->second.second.y, q.y), std::max(box->second.second.z, q.z)};
            }
        }
    }
    if (in_parts && cut_made != nullptr) {
        for (const PartSource& source : sources) {
            const CutMade::Piece::Part* part = cut_part(cut_made->pieces[cut_piece], source.material);
            if (part == nullptr || part->clusters.empty()) return fail(path + ": a material's triangles could not be made into clusters");
            part_clusters.push_back(part->clusters);
        }
    } else if (in_parts) {
        const std::vector<u8> seam_vertices = geometry::seam_vertices(imported.mesh, imported.triangle_materials);
        for (const PartSource& source : sources) {
            std::vector<u8> seams;
            part_clusters.push_back(part_clusters_of(imported.mesh, imported.triangle_materials, source.material, seam_vertices, &seams));
            // Much of a big part on seams (materials woven through each other): it cannot
            // thin with distance, which the file's author should hear of.
            const usize on_seams = static_cast<usize>(std::count_if(seams.begin(), seams.end(), [](u8 s) { return s != 0; }));
            if (source.triangles >= k_seam_warning_triangles && on_seams * 4 >= seams.size()) {
                const std::string name = source.material == geometry::k_default_material
                                             ? std::string("the triangles with no material")
                                             : "\"" + imported.materials[source.material].name + "\"";
                seam_warnings.push_back(name + ": " + std::to_string(on_seams * 100 / seams.size()) +
                                        "% of its corners lie where it meets other materials, and those stay at every "
                                        "distance: it will hardly thin far away (fewer, larger areas of one material fix it)");
            }
            if (part_clusters.back().empty()) {
                return fail(path + ": a material's triangles could not be made into clusters");
            }
        }
    }
    // (A tree's leaves merge into fewer, larger ones far away, rather than simplify as a surface.)
    step("parts");
    // (Kept on disk when big: a trunk of millions of triangles builds once, not every session.)
    geometry::ClusterMesh clusters = cut_made != nullptr ? cut_made->pieces[cut_piece].clusters : m_clusters.build(imported.mesh, chop_locks.size() == imported.mesh.vertices.size() ? std::span<const u8>(chop_locks) : std::span<const u8>{}, leaf_triangles);
    // (A Character Creator eye's upper lid, which way in its uvs: worked out while the
    // triangles are at hand.)
    // (And how far its opening reaches along that way: the eye occlusion shell over it, not drawn.)
    std::vector<float> lid_angles(sources.size(), std::numeric_limits<float>::quiet_NaN());
    std::vector<std::array<float, 2>> openings(sources.size(), {std::numeric_limits<float>::quiet_NaN(),
                                                                std::numeric_limits<float>::quiet_NaN()});
    std::vector<bool> lashes_under(sources.size(), false); // (the body's own lashes, others worn over them)
    if (cc && in_parts) {
        std::vector<u16> worn;
        for (const PartSource& source : sources) {
            const CcMaterial* material = source.material != geometry::k_default_material ? cc_of(source.material) : nullptr;
            if (material != nullptr && material->lash_node && !material->opacity.empty()) worn.push_back(source.material);
        }
        for (usize p = 0; p < sources.size(); ++p) {
            const CcMaterial* material = sources[p].material != geometry::k_default_material ? cc_of(sources[p].material) : nullptr;
            if (material != nullptr && !worn.empty() && !material->lash_node && material->shader == CcShader::plain &&
                named_as_lashes(imported.materials[sources[p].material].name)) {
                lashes_under[p] = cc_lashes_worn_over(imported.mesh, imported.triangle_materials, sources[p].material, worn);
            }
            if (material != nullptr && material->shader == CcShader::eye) {
                lid_angles[p] = uv_up_angle(imported.mesh, imported.triangle_materials, sources[p].material);
                // (The FBX's materials found as the JSON's are, its case aside; one with no
                // triangles, or a name given twice, passed over for one that says something.)
                const CcMaterial* shell = cc_lid_shell(*cc, imported.materials[sources[p].material].name);
                for (usize m = 0; shell != nullptr && m < imported.materials.size() && m < geometry::k_default_material; ++m) {
                    if (cc_of(static_cast<u16>(m)) != shell || imported.materials[m].triangles == 0) continue;
                    openings[p] = uv_opening(imported.mesh, imported.triangle_materials, sources[p].material, static_cast<u16>(m), lid_angles[p]);
                    if (!std::isnan(openings[p][0])) break;
                }
            }
        }
    }
    // (The pink inner corners of a character's eyes, wet under the tear line's shells, which are not drawn.)
    std::vector<std::vector<std::array<float, 4>>> eye_corners(sources.size());
    float tears = 0.0f;
    if (cc && in_parts) {
        std::vector<u16> shells;
        for (usize m = 0; m < imported.materials.size() && m < geometry::k_default_material; ++m) {
            const CcMaterial* material = imported.materials[m].triangles != 0 ? cc_of(static_cast<u16>(m)) : nullptr;
            if (material == nullptr || material->shader != CcShader::tearline || cc_tear_strength(*material) <= 0.0f) continue;
            shells.push_back(static_cast<u16>(m));
            tears = std::max(tears, cc_tear_strength(*material));
        }
        for (usize p = 0; p < sources.size() && !shells.empty(); ++p) {
            const CcMaterial* material = sources[p].material != geometry::k_default_material ? cc_of(sources[p].material) : nullptr;
            if (material == nullptr || material->shader != CcShader::skin) continue;
            eye_corners[p] = cc_eye_corners(imported.mesh, imported.triangle_materials, sources[p].material, shells);
        }
    }
    step("clusters");
    if (stopped()) return fail(path + ": stopped");
    float top = 0.0f; // (the whole's: its parts bend in the wind as one)
    for (const geometry::Vertex& v : imported.mesh.vertices) {
        if (std::isfinite(v.position.y)) top = std::max(top, v.position.y);
    }
    // (A painted character as it stands, with its colours: put on its plain meshes below.)
    geometry::SkinnedTriangleMesh painted;
    if (imported.skinned && !imported.skinned->mesh.colors.empty()) {
        painted.colors = imported.skinned->mesh.colors;
        painted.mesh = std::move(imported.mesh);
        painted.weights.resize(painted.mesh.vertices.size());
    }
    imported.mesh = {}; // free the source triangles before uploading
    if (clusters.empty()) {
        return fail(path + ": the file has no usable triangles");
    }
    std::shared_ptr<Skinned> skinned;
    if (imported.skinned) {
        skinned = std::make_shared<Skinned>();
        auto body = std::make_shared<SkinnedBody>();
        if (in_parts) {
            const std::vector<u8> seam_vertices =
                geometry::seam_vertices(imported.skinned->mesh.mesh, imported.triangle_materials);
            for (const PartSource& source : sources) {
                body->parts.push_back(geometry::build_skinned_clusters(
                    geometry::part_of(imported.skinned->mesh, imported.triangle_materials, source.material), true,
                    geometry::part_seams(imported.skinned->mesh.mesh, imported.triangle_materials, source.material,
                                         seam_vertices)));
                if (body->parts.back().mesh.empty()) {
                    return fail(path + ": a material's skinned triangles could not be made into clusters");
                }
            }
        }
        // A Character Creator head's expression wrinkles: its rules, each with the shapes that
        // bring it on and the region they strain (made here, while the triangles are at hand).
        std::shared_ptr<FaceWrinkles> wrinkles;
        std::vector<std::vector<std::string>> wrinkle_shapes; // each rule's shapes by name
        if (cc && in_parts) {
            for (const PartSource& source : sources) {
                const CcMaterial* material = cc_of(source.material);
                if (material == nullptr || !material->wrinkles || source.triangles == 0 || wrinkles) continue;
                const CcWrinkles& from = *material->wrinkles;
                auto face = std::make_shared<FaceWrinkles>();
                face->part = imported.materials[source.material].name;
                const auto image = [&](const std::string& named) {
                    return !named.empty() && cc_is_file(folder, named) ? normalize(folder.empty() ? named : folder + "/" + named)
                                                                       : std::string();
                };
                bool mapped = false;
                for (u32 set = 0; set < render::k_wrinkle_sets; ++set) {
                    face->normal[set] = image(from.normal[set]);
                    face->roughness[set] = image(from.roughness[set]);
                    face->base_color[set] = image(from.base_color[set]);
                    mapped = mapped || !face->normal[set].empty() || !face->roughness[set].empty() || !face->base_color[set].empty();
                }
                if (!mapped) {
                    imported.warnings.push_back("the face's wrinkle maps are missing (the export's textures folder): no expression wrinkles");
                    continue;
                }
                // (A region is a pass over the head's triangles a shape: not for a head past any real one.)
                if (source.triangles > k_max_wrinkle_triangles) {
                    imported.warnings.push_back("the face has too many triangles for expression wrinkles (" +
                                                std::to_string(source.triangles) + ", over " +
                                                std::to_string(k_max_wrinkle_triangles) + "): none");
                    continue;
                }
                usize unknown = 0;
                usize still = 0;
                std::vector<std::vector<std::string>> names_of; // each kept rule's shapes by name
                for (const CcWrinkles::Rule& rule : from.rules) {
                    if (face->rules.size() >= FaceWrinkles::k_max_rules) break;
                    FaceWrinkles::Rule made;
                    made.name = rule.name;
                    made.set = rule.set;
                    made.weight = rule.weight;
                    std::vector<std::string> names;
                    for (const std::string& shape : cc_crease_shapes(rule.crease)) {
                        for (usize t = 0; t < imported.skinned->mesh.morphs.size(); ++t) {
                            if (imported.skinned->mesh.morphs[t].name == shape) {
                                made.shapes.push_back(static_cast<u32>(t));
                                names.push_back(shape);
                                break; // (the first of a name)
                            }
                        }
                    }
                    if (made.shapes.empty()) {
                        ++unknown;
                        continue;
                    }
                    // Rules the same shapes bring on crease the same place: in one set they are one
                    // rule (the stronger: summed, the set would be full at a part of the shape's
                    // travel), in another the region is the same.
                    usize alike = names_of.size();
                    bool merged = false;
                    for (usize k = 0; k < names_of.size(); ++k) {
                        if (names_of[k] != names) continue;
                        alike = k;
                        if (face->rules[k].set == made.set) {
                            face->rules[k].weight = std::max(face->rules[k].weight, made.weight);
                            merged = true;
                            break;
                        }
                    }
                    if (merged) continue;
                    if (alike < names_of.size()) {
                        made.region = face->rules[alike].region;
                    } else {
                        made.region = strain_region(imported.skinned->mesh, imported.triangle_materials, source.material, made.shapes);
                    }
                    if (std::all_of(made.region.begin(), made.region.end(), [](u8 v) { return v == 0; })) {
                        ++still;
                        continue;
                    }
                    fit_box(made);
                    face->rules.push_back(std::move(made));
                    names_of.push_back(std::move(names));
                }
                if (unknown + still > 0) {
                    imported.warnings.push_back(std::to_string(unknown + still) + " of the face's " + std::to_string(from.rules.size()) +
                                            " wrinkle rules were left out (" + std::to_string(unknown) +
                                            " with no blend shape this knows in the file, " + std::to_string(still) +
                                            " whose shapes do not strain the face)");
                }
                if (!face->rules.empty()) {
                    wrinkles = std::move(face);
                    wrinkle_shapes = std::move(names_of);
                }
            }
        }
        // With its levels of detail: far characters draw (and pose) coarse.
        body->clusters = geometry::build_skinned_clusters(imported.skinned->mesh, true);
        if (wrinkles) {
            // (By the built mesh's own order of targets: what a pose's weights are in. A rule none
            // of whose shapes the built mesh kept shows nothing, and is dropped.)
            std::vector<FaceWrinkles::Rule> kept;
            for (usize r = 0; r < wrinkles->rules.size(); ++r) {
                FaceWrinkles::Rule& rule = wrinkles->rules[r];
                rule.shapes.clear();
                for (const std::string& name : wrinkle_shapes[r]) {
                    for (usize t = 0; t < body->clusters.morphs.size(); ++t) {
                        if (body->clusters.morphs[t].name == name) {
                            rule.shapes.push_back(static_cast<u32>(t));
                            break;
                        }
                    }
                }
                if (!rule.shapes.empty()) kept.push_back(std::move(rule));
            }
            wrinkles->rules = std::move(kept);
            if (!wrinkles->rules.empty()) skinned->wrinkles = std::move(wrinkles);
        }
        imported.skinned->mesh = {};
        if (body->clusters.mesh.empty() || imported.skinned->skeleton.size() > render::k_max_skin_joints) {
            return fail(path + ": the file's skinned mesh could not be made into clusters");
        }
        skinned->body = std::move(body);
        skinned->skeleton = std::move(imported.skinned->skeleton);
        skinned->clips = std::move(imported.skinned->clips);
        {
            const anim::MotionJoints joints = anim::find_motion_joints(skinned->skeleton);
            for (anim::Clip& clip : skinned->clips) anim::travel_in_place(skinned->skeleton, clip, joints);
        }
        skinned->joint_radius = std::move(imported.skinned->joint_radius);
        skinned->capsules = std::move(imported.skinned->capsules);
        skinned->soft_parts = std::move(imported.skinned->soft_parts);
        skinned->hulls = std::move(imported.skinned->hulls);
        skinned->soles = std::move(imported.skinned->soles);
        for (const anim::BoneCapsule& c : skinned->capsules) {
            if (std::isfinite(c.radius)) skinned->thickest_capsule = std::max(skinned->thickest_capsule, c.radius);
        }
        skinned->rest_model.resize(skinned->skeleton.size());
        anim::model_matrices(skinned->skeleton, skinned->skeleton.rest, skinned->rest_model);
        std::vector<Mat4> rest_skin(skinned->skeleton.size());
        anim::skin_matrices(skinned->skeleton, skinned->rest_model, rest_skin);
        const float radius = anim::pose_bounds(skinned->rest_model, rest_skin, skinned->joint_radius).radius;
        skinned->rest_radius = std::isfinite(radius) && radius > 0.0f ? radius : 0.0f;
    }
    auto mesh = std::make_unique<Mesh>();
    mesh->path = asked;
    mesh->stamp = stamp;
    mesh->triangles = clusters.source_triangles;
    mesh->clusters = static_cast<u32>(clusters.clusters.size());
    mesh->levels = clusters.levels;
    for (const geometry::Cluster& c : clusters.clusters) {
        if (clusters.groups[c.group].simplified.error >= geometry::k_terminal_error) {
            mesh->coarsest_triangles += c.triangle_count;
        }
    }
    if (!clusters.vertices.empty()) {
        mesh->box_min = mesh->box_max = clusters.vertices.front().position;
        for (const geometry::Vertex& v : clusters.vertices) {
            mesh->box_min = {std::min(mesh->box_min.x, v.position.x), std::min(mesh->box_min.y, v.position.y), std::min(mesh->box_min.z, v.position.z)};
            mesh->box_max = {std::max(mesh->box_max.x, v.position.x), std::max(mesh->box_max.y, v.position.y), std::max(mesh->box_max.z, v.position.z)};
        }
    }
    if (mesh->coarsest_triangles <= k_max_pick_triangles) {
        mesh->pick_triangles.reserve(static_cast<usize>(mesh->coarsest_triangles) * 3);
        for (const geometry::Cluster& c : clusters.clusters) {
            if (clusters.groups[c.group].simplified.error < geometry::k_terminal_error) continue;
            for (u32 i = 0; i < c.triangle_count * 3; ++i) {
                mesh->pick_triangles.push_back(clusters.vertices[clusters.indices[c.first_index + i]].position);
            }
        }
    }
    mesh->warnings = std::move(imported.warnings);
    for (std::string& w : seam_warnings) mesh->warnings.push_back(std::move(w));
    mesh->has_uvs = imported.has_uvs;
    if (!imported.curves.empty()) {
        mesh->curves = std::make_shared<const std::vector<std::vector<Vec3>>>(std::move(imported.curves));
    }
    // The file's look: its busiest material, if that covers more than glTF's
    // default does; its maps only if it covers most of the mesh (else they
    // would land on the other parts' uvs).
    mesh->file_materials = static_cast<u32>(imported.materials.size());
    if (in_parts) {
        // Each part by a name of its own (entities name parts to give them looks): its
        // material's, and where a part before it has that name already (materials alike in
        // name, or with none), with a number no material of the file and no part has.
        std::vector<std::string> names(sources.size());
        for (usize p = 0; p < sources.size(); ++p) {
            if (sources[p].material != geometry::k_default_material) names[p] = imported.materials[sources[p].material].name;
        }
        const std::vector<std::string> given = names;
        for (usize p = 1; p < names.size(); ++p) {
            const auto had = [&](const std::string& name) {
                return std::find(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(p), name) !=
                       names.begin() + static_cast<std::ptrdiff_t>(p);
            };
            if (!had(names[p])) continue;
            for (usize n = 2;; ++n) {
                std::string numbered = given[p] + " (" + std::to_string(n) + ")";
                if (!had(numbered) && std::find(given.begin(), given.end(), numbered) == given.end()) {
                    names[p] = std::move(numbered);
                    break;
                }
            }
        }
        for (usize p = 0; p < sources.size(); ++p) {
            Part& part = mesh->parts.emplace_back();
            part.triangles = part_clusters[p].source_triangles;
            part.area = areas[sources[p].material];
            if (const auto box = boxes.find(sources[p].material); box != boxes.end()) {
                part.box_min = box->second.first;
                part.box_max = box->second.second;
            }
            part.name = names[p];
            if (sources[p].material != geometry::k_default_material) {
                // (Told of by the part's name, which is what its look is given by.)
                geometry::ImportedMaterial m = imported.materials[sources[p].material];
                m.name = part.name;
                // (A character's own look is its body's: never cut out.)
                const bool keeps = (p > 0 || !imported.skinned) && imported.has_uvs;
                part.hidden = p > 0 && clear_shell(m) && !named_as_glass(m.name) && m.transmission < 0.5f; // (glass by its word: drawn)
                part.material = file_material(m, look_path, true, mesh->warnings, keeps, &part.cut_out, part.hidden, p == 0);
            }
        }
        if (cc) {
            usize taken = 0;
            for (usize p = 0; p < sources.size(); ++p) {
                const CcMaterial* material = cc_of(sources[p].material);
                Part& part = mesh->parts[p];
                if (material == nullptr || !part.material) continue;
                const std::string& name = imported.materials[sources[p].material].name;
                const bool hair = material->hair_node || named_as_hair(name);
                const CcPart made = apply_cc_material(*material, name, folder, false, hair, *part.material, mesh->warnings);
                // (The first part is the entity's own look: never hidden, never cut out. A clear
                // shell the JSON says nothing more of stays one.)
                const bool was_hidden = part.hidden;
                part.hidden = p > 0 && (made.hidden || (part.hidden && !made.solid));
                part.cut_out = p > 0 && imported.has_uvs && !part.hidden && !made.solid &&
                               (made.cut_out || (part.cut_out && part.material->alpha_cutoff > 0.0f));
                if (!part.cut_out) {
                    part.material->alpha_cutoff = 0.0f;
                    part.material->hair_cards.reset();
                    if (part.material->canopy > 0.0f) { // (nor lit as leaves)
                        part.material->canopy = part.material->translucency = 0.0f;
                        part.material->two_sided = false;
                    }
                }
                // An eye takes its side's eye occlusion shell's shade from its upper lid (the shell
                // itself is not drawn: blended over the eye), the lid's way read off its uvs.
                if (part.material->eye && !part.hidden && !std::isnan(lid_angles[p])) {
                    cc_lid_shade(*cc, name, lid_angles[p], openings[p][0], openings[p][1], *part.material->eye);
                    cc_tear_line(*cc, name, lid_angles[p], *part.material->eye);
                }
                if (part.material->skin && !eye_corners[p].empty()) {
                    part.material->skin->shine.wet_spots = eye_corners[p];
                    part.material->skin->shine.wet = tears;
                }
                // Eyelashes cast no shadow (world::Material::casts_shadow); drawn solid they keep theirs.
                part.material->casts_shadow = !(part.cut_out && (material->lash_node || named_as_lashes(name)));
                // The body's own lashes under sets worn over them: Character Creator 5 shows the worn ones
                // alone (stroke for stroke, the owner's PC, 2026-12-31). Kept as a part, not drawn until
                // given a look.
                if (part.cut_out && lashes_under[p]) {
                    part.hidden = true;
                    mesh->warnings.push_back("\"" + name + "\", the body's own lashes, is not drawn under the lash sets worn over it, as in "
                                             "Character Creator (set_entity's parts with any look for it, {} too, draws it)");
                }
                if (was_hidden && !part.hidden) {
                    // (Said of it as a clear shell before the JSON was read: drawn after all.)
                    std::erase_if(mesh->warnings, [&](const std::string& w) { return w.starts_with("\"" + part.name + "\" is a clear shell"); });
                }
                if (made.solid || made.hidden || (made.cut_out && part.material->hair_cards)) {
                    // (Said of it before the JSON was read; the JSON's look is what it is drawn as.)
                    std::erase_if(mesh->warnings,
                                  [&](const std::string& w) { return w.starts_with("\"" + part.name + "\" is blended in its file"); });
                }
                ++taken;
            }
            // An export copied without its textures folder names very many images that are not
            // there: the first few told, the rest counted.
            {
                usize missing = 0;
                std::erase_if(mesh->warnings, [&](const std::string& w) {
                    return w.find("the character's JSON names for") != std::string::npos && ++missing > 3;
                });
                if (missing > 3) {
                    mesh->warnings.push_back("and " + std::to_string(missing - 3) +
                                             " more images the character's JSON names are missing: copy the whole "
                                             "export, its textures folder too");
                }
            }
            if (taken == 0) {
                mesh->warnings.push_back("the JSON beside it names none of its materials: read as a plain FBX");
            } else {
                mesh->character_creator = cc->generation.empty() ? std::string("Character Creator") : cc->generation;
            }
        } else if (!cc_why.empty()) {
            mesh->warnings.push_back(cc_why);
        }
        // What a file's leaves are drawn with is not its wood's: where the first part (the entity's
        // own look) is cut out or leaves, the solid others keep the file's surface.
        if (const std::optional<world::Material>& first = mesh->parts.front().material;
            first && (first->alpha_cutoff > 0.0f || first->canopy > 0.0f)) {
            for (usize p = 1; p < mesh->parts.size(); ++p) {
                Part& part = mesh->parts[p];
                if (part.cut_out || part.hidden || (part.material && part.material->canopy > 0.0f)) continue;
                part.own_surface = true;
                if (part.material && sources[p].material != geometry::k_default_material) {
                    part.material->two_sided = part.material->two_sided || imported.materials[sources[p].material].two_sided;
                }
            }
        }
        // Entities given the file take its biggest part's look for their own fields.
        mesh->material = mesh->parts.front().material;
        usize seen = 1;
        for (usize p = 1; p < mesh->parts.size(); ++p) seen += mesh->parts[p].hidden ? 0u : 1u;
        if (seen <= k_max_scattered_parts) {
            mesh->scattered_parts = static_cast<u32>(seen);
            mesh->whole_material = mesh->material;
            u64 triangles = 0;
            for (const Part& part : mesh->parts) triangles += part.triangles;
            mesh->whole_maps = u64{mesh->parts.front().triangles} * 4 >= triangles * 3;
        } else if (sources.front().material != geometry::k_default_material) {
            const geometry::ImportedMaterial& busiest = imported.materials[sources.front().material];
            u64 total = imported.default_material_triangles;
            for (const geometry::ImportedMaterial& m : imported.materials) total += m.triangles;
            // (Mostly the same warnings as the part's look gave: only the new ones told.)
            std::vector<std::string> told;
            mesh->whole_material = file_material(busiest, look_path, busiest.triangles * 4 >= total * 3, told,
                                                 !imported.skinned && imported.has_uvs, nullptr, false, true);
            if (cut_made != nullptr) told.clear(); // (a kit's piece: never scattered)
            for (std::string& w : told) {
                if (std::find(mesh->warnings.begin(), mesh->warnings.end(), w) == mesh->warnings.end()) {
                    mesh->warnings.push_back("drawn whole (scattered): " + std::move(w));
                }
            }
            if (mesh->whole_material->alpha_cutoff > 0.0f) {
                mesh->warnings.push_back("drawn whole (scattered): \"" + busiest.name + "\" is a cut-out and is drawn on all of "
                                         "it, so the other materials' triangles are cut out by its map too (placed as a "
                                         "thing of its own, each part keeps its look)");
            }
        }
    } else if (!imported.materials.empty()) {
        const geometry::ImportedMaterial& busiest = imported.materials[0];
        u64 total = imported.default_material_triangles;
        for (const geometry::ImportedMaterial& m : imported.materials) total += m.triangles;
        if (busiest.triangles <= imported.default_material_triangles) {
            mesh->warnings.push_back("most of the file has no material; entities given it take the default look unless they give one");
        } else {
            const bool maps = busiest.triangles * 4 >= total * 3;
            mesh->material = file_material(busiest, look_path, maps, mesh->warnings, !imported.skinned && imported.has_uvs,
                                           nullptr, false, true);
            // (Drawn whole: a Character Creator prop. Its look from the JSON beside it, never
            // hidden or cut out, as it is the entity's own.)
            if (const CcMaterial* material = maps ? cc_of(0) : nullptr) {
                const float cutoff = mesh->material->alpha_cutoff;
                apply_cc_material(*material, busiest.name, folder, false, false, *mesh->material, mesh->warnings);
                mesh->material->alpha_cutoff = cutoff;
                mesh->material->hair_cards.reset();
                mesh->character_creator = cc->generation.empty() ? std::string("Character Creator") : cc->generation;
            } else if (!cc_why.empty()) {
                mesh->warnings.push_back(cc_why);
            }
            // (The others are not looked at: said here.)
            usize cut_outs = 0;
            for (usize m = 1; m < imported.materials.size(); ++m) cut_outs += imported.materials[m].cut_out ? 1u : 0u;
            if (cut_outs > 0) {
                mesh->warnings.push_back(std::to_string(cut_outs) + " more of the file's materials are cut-out or blended: "
                                         "drawn solid, as the file is not drawn in parts");
            }
            if (imported.materials.size() > 1 || imported.default_material_triangles > 0) {
                mesh->warnings.push_back(
                    "the file has " + std::to_string(imported.materials.size() + (imported.default_material_triangles > 0 ? 1 : 0)) +
                    " materials; entities take the one with the most triangles (\"" + busiest.name + "\")" +
                    (maps ? "" : " without its maps (it covers under three quarters of the mesh)") +
                    ": it has more than " + std::to_string(k_max_parts) + " materials, too many to draw each as a part");
            }
        }
    }
    if (tree) mesh->material = tree_look(*tree);
    if (assembly) {
        mesh->material = assembly->look;
        mesh->assembly_placements = static_cast<u32>(assembly->assembly.placements.size());
        for (const geometry::TriangleMesh& part : assembly->assembly.parts) mesh->assembly_stored_triangles += part.indices.size() / 3;
        for (const geometry::AssemblyPlacement& at : assembly->assembly.placements) {
            mesh->assembly_drawn_triangles += assembly->assembly.parts[at.part].indices.size() / 3;
        }
    }
    if (chop_look) mesh->material = chop_look;
    if (cut_made != nullptr && !cut_made->source->has_uvs) {
        // (The file's own maps draw nowhere on it, uncut or cut; only the cut faces have uvs.)
        for (usize p = 0; p < mesh->parts.size(); ++p) {
            if (mesh->parts[p].material && !(cut_faces && sources[p].material == *cut_faces)) mesh->parts[p].material->maps = {};
        }
        if (mesh->material && !(cut_faces && (sources.empty() || sources.front().material == *cut_faces))) mesh->material->maps = {};
    }
    if (const usize first = sources.empty() ? 0 : usize{sources.front().material}; first < imported.materials.size()) {
        mesh->named_mirror = ascii_lower(imported.materials[first].name).find("mirror") != std::string::npos;
    }
    if (mesh->parts.empty()) mesh->whole_material = mesh->material;
    if (imported.painted) {
        // (Character Creator's hair is drawn by them: nothing to say then.)
        const auto drawn = [](const std::optional<world::Material>& m) { return m && m->hair_cards && m->hair_cards->painted > 0.0f; };
        const bool used = drawn(mesh->material) || std::any_of(mesh->parts.begin(), mesh->parts.end(), [&](const Part& p) { return drawn(p.material); });
        // (Standing with nothing to play, it is drawn by these meshes.)
        for (usize p = 0; p < part_clusters.size() && p < mesh->parts.size(); ++p) {
            if (!drawn(mesh->parts[p].material) || painted.colors.empty()) continue;
            // (By its own triangles' vertices: another part's may lie at the same place, painted otherwise.)
            const geometry::SkinnedTriangleMesh own = geometry::part_of(painted, imported.triangle_materials, sources[p].material);
            geometry::paint_vertices(part_clusters[p], own.mesh.vertices, own.colors);
        }
        if (part_clusters.empty() && !painted.colors.empty() && drawn(mesh->material)) geometry::paint_vertices(clusters, painted.mesh.vertices, painted.colors);
        if (!imported.skinned) {
            mesh->warnings.push_back("the colours painted on its vertices are not drawn (only a mesh with bones keeps them)");
        } else if (!used) {
            mesh->warnings.push_back("the colours painted on its vertices are only drawn on hair cards, by their Painted shade");
        }
    }
    if (m_renderer != nullptr) {
        out->whole = render::Renderer::prepare_mesh(std::move(clusters));
        if (!out->whole) return fail(path + ": could not upload the mesh to the GPU");
        for (geometry::ClusterMesh& part : part_clusters) {
            out->parts.push_back(render::Renderer::prepare_mesh(std::move(part), top));
            if (!out->parts.back()) return fail(path + ": could not upload the mesh's parts to the GPU");
        }
        step("tables");
    }
    if (assembly) {
        // Its parts, each a mesh of its own, placed over and over when it is near.
        const geometry::Assembly& a = assembly->assembly;
        out->assembly = true;
        out->placements = a.placements;
        out->far_error = a.far_error;
        for (usize p = 0; m_renderer != nullptr && p < a.parts.size(); ++p) {
            if (stopped()) return fail(path + ": stopped");
            const u32 leaf = p < a.leaf_triangles.size() ? a.leaf_triangles[p] : 0u;
            geometry::ClusterMesh part = m_clusters.build(a.parts[p], p < a.locked.size() ? std::span<const u8>(a.locked[p]) : std::span<const u8>{}, leaf);
            out->assembly_parts.push_back(part.empty() ? nullptr : render::Renderer::prepare_mesh(std::move(part)));
            if (!out->assembly_parts.back()) return fail(path + ": could not upload the assembly's parts to the GPU");
        }
        step("assembly parts");
    }
    out->mesh = std::move(mesh);
    out->skinned = std::move(skinned);
    if (job != nullptr) job->made.fetch_add(1, std::memory_order_relaxed);
    if (!chopping.empty()) {
        std::map<std::string, std::unique_ptr<Prepared>> made;
        for (auto& hand : chopping) {
            for (std::unique_ptr<Prepared>& one : hand.get()) made[one->path] = std::move(one);
        }
        for (const std::string& what : whats) out->chops.emplace_back(what, std::move(made[path + std::string(k_chop_marker) + what]));
        step("chop meshes");
        if (stopped()) return fail(path + ": stopped");
    }
    out->seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    return out;
}

MeshLibrary::Loaded MeshLibrary::import(const std::string& path, Mesh* replace) {
    m_read_here += path.starts_with('@') ? u64{0} : u64{1};
    const std::unique_ptr<Prepared> prepared = prepare(path, nullptr, nullptr, take_read(path, replace != nullptr));
    while (upload_next(*prepared)) {}
    return commit(*prepared, replace);
}

void MeshLibrary::release(const Mesh& mesh) {
    if (m_renderer == nullptr) return;
    if (mesh.id != render::k_no_mesh) m_renderer->remove_mesh(mesh.id);
    for (const Part& part : mesh.parts) {
        if (part.id != render::k_no_mesh) m_renderer->remove_mesh(part.id);
    }
    for (const render::MeshId part : mesh.assembly_parts) m_renderer->remove_mesh(part);
    // (Copies made from them stay: they share the geometry, not the mesh.)
    for (const render::MeshId source : mesh.skin_sources) m_renderer->remove_mesh(source);
}

bool MeshLibrary::can_rest(const Mesh& mesh) const {
    if (m_renderer == nullptr || mesh.resting || mesh.id == render::k_no_mesh || !plain(mesh)) return false;
    return job(mesh.path) == nullptr || job(mesh.path)->done;
}

bool MeshLibrary::plain(const Mesh& mesh) const {
    if (mesh.skinned != nullptr || !mesh.skin_sources.empty() || !mesh.assembly_parts.empty() || mesh.assembly_placements > 0 ||
        mesh.chop != nullptr || mesh.curves != nullptr) {
        return false;
    }
    const std::string& path = mesh.path;
    // (Made shapes and trees, cuts, stretches and chops are made from others: those stay as they are.)
    if (path.empty() || path.starts_with('@') || path.find("#chop/") != std::string::npos || cut_ask(path) || stretched_name(path) ||
        box_size(path) || wedge_size(path) || is_assembly_file(path)) {
        return false;
    }
    return !m_animations.contains(path);
}

bool MeshLibrary::fetch(std::string_view path) {
    const std::string file = normalize(path);
    if (const Mesh* there = find_normalized(file)) return wake(*there);
    if (Job* const known = job(file)) {
        if (!known->done) {
            known->waking = true; // (started by someone else: handed over in play too, quietly if plain)
            return true;
        }
        // (Tried and failed: not again before the file changes. Whoever fetches remembers it, so this
        // looks at the disk once a path, not on every frame.)
        if (known->loaded.mesh == nullptr && on_disk(file_of(file)) == std::pair{known->written, known->bytes}) return false;
        forget_loading(file);
    }
    (void)load_later(file);
    if (Job* const made = job(file)) made->waking = true;
    return true;
}

bool MeshLibrary::rest(const Mesh& which) {
    if (!can_rest(which)) return false;
    Mesh& mesh = const_cast<Mesh&>(which); // (ours: m_meshes holds it)
    forget_loading(mesh.path);
    release(mesh);
    mesh.id = render::k_no_mesh;
    for (Part& part : mesh.parts) part.id = render::k_no_mesh;
    mesh.pick_triangles.clear();
    mesh.pick_triangles.shrink_to_fit();
    mesh.resting = true;
    ++m_resting;
    // (Nothing uses it: no version bump, which would make the scene's draw lists anew. Who held its
    // geometry hears of it by rested_since.)
    m_rested.push_back(&mesh);
    ++m_rests_and_wakes;
    if (m_rested.size() > k_rested_kept) {
        m_rested_base += m_rested.size() - k_rested_kept / 2;
        m_rested.erase(m_rested.begin(), m_rested.end() - static_cast<std::ptrdiff_t>(k_rested_kept / 2));
    }
    return true;
}

std::vector<const MeshLibrary::Mesh*> MeshLibrary::take_woken() { return std::exchange(m_woken, {}); }

bool MeshLibrary::rested_since(u64& seen, std::vector<const Mesh*>& out) const {
    const u64 end = m_rested_base + m_rested.size();
    const bool whole = seen >= m_rested_base;
    for (u64 i = std::max(seen, m_rested_base); i < end; ++i) out.push_back(m_rested[static_cast<usize>(i - m_rested_base)]);
    seen = end;
    return whole;
}

bool MeshLibrary::wake(const Mesh& mesh) {
    if (!mesh.resting) return false;
    if (Job* const known = job(mesh.path)) {
        if (!known->done) return true; // (on its way: woken, or read again by someone else)
        // (Done and failed, the entry still resting: not tried again before the file changes.)
        if (known->waking && known->loaded.mesh == nullptr && on_disk(file_of(mesh.path)) == std::pair{known->written, known->bytes}) {
            return false;
        }
        forget_loading(mesh.path);
    }
    (void)load_later(mesh.path, true);
    if (Job* const made = job(mesh.path)) made->waking = true;
    return true;
}

void MeshLibrary::release(Prepared& prepared) {
    if (prepared.mesh != nullptr) release(*prepared.mesh);
    prepared.mesh.reset();
    for (auto& [what, one] : prepared.chops) {
        if (one != nullptr) release(*one);
    }
    prepared.chops.clear();
}

bool MeshLibrary::upload_next(Prepared& prepared) {
    // A choppable tree's cut meshes first.
    for (; prepared.chops_up < prepared.chops.size(); ++prepared.chops_up) {
        Prepared* const one = prepared.chops[prepared.chops_up].second.get();
        if (one != nullptr && one->error.empty() && upload_next(*one)) return true;
    }
    if (m_renderer == nullptr || !prepared.error.empty() || prepared.mesh == nullptr || prepared.up) return false;
    const auto start = std::chrono::steady_clock::now();
    Mesh& mesh = *prepared.mesh;
    const auto fail = [&](const char* what) {
        release(prepared);
        prepared.error = prepared.path + ": could not upload " + what + " to the GPU";
        return false;
    };
    const Skinned* const skin = prepared.skinned.get();
    const usize skins = skin == nullptr ? 0 : std::max<usize>(skin->parts().size(), 1);
    if (mesh.id == render::k_no_mesh) {
        mesh.id = m_renderer->add_mesh(std::move(prepared.whole));
        if (mesh.id == render::k_no_mesh) return fail("the mesh");
    } else if (prepared.parts_up < mesh.parts.size()) {
        const usize p = prepared.parts_up++;
        mesh.parts[p].id = m_renderer->add_mesh(std::move(prepared.parts[p]));
        if (mesh.parts[p].id == render::k_no_mesh) return fail("the mesh's parts");
    } else if (mesh.assembly_parts.size() < prepared.assembly_parts.size()) {
        const render::MeshId id = m_renderer->add_mesh(std::move(prepared.assembly_parts[mesh.assembly_parts.size()]));
        if (id == render::k_no_mesh) return fail("the assembly's parts");
        mesh.assembly_parts.push_back(id);
    } else if (prepared.assembly && !prepared.placed) {
        // The far mesh set as the assembly of its parts.
        prepared.placed = true;
        std::vector<render::AssemblyPart> placed;
        placed.reserve(prepared.placements.size());
        for (const geometry::AssemblyPlacement& at : prepared.placements) {
            placed.push_back({mesh.assembly_parts[at.part], at.position, at.rotation, at.scale});
        }
        if (!m_renderer->set_assembly(mesh.id, placed, prepared.far_error)) {
            mesh.warnings.push_back("the renderer refused its parts: drawn as its far mesh at every distance");
        }
    } else if (prepared.skins_up < skins) {
        // What its animated copies are made from: all of it, or none (the animation's own way then).
        const usize p = prepared.skins_up++;
        const render::MeshId source = m_renderer->add_skinned_mesh(skin->parts().empty() ? skin->clusters() : skin->parts()[p],
                                                                   static_cast<u32>(skin->skeleton.size()));
        if (source != render::k_no_mesh) {
            mesh.skin_sources.push_back(source);
        } else {
            for (const render::MeshId made : mesh.skin_sources) m_renderer->remove_mesh(made);
            mesh.skin_sources.clear();
            prepared.skins_up = skins;
        }
    } else {
        prepared.up = true;
        return false;
    }
    prepared.handing += std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    return true;
}

MeshLibrary::Loaded MeshLibrary::commit(Prepared& prepared, Mesh* replace, bool within) {
    if (!prepared.error.empty()) return {nullptr, prepared.error};
    const std::string& path = prepared.path;
    std::unique_ptr<Mesh> mesh = std::move(prepared.mesh);
    if (prepared.skinned != nullptr) {
        // Its animations in files of their own: read again with it when it is reloaded (what was
        // read before kept when one cannot be).
        if (const auto it = m_animations.find(path); it != m_animations.end()) {
            if (replace != nullptr) {
                for (const std::string& moves : it->second) {
                    std::string error;
                    if (std::optional<AnimationFile> read = read_animations(moves, error)) {
                        m_animation_files[moves] = std::move(*read);
                    } else if (m_animation_files.contains(moves)) {
                        mesh->warnings.push_back(moves + " could not be read again (" + error + "): its clips as read before");
                    }
                }
            }
            add_animation_clips(*prepared.skinned, it->second, mesh->added_animations, true);
            forget_tried();
        }
        for (const AddedAnimations& added : mesh->added_animations) {
            if (!added.error.empty()) mesh->warnings.push_back("the animations of " + added.file + " were not added: " + added.error);
            for (const std::string& w : added.warnings) mesh->warnings.push_back(added.file + ": " + w);
        }
        mesh->skinned = std::move(prepared.skinned);
    }
    const float handing = prepared.handing;
    mesh->import_seconds = prepared.seconds + handing;
    mesh->serial = ++m_serial;
    char upload[32];
    std::snprintf(upload, sizeof(upload), ", upload %.2f", static_cast<double>(handing));
    const std::string steps = prepared.steps + upload;
    const bool choppable = prepared.choppable;
    // (A tree's cut meshes, hundreds of them in one frame: only one that was slow.)
    if (!within || mesh->import_seconds >= 1.0f) {
        char seconds[32];
        std::snprintf(seconds, sizeof(seconds), "%.2f", static_cast<double>(mesh->import_seconds));
        log_info("editor", "imported " + path + ": " + std::to_string(mesh->triangles) + " triangles, " +
                               std::to_string(mesh->clusters) + " clusters in " +
                               std::to_string(mesh->levels) + " levels (" + seconds + " s)" +
                               (mesh->parts.empty() ? std::string() : ", " + std::to_string(mesh->parts.size()) + " parts") +
                               (mesh->skinned ? ", skinned: " + std::to_string(mesh->skinned->skeleton.size()) +
                                                    " joints, " + std::to_string(mesh->skinned->clips.size()) + " clips"
                                              : std::string()) +
                               (prepared.chops.empty() ? std::string() : ", " + std::to_string(prepared.chops.size()) + " cut meshes") +
                               (mesh->import_seconds >= 1.0f ? "; seconds: " + steps : std::string()));
    }
    for (const std::string& w : mesh->warnings) {
        log_warning("editor", path + ": " + w);
    }
    if (replace != nullptr) {
        release(*replace);
        if (replace->resting) --m_resting; // (woken: drawn again)
        *replace = std::move(*mesh);
        if (choppable) commit_chops(*replace, prepared);
        if (!within) ++m_version;
        // Other characters that use its animation files (read again just now) get their clips anew.
        if (const auto it = m_animations.find(path); it != m_animations.end() && replace->skinned != nullptr) {
            const std::vector<std::string> files = it->second;
            for (const auto& [other, others_files] : m_animations) {
                const auto by_path = m_by_path.find(other);
                if (other == path || by_path == m_by_path.end()) continue;
                const bool shares = std::any_of(others_files.begin(), others_files.end(), [&](const std::string& f) {
                    return std::find(files.begin(), files.end(), f) != files.end();
                });
                if (shares) give_animations(*by_path->second);
            }
        }
        return {replace, {}};
    }
    m_meshes.push_back(std::move(mesh));
    Mesh* const made = m_meshes.back().get();
    m_by_path[made->path] = made;
    if (choppable) commit_chops(*made, prepared);
    if (!within) ++(m_making_quietly ? m_made_version : m_version);
    return {made, {}};
}

MeshLibrary::Job* MeshLibrary::job(const std::string& path) const {
    const auto it = m_job_index.find(path);
    return it != m_job_index.end() ? it->second : nullptr;
}

MeshLibrary::Loading MeshLibrary::how_far(const Job& job) {
    Loading out;
    out.done = job.done;
    out.loaded = job.loaded;
    out.seconds = job.done ? job.seconds : std::chrono::duration<float>(std::chrono::steady_clock::now() - job.asked).count();
    out.meshes_made = job.made.load(std::memory_order_relaxed);
    out.meshes = job.meshes.load(std::memory_order_relaxed);
    return out;
}

MeshLibrary::Loading MeshLibrary::load_later(std::string_view path, bool again, bool ahead) {
    const std::string file = normalize(path);
    give_model(file);
    const Mesh* const there = find_normalized(file);
    // (Resting: asked for, it is woken; the answer is done once it is drawn again.)
    if (there != nullptr && there->resting && !again) {
        (void)wake(*there);
        if (Job* const known = job(file)) return how_far(*known);
    }
    if (Job* const known = job(file)) {
        // The answer to this very asking; not one that read the file before it was to be read
        // again, nor one that failed where the file has been loaded since.
        // Nor one that failed on a file that has been changed since.
        const bool failed = known->done && known->loaded.mesh == nullptr;
        const bool answers = (known->again || !again) && !(failed && ((there != nullptr && !known->again) || on_disk(file_of(file)) != std::pair{known->written, known->bytes}));
        if (answers) {
            if (known->done) known->ended = std::chrono::steady_clock::now(); // (still asked about)
            known->ahead = known->ahead && ahead;
            return how_far(*known);
        }
        let_go(file);
    }
    if (there != nullptr && !again) {
        Loading loaded;
        loaded.done = true;
        loaded.loaded = {there, {}};
        return loaded;
    }
    auto made = std::make_unique<Job>();
    made->path = file;
    made->again = again;
    made->ahead = ahead;
    m_job_index.emplace(made->path, made.get());
    m_jobs.push_back(std::move(made));
    ++m_loading_serial;
    return how_far(*m_jobs.back());
}

void MeshLibrary::forget_loading(std::string_view path) {
    const std::string file = normalize(path);
    if (std::erase_if(m_jobs, [&](const std::unique_ptr<Job>& j) { return j->path == file && j->done; }) > 0) index_jobs();
}

void MeshLibrary::index_jobs() {
    m_job_index.clear();
    for (const std::unique_ptr<Job>& j : m_jobs) m_job_index.emplace(j->path, j.get()); // (the first of a path, as job() was)
}

std::vector<std::pair<std::string, MeshLibrary::Loading>> MeshLibrary::loading() const {
    std::vector<std::pair<std::string, Loading>> out;
    for (const std::unique_ptr<Job>& j : m_jobs) {
        if (!j->done) out.emplace_back(j->path, how_far(*j));
    }
    return out;
}

bool MeshLibrary::is_loading(std::string_view path) const {
    const Job* const j = job(std::string(path));
    return j != nullptr && !j->done;
}

bool MeshLibrary::failed(std::string_view path) const {
    const Job* const j = job(std::string(path));
    return j != nullptr && j->done && j->loaded.mesh == nullptr;
}

void MeshLibrary::let_go(const std::string& path) {
    for (std::unique_ptr<Job>& j : m_jobs) {
        if (j->path != path) continue;
        j->stop.store(true);
        if (j->prepared != nullptr) release(*j->prepared); // (what of it the renderer has)
        // (Its thread ends when it next looks, seconds away in a big trunk: not waited for here.)
        if (j->making.valid()) m_ending.push_back(std::move(j));
    }
    std::erase_if(m_jobs, [&](const std::unique_ptr<Job>& j) { return j == nullptr || j->path == path; });
    index_jobs();
    ++m_loading_serial;
}

void MeshLibrary::forget_ahead() {
    const usize gone = std::erase_if(m_jobs, [](const std::unique_ptr<Job>& j) { return j->ahead && !j->done && j->prepared == nullptr && !j->making.valid(); });
    if (gone > 0) {
        index_jobs();
        ++m_loading_serial;
    }
}

MeshLibrary::Loaded MeshLibrary::finish(Job& job) {
    if (job.prepared == nullptr) {
        if (!job.making.valid() && !job.cut) std::tie(job.written, job.bytes) = on_disk(file_of(job.path));
        m_read_here += job.path.starts_with('@') ? u64{0} : u64{1};
        job.prepared = job.making.valid() ? job.making.get() : prepare(job.path, nullptr, nullptr, take_read(job.path, job.again));
    }
    while (upload_next(*job.prepared)) {}
    if (job.cut) {
        std::string error = job.prepared->error;
        for (auto& [what, one] : job.prepared->chops) {
            if (!error.empty() || one == nullptr) break;
            // (One loaded by hand meanwhile stays: it is the same.)
            if (find_normalized(one->path) != nullptr) release(*one);
            else error = commit(*one, nullptr, true).error;
        }
        if (error.empty()) {
            ++m_version;
            std::erase_if(m_ready_cuts, [&](const ReadyCut& r) { return r.ask == *job.cut; });
            m_ready_cuts.push_back({*job.cut, job.cut_made, job.written, job.bytes});
        } else {
            release(*job.prepared);
        }
        job.loaded = {nullptr, std::move(error)};
    } else {
        // (Loaded by hand meanwhile: over it.) A woken mesh goes back over its entry as it was, the library's
        // version left as it is (nothing is made anew for it): take_woken says which, and whoever keeps it
        // marks what uses it changed.
        Mesh* const over = const_cast<Mesh*>(find_normalized(job.path));
        // (Fetched for the first time: quiet too, if it is a plain mesh; anything else moves the version.)
        const Prepared& p = *job.prepared;
        const bool woken = job.waking && (over != nullptr ? over->resting
                                                          : p.error.empty() && p.mesh != nullptr && p.skinned == nullptr && !p.choppable &&
                                                                !p.assembly && plain(*p.mesh));
        job.loaded = commit(*job.prepared, over, woken);
        if (woken && job.loaded.mesh != nullptr) {
            m_woken.push_back(job.loaded.mesh);
            ++m_rests_and_wakes;
        }
        if (job.waking && job.loaded.mesh == nullptr) log_warning("editor", job.path + ": a world's mesh could not be read: " + job.loaded.error);
        // (Read again: its stretches are to follow, as in reload.)
        if (job.again && !job.waking && job.loaded.mesh != nullptr && !stretched_name(job.path)) m_read_again.push_back(job.path);
    }
    job.prepared.reset();
    job.done = true;
    ++m_loading_serial;
    job.ended = std::chrono::steady_clock::now();
    job.seconds = std::chrono::duration<float>(job.ended - job.asked).count();
    return job.loaded;
}

std::shared_ptr<const MeshLibrary::CutMade> MeshLibrary::ready_cut(const CutAsk& asked) {
    CutAsk ask = asked;
    ask.file = normalize(ask.file);
    ask.stamp = 0;
    const auto at = std::find_if(m_ready_cuts.begin(), m_ready_cuts.end(), [&](const ReadyCut& r) { return r.ask == ask; });
    if (at == m_ready_cuts.end()) return nullptr;
    const Mesh* const whole = find_normalized(ask.file);
    bool good = whole != nullptr && whole->stamp == at->made->ask.stamp && (asked.stamp == 0 || asked.stamp == at->made->ask.stamp) &&
                on_disk(ask.file) == std::pair{at->written, at->bytes};
    for (u32 i = 0; good && i < at->made->pieces.size(); ++i) good = find_normalized(cut_path(at->made->ask, i)) != nullptr;
    if (good) return at->made;
    m_ready_cuts.erase(at);
    return nullptr;
}

MeshLibrary::Cutting MeshLibrary::cut_later(const CutAsk& asked, bool ahead) {
    CutAsk ask = asked;
    ask.file = normalize(ask.file);
    ask.stamp = 0;
    Cutting out;
    out.path = cut_path(ask, 0);
    // Cut from the file as it is now, but loaded before it was exported anew: loaded again first (as
    // cut_kit_pieces does, or it would change its shape as it breaks).
    const auto kept = std::find_if(m_ready_cuts.begin(), m_ready_cuts.end(), [&](const ReadyCut& r) { return r.ask == ask; });
    if (const Mesh* const whole = find_normalized(ask.file);
        kept != m_ready_cuts.end() && whole != nullptr && whole->stamp != kept->made->ask.stamp && on_disk(ask.file) == std::pair{kept->written, kept->bytes}) {
        const Loading again = load_later(ask.file, true, ahead);
        if (!again.done) {
            out.path = ask.file;
            return out;
        }
        forget_loading(ask.file);
        if (again.loaded.mesh == nullptr || again.loaded.mesh->stamp != kept->made->ask.stamp) {
            // (Not to be read, or not the same read twice: whoever asked goes on with what there is.)
            out.done = true;
            if (again.loaded.mesh == nullptr) out.error = again.loaded.error;
            else out.made = kept->made;
            return out;
        }
    }
    if (std::shared_ptr<const CutMade> ready = ready_cut(ask)) {
        forget_loading(out.path);
        out.done = true;
        out.made = std::move(ready);
        return out;
    }
    if (Job* const known = job(out.path)) {
        if (!known->done) {
            known->ahead = known->ahead && ahead;
            return out;
        }
        if (!known->loaded.error.empty() && on_disk(ask.file) == std::pair{known->written, known->bytes}) {
            known->ended = std::chrono::steady_clock::now(); // (still asked about)
            out.done = true;
            out.error = known->loaded.error;
            return out;
        }
        forget_loading(out.path); // (the file changed since: anew)
    }
    auto made = std::make_unique<Job>();
    made->path = out.path;
    made->cut = std::move(ask);
    made->ahead = ahead;
    m_job_index.emplace(made->path, made.get());
    m_jobs.push_back(std::move(made));
    ++m_loading_serial;
    return out;
}

std::unique_ptr<MeshLibrary::Prepared> MeshLibrary::prepare_cut(Job& job) {
    auto out = std::make_unique<Prepared>();
    out->path = job.path;
    const auto fail = [&](std::string why) {
        out->error = std::move(why);
        out->chops.clear();
        return std::move(out);
    };
    std::tie(job.written, job.bytes) = on_disk(job.cut->file);
    std::string why;
    const std::shared_ptr<const CutMade> made = cut(*job.cut, false, why);
    if (made == nullptr) return fail(std::move(why));
    job.meshes.store(static_cast<u32>(made->pieces.size()), std::memory_order_relaxed);
    for (u32 i = 0; i < made->pieces.size(); ++i) {
        if (job.stop.load(std::memory_order_relaxed)) return fail(job.path + ": stopped");
        std::unique_ptr<Prepared> piece = prepare(cut_path(made->ask, i), nullptr, &job);
        if (!piece->error.empty()) return fail(piece->error);
        out->chops.emplace_back(std::string(), std::move(piece));
    }
    // (Kept without its triangles, and without the file.)
    auto light = std::make_shared<CutMade>();
    light->ask = made->ask;
    light->open_pieces = made->open_pieces;
    light->grain_up = made->grain_up;
    light->pieces.reserve(made->pieces.size());
    for (const CutMade::Piece& p : made->pieces) {
        CutMade::Piece& one = light->pieces.emplace_back();
        one.parent = p.parent;
        one.level = p.level;
        one.middle = p.middle;
        one.hull = p.hull;
        one.hull_parts = p.hull_parts;
        one.material = p.material;
    }
    job.cut_made = std::move(light);
    return out;
}

bool MeshLibrary::start(Job& job) {
    try {
        job.making = std::async(std::launch::async, [this, &job] {
            defer_this_thread();
            t_background = true;
            // (What goes wrong in it, memory running out say, is its error, not the editor's end.)
            std::string why = "it could not be read";
            try {
                return job.cut ? prepare_cut(job) : prepare(job.path, nullptr, &job);
            } catch (const std::bad_alloc&) {
                why = "not enough memory";
            } catch (const std::exception& e) {
                why = e.what();
            }
            auto failed = std::make_unique<Prepared>();
            failed->path = job.path;
            failed->error = job.path + ": " + why;
            return failed;
        });
    } catch (const std::system_error&) {
        return false; // (no thread to be had: the next frame asks again)
    }
    return true;
}

void MeshLibrary::poll(double ms, bool woken_only) {
    std::erase_if(m_ending, [](const std::unique_ptr<Job>& j) { return j->making.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    // (Only the woken: every other job waits, as it is, for a poll of all.)
    const auto skipped = [woken_only](const std::unique_ptr<Job>& j) { return woken_only && !j->waking; };
    for (const std::string& file : woken_only ? std::vector<std::string>{} : std::exchange(m_read_again, {})) {
        for (const std::unique_ptr<Mesh>& m : m_meshes) {
            if (const std::optional<Stretched> of = stretched_name(m->path); of && of->mesh == file) {
                let_go(m->path); // (one of the last time the file was read again is not the answer)
                (void)load_later(m->path, true);
            }
        }
    }
    if (m_jobs.empty()) return;
    const auto start_of = std::chrono::steady_clock::now();
    const auto spent = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_of).count(); };
    if (std::erase_if(m_jobs, [&](const std::unique_ptr<Job>& j) {
            return j->done && std::chrono::duration<float>(start_of - j->ended).count() > k_forget_seconds;
        }) > 0) {
        index_jobs();
    }
    // The next that wait, in order, those waited for before those read ahead, while there is room beside those
    // being made. (One let go of counts as all the room there is: a big tree takes gigabytes and six threads.)
    usize making = 0, undone = 0;
    bool alone = !m_ending.empty();
    for (const std::unique_ptr<Job>& j : m_jobs) {
        if (j->done || skipped(j)) continue;
        ++undone;
        if (j->prepared != nullptr || !j->making.valid()) continue;
        ++making;
        alone = alone || j->alone;
    }
    if (undone == 0) return;
    bool full = false;
    for (const bool ahead : {false, true}) {
        for (const std::unique_ptr<Job>& j : m_jobs) {
            if (full || alone || making >= k_poll_files) break;
            if (j->ahead != ahead || j->done || j->prepared != nullptr || j->making.valid() || skipped(j)) continue;
            const std::string file = j->cut ? j->cut->file : file_of(j->path);
            std::tie(j->written, j->bytes) = on_disk(file);
            j->alone = is_assembly_file(file) || file.starts_with(k_assembly_prefix) || file.starts_with(k_tree_prefix) ||
                       file.find(k_chop_marker) != std::string::npos || j->bytes > k_big_file;
            // (Its turn comes when those are made: nothing smaller goes before it.)
            full = (j->alone && making > 0) || !start(*j);
            if (full) break;
            ++making;
            alone = j->alone;
        }
    }
    // What is made into the renderer, a little a frame; then all of it into the library in one, so the scene
    // is made anew once, and a tree is never there without its cut meshes.
    usize ready = 0, waited_for = 0, waited_ready = 0, files_ready = 0;
    u32 handed = 0;
    bool room = true;
    for (const bool ahead : {false, true}) {
        for (const std::unique_ptr<Job>& j : m_jobs) {
            if (j->done || j->ahead != ahead || skipped(j)) continue;
            waited_for += ahead ? 0 : 1;
            j->up = false;
            if (j->prepared == nullptr) {
                if (!j->making.valid() || j->making.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
                j->prepared = j->making.get();
            }
            while (room && upload_next(*j->prepared)) room = ++handed < k_poll_meshes && spent() < ms;
            if (!room) continue;
            j->up = true;
            ++ready;
            waited_ready += ahead ? 0 : 1;
            files_ready += ahead || j->cut ? 0u : 1u;
        }
    }
    // (More on their way: those there wait a moment for them, and go in together; cuts, which nothing more is
    // asked for from, wait for all that is waited for, within reason. What nobody waits for yet
    // comes seldom: a big scene's lists take a while to make anew.)
    const float since = std::chrono::duration<float>(start_of - m_handed_over).count();
    const bool all = ready == undone || (waited_for > 0 && waited_ready == waited_for);
    if (ready == 0 || (!all && since < (files_ready > 0 ? k_hand_over_seconds : k_hand_over_ahead_seconds))) return;
    m_handed_over = start_of;
    for (const std::unique_ptr<Job>& j : m_jobs) {
        if (!j->done && j->up && !skipped(j)) finish(*j);
    }
    // (The files kept for the cuts that followed one another.)
    if (std::all_of(m_jobs.begin(), m_jobs.end(), [](const std::unique_ptr<Job>& j) { return j->done; })) forget_cuts();
}

void MeshLibrary::commit_chops(Mesh& mesh, Prepared& prepared) {
    auto set = std::make_shared<Mesh::Chop>();
    bool whole = true;
    std::unordered_map<std::string, const Mesh*> made;
    for (auto& [what, one] : prepared.chops) {
        // (Over one there already: this tree's of before, or one asked for by hand.)
        const auto found = m_by_path.find(one->path);
        const Loaded loaded = commit(*one, found != m_by_path.end() ? found->second : nullptr, true);
        if (loaded.mesh == nullptr) log_warning("editor", loaded.error);
        made[what] = loaded.mesh;
    }
    const auto get = [&](const std::string& what) -> const Mesh* {
        const auto found = made.find(what);
        const Mesh* const one = found != made.end() ? found->second : nullptr;
        whole = whole && one != nullptr;
        return one;
    };
    set->open = get("open");
    set->top = get("top");
    set->stump = get("stump");
    set->stump_face = get("stump_face");
    set->top_face = get("top_face");
    set->stump_splinters = get("stump_splinters");
    set->top_splinters = get("top_splinters");
    if (prepared.break_at > 0.0f) {
        // (All four or none: without them it is chopped and snapped as ever, and does not break again.)
        const bool others = std::exchange(whole, true);
        set->crown = get("crown");
        set->butt = get("butt");
        set->crown_splinters = get("crown_splinters");
        set->butt_splinters = get("butt_splinters");
        if (whole) {
            set->break_at = prepared.break_at;
        } else {
            set->crown = set->butt = set->crown_splinters = set->butt_splinters = nullptr;
            mesh.warnings.push_back("the parts its trunk breaks into could not all be made: it does not break once it is down");
        }
        whole = others;
    }
    set->log = get("log");
    set->log_face = get("log_face");
    set->turns = prepared.turns;
    for (u32 turn = 0; turn < set->turns; ++turn) {
        const std::string turned = turn == 0 ? std::string() : "t" + std::to_string(turn);
        for (u32 stage = 1; stage < geometry::k_chop_stages; ++stage) {
            set->bark.push_back(get("bark" + std::to_string(stage) + turned));
            set->wood.push_back(get("wood" + std::to_string(stage) + turned));
        }
    }
    set->height = geometry::k_chop_height;
    if (set->stump_face != nullptr) {
        set->radius = 0.5f * (set->stump_face->box_max.x - set->stump_face->box_min.x);
        set->center = (set->stump_face->box_min + set->stump_face->box_max) * 0.5f;
    }
    if (!whole) {
        mesh.warnings.push_back("its chop meshes could not all be made: it is drawn whole when chopped");
        mesh.chop = nullptr;
        return;
    }
    mesh.chop = std::move(set);
}

MeshLibrary::MeshLibrary(render::Renderer* renderer, std::filesystem::path clusters)
    : m_renderer(renderer), m_clusters(std::move(clusters)) {}

MeshLibrary::~MeshLibrary() {
    for (const std::unique_ptr<Job>& j : m_jobs) j->stop.store(true);
    for (const std::unique_ptr<Job>& j : m_jobs) {
        if (j->prepared != nullptr) release(*j->prepared);
    }
    m_jobs.clear(); // (their threads end: they use what goes next)
    m_job_index.clear();
    m_ending.clear();
    if (m_renderer != nullptr) {
        for (const auto& mesh : m_meshes) {
            m_renderer->remove_mesh(mesh->id);
            for (const Part& part : mesh->parts) m_renderer->remove_mesh(part.id);
            for (const render::MeshId source : mesh->skin_sources) m_renderer->remove_mesh(source);
            for (const render::MeshId part : mesh->assembly_parts) m_renderer->remove_mesh(part);
        }
    }
}

} // namespace giant::editor
