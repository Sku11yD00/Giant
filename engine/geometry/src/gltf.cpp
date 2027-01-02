#include "giant/geometry/gltf.h"
#include "giant/geometry/breakable.h"
#include "giant/geometry/fbx.h"

#include "gltf_bytes.h"

#include "giant/anim/reach.h"

#include <cgltf.h>

#include <algorithm>
#include <array>
#include <charconv>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace giant::geometry {

namespace {

// Which texture coordinates a material's maps go by: the set (TEXCOORD_n) and KHR_texture_transform's
// tiling (offset, turn and scale) of its colour map (else of its first map). The mesh keeps one
// set of uvs, so a part's are read from that set with the tiling worked into them: a map on that
// set with that tiling (as nearly every file's are, all of them) is drawn just as the file says.
struct UvUse {
    cgltf_int set = 0;
    float offset[2] = {0.0f, 0.0f};
    float rotation = 0.0f;
    float scale[2] = {1.0f, 1.0f};
    bool operator==(const UvUse&) const = default;
    bool plain() const { return *this == UvUse{}; }
};

UvUse uv_use(const cgltf_texture_view& view) {
    UvUse use;
    use.set = view.texcoord;
    if (view.has_transform) {
        const cgltf_texture_transform& t = view.transform;
        if (t.has_texcoord) use.set = t.texcoord;
        const bool sane = std::isfinite(t.offset[0]) && std::isfinite(t.offset[1]) && std::isfinite(t.rotation) &&
                          std::isfinite(t.scale[0]) && std::isfinite(t.scale[1]);
        if (sane) {
            use.offset[0] = t.offset[0], use.offset[1] = t.offset[1];
            use.rotation = t.rotation;
            use.scale[0] = t.scale[0], use.scale[1] = t.scale[1];
        }
    }
    if (use.set < 0) use.set = 0;
    return use;
}

UvUse uv_use(const cgltf_material& m) {
    const cgltf_texture_view* views[] = {
        m.has_pbr_metallic_roughness ? &m.pbr_metallic_roughness.base_color_texture : nullptr,
        m.has_pbr_specular_glossiness && !m.has_pbr_metallic_roughness ? &m.pbr_specular_glossiness.diffuse_texture : nullptr,
        &m.normal_texture,
        m.has_pbr_metallic_roughness ? &m.pbr_metallic_roughness.metallic_roughness_texture : nullptr,
        &m.occlusion_texture,
        &m.emissive_texture,
        m.has_diffuse_transmission ? &m.diffuse_transmission.diffuse_transmission_color_texture : nullptr,
    };
    for (const cgltf_texture_view* view : views) {
        if (view != nullptr && view->texture != nullptr) return uv_use(*view);
    }
    return {};
}

struct FileContext {
    bool allow_files = false;      // false for memory imports: no external buffers
    std::filesystem::path folder;  // external buffers must be inside it
    u64 bytes_read = 0;            // all external buffers together
    const char* refusal = nullptr; // why a buffer was refused, for the error
};

// cgltf reads external buffers through these, so paths are UTF-8 on every
// platform (cgltf's own fopen is not, on Windows).
cgltf_result read_file(const cgltf_memory_options*, const cgltf_file_options* options,
                       const char* path, cgltf_size* size, void** data) {
    auto* context = static_cast<FileContext*>(options->user_data);
    if (!context->allow_files || path == nullptr) {
        return cgltf_result_file_not_found;
    }
    const std::string_view utf8(path);
    const std::filesystem::path file_path(std::u8string(utf8.begin(), utf8.end()));
    // A buffer URI may not reach outside the file's folder ("../"). The
    // check is on the normalised text; the file is opened as written, so
    // a symlinked folder still resolves the way the OS sees it.
    const std::filesystem::path relative =
        file_path.lexically_normal().lexically_relative(context->folder);
    if (relative.empty() || *relative.begin() == "..") {
        context->refusal = "a buffer file it refers to is outside the file's folder";
        return cgltf_result_file_not_found;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec)) {
        return cgltf_result_file_not_found;
    }
    std::ifstream file(file_path, std::ios::binary | std::ios::ate);
    if (!file) {
        return cgltf_result_file_not_found;
    }
    const std::streamoff length = file.tellg();
    if (length < 0 || static_cast<u64>(length) > k_max_import_file_bytes ||
        context->bytes_read + static_cast<u64>(length) > k_max_import_file_bytes) {
        context->refusal = "its buffer files are over 2 GiB together";
        return cgltf_result_io_error;
    }
    // cgltf passes the buffer's declared byteLength and trusts the data to
    // be that long; a shorter file must be refused here.
    if (*size != 0 && static_cast<u64>(length) < *size) {
        context->refusal = "a buffer file is shorter than the glTF says";
        return cgltf_result_data_too_short;
    }
    context->bytes_read += static_cast<u64>(length);
    void* memory = std::malloc(length > 0 ? static_cast<usize>(length) : 1);
    if (memory == nullptr) {
        return cgltf_result_out_of_memory;
    }
    file.seekg(0);
    if (length > 0 && !file.read(static_cast<char*>(memory), static_cast<std::streamsize>(length))) {
        std::free(memory);
        return cgltf_result_io_error;
    }
    *size = static_cast<cgltf_size>(length);
    *data = memory;
    return cgltf_result_success;
}

void release_file(const cgltf_memory_options*, const cgltf_file_options*, void* data) {
    std::free(data);
}

const char* describe(cgltf_result result) {
    switch (result) {
    case cgltf_result_data_too_short: return "the file is cut short";
    case cgltf_result_unknown_format: return "not a glTF or GLB file";
    case cgltf_result_invalid_json: return "the glTF JSON is malformed";
    case cgltf_result_invalid_gltf: return "the file is not valid glTF 2.0";
    case cgltf_result_file_not_found: return "a buffer file it refers to was not found";
    case cgltf_result_io_error: return "a file could not be read (or is over 2 GiB)";
    case cgltf_result_out_of_memory: return "out of memory";
    case cgltf_result_legacy_gltf: return "glTF 1.0 files are not supported; re-export as glTF 2.0";
    default: return "the file could not be read";
    }
}

struct DataDeleter {
    void operator()(cgltf_data* data) const { cgltf_free(data); }
};

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// The node's world matrix (column-major) applied to a point, and the matrix
// for its normals (the cofactor matrix, sign-corrected so mirrored nodes
// keep outward normals). `mirrored` is true when the determinant is negative.
struct NodeTransform {
    float m[16];
    float normal[9]; // rows
    bool mirrored = false;

    Vec3 point(const Vec3& p) const {
        return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    }
    // A tangent: carried by the matrix itself (not the normal matrix).
    Vec3 vector(const Vec3& v) const {
        return normalize_or_zero(Vec3{m[0] * v.x + m[4] * v.y + m[8] * v.z, m[1] * v.x + m[5] * v.y + m[9] * v.z,
                                      m[2] * v.x + m[6] * v.y + m[10] * v.z});
    }
    // A difference of two points (a morph's move): the matrix alone, unnormalised.
    Vec3 linear(const Vec3& v) const {
        return {m[0] * v.x + m[4] * v.y + m[8] * v.z, m[1] * v.x + m[5] * v.y + m[9] * v.z,
                m[2] * v.x + m[6] * v.y + m[10] * v.z};
    }
    Vec3 direction(const Vec3& n) const {
        return normalize_or_zero(Vec3{normal[0] * n.x + normal[1] * n.y + normal[2] * n.z,
                                      normal[3] * n.x + normal[4] * n.y + normal[5] * n.z,
                                      normal[6] * n.x + normal[7] * n.y + normal[8] * n.z});
    }
};

NodeTransform matrix_transform(const float* m) {
    NodeTransform t;
    std::copy_n(m, 16, t.m);
    // a(r, c) = element at row r, column c.
    const auto a = [&t](int r, int c) { return t.m[c * 4 + r]; };
    const float det = a(0, 0) * (a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1)) -
                      a(0, 1) * (a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0)) +
                      a(0, 2) * (a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0));
    t.mirrored = det < 0.0f;
    const float sign = t.mirrored ? -1.0f : 1.0f;
    // Cofactor matrix = det * inverse-transpose: the normal matrix up to scale.
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            t.normal[r * 3 + c] = sign * (a(r1, c1) * a(r2, c2) - a(r1, c2) * a(r2, c1));
        }
    }
    return t;
}

NodeTransform node_transform(const cgltf_node* node) {
    float m[16];
    cgltf_node_transform_world(node, m);
    return matrix_transform(m);
}

Mat4 world_matrix(const cgltf_node* node) {
    Mat4 m;
    if (node != nullptr) cgltf_node_transform_world(node, m.m);
    return m;
}

// An accessor the skin and clip readers may unpack: it has data in the
// file (so the work is bounded by the file's size), and no sparse values on
// an interleaved view (cgltf 1.15 reads those with the wrong stride).
bool readable(const cgltf_accessor* a) {
    return a != nullptr && a->buffer_view != nullptr &&
           (!a->is_sparse || a->stride == cgltf_calc_size(a->type, a->component_type));
}

// At most `bytes` of a C string, cut on a UTF-8 character's start, reading
// no further (names in a file may be huge).
std::string cut_name(const char* text, usize bytes) {
    usize size = 0;
    while (size <= bytes && text[size] != 0) ++size;
    if (size > bytes) {
        size = bytes;
        while (size > 0 && (static_cast<u8>(text[size]) & 0xC0) == 0x80) --size;
    }
    return std::string(text, size);
}

// Where a primitive's vertices go: the mesh, and (skinned) their weights:
// all on one joint (`rigid`), or read from the primitive's own joints and
// weights, which index `skin_joints` (the skin's joints, as skeleton joints).
struct Target {
    TriangleMesh* mesh = nullptr;
    std::vector<SkinWeights>* weights = nullptr;
    std::vector<u32>* colors = nullptr; // (skinned: the colours painted on the vertices)
    i32 rigid = -1;
    const std::vector<u16>* skin_joints = nullptr;
    // Skinned: the mesh's morph targets (merged by name over the file's
    // meshes); null: morph targets are dropped.
    std::vector<MorphTarget>* morphs = nullptr;
    // Where the node's line primitives (hair curves) stand at rest in the
    // file's space; null: as `transform` places its triangles.
    const NodeTransform* curves = nullptr;
    // A skinned mesh's own lines are skinned to where they stand at rest:
    // the rest pose's skin matrices (with `skin_joints`); null: not skinned.
    const std::vector<Mat4>* curve_skin = nullptr;
};

class Importer {
public:
    Importer(ImportResult& result, u64 morph_values) : m_result(result), m_morph_values(morph_values) {}

    bool node(const cgltf_node* node) {
        if (node->mesh == nullptr) {
            return true;
        }
        Target target;
        target.mesh = &m_result.mesh;
        if (m_local) {
            constexpr float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            return mesh(node, matrix_transform(identity), target);
        }
        return mesh(node, node_transform(node), target);
    }
    // Nodes' meshes in their own frame (import_gltf_node), not the file's.
    void set_local(bool local) { m_local = local; }

    // Per vertex of the target mesh: non-zero where the file gave its tangent
    // (generate_tangents makes the others).
    std::span<const u8> tangents_given() const { return m_given; }

    // Targets `a` and `b` of a mesh move every primitive alike (1): each attribute of one is the
    // other's, the same accessor or the same values (read only as far as the primitive's
    // vertices, charged to the import's morph budget: -1 past it); 0 when not.
    int same_target(const cgltf_mesh& gm, cgltf_size a, cgltf_size b) {
        for (cgltf_size p = 0; p < gm.primitives_count; ++p) {
            const cgltf_primitive& prim = gm.primitives[p];
            if (a >= prim.targets_count || b >= prim.targets_count) return 0;
            const cgltf_morph_target& ta = prim.targets[a];
            const cgltf_morph_target& tb = prim.targets[b];
            if (ta.attributes_count != tb.attributes_count) return 0;
            const cgltf_accessor* positions = nullptr;
            for (cgltf_size i = 0; i < prim.attributes_count; ++i) {
                if (prim.attributes[i].type == cgltf_attribute_type_position) positions = prim.attributes[i].data;
            }
            for (cgltf_size i = 0; i < tb.attributes_count; ++i) {
                const cgltf_attribute& attribute = tb.attributes[i];
                const cgltf_accessor* other = nullptr;
                for (cgltf_size j = 0; j < ta.attributes_count; ++j) {
                    if (ta.attributes[j].type == attribute.type && ta.attributes[j].index == attribute.index) other = ta.attributes[j].data;
                }
                const cgltf_accessor* mine = attribute.data;
                if (other == mine) continue;
                if (other == nullptr || mine == nullptr || positions == nullptr || other->count != mine->count ||
                    mine->count != positions->count || other->type != mine->type) {
                    return 0;
                }
                m_morph_values_read += mine->count;
                if (m_morph_values_read > m_morph_values) return -1;
                const cgltf_size floats = cgltf_accessor_unpack_floats(mine, nullptr, 0);
                if (floats != cgltf_accessor_unpack_floats(other, nullptr, 0)) return 0;
                m_compare_a.resize(floats);
                m_compare_b.resize(floats);
                if (cgltf_accessor_unpack_floats(mine, m_compare_a.data(), floats) != floats ||
                    cgltf_accessor_unpack_floats(other, m_compare_b.data(), floats) != floats || m_compare_a != m_compare_b) {
                    return 0;
                }
            }
        }
        return 1;
    }

    // Its mesh's primitives into `target`, placed by `transform`.
    bool mesh(const cgltf_node* node, const NodeTransform& transform, const Target& target) {
        m_unpacked.clear();
        m_unpacked_floats.clear();
        m_unpacked4.clear();
        // Which of the target's morphs each of this mesh's targets adds to
        // (by name; -1: dropped).
        m_morph_slot.clear();
        const cgltf_mesh& gm = *node->mesh;
        const cgltf_size target_count = gm.primitives_count > 0 ? gm.primitives[0].targets_count : 0;
        if (target.morphs != nullptr && target_count > 0) {
            if (target_count > k_max_morph_targets * 4) {
                return fail("a mesh has more than " + std::to_string(k_max_morph_targets * 4) + " morph targets");
            }
            // (Bounded per node too: a mesh may be shown by many.)
            m_morph_values_read += target_count;
            if (m_morph_values_read > m_morph_values) {
                return fail("the file's morph targets move more than " + std::to_string(m_morph_values / 1000000) + " million vertices");
            }
            // Names to slots, kept over the import (not rebuilt per node).
            if (m_morph_owner != target.morphs) {
                m_morph_owner = target.morphs;
                m_morph_slots.clear();
                for (usize m = 0; m < target.morphs->size(); ++m) {
                    m_morph_slots.emplace((*target.morphs)[m].name, static_cast<i32>(m));
                }
            }
            m_claimed.resize(k_max_morph_targets, 0);
            m_first_of_name.clear();
            // A node's own weights stand over its mesh's (glTF).
            const cgltf_float* rest = node->weights_count > 0 ? node->weights : gm.weights;
            const cgltf_size rest_count = node->weights_count > 0 ? node->weights_count : gm.weights_count;
            for (cgltf_size k = 0; k < target_count; ++k) {
                // At most k_max_morph_name_bytes, read no further than that.
                std::string name;
                if (k < gm.target_names_count && gm.target_names[k] != nullptr && gm.target_names[k][0] != 0) {
                    name = cut_name(gm.target_names[k], k_max_morph_name_bytes);
                } else {
                    const char* mesh_name = gm.name != nullptr && gm.name[0] != 0 ? gm.name : "mesh";
                    const std::string suffix = "#" + std::to_string(k);
                    name = cut_name(mesh_name, k_max_morph_name_bytes - suffix.size()) + suffix;
                }
                // A name twice in one mesh: an exact copy of the first (as Character Creator's hair
                // shapes come) adds nothing and is passed over; one that moves otherwise is kept as
                // "name (2)" (then 3, ...), so what it moves is not lost.
                const std::string first = name;
                std::vector<cgltf_size>& had = m_first_of_name[first];
                bool exact = false;
                for (const cgltf_size earlier : had) {
                    const int same = same_target(gm, earlier, k);
                    if (same < 0) return fail("the file's morph targets move more than " + std::to_string(m_morph_values / 1000000) + " million vertices");
                    exact = same > 0;
                    if (exact) break;
                }
                if (exact) {
                    warn_once(m_warned_morph_copies, "a mesh's morph targets repeating another of the same name exactly were passed over (no change)");
                    m_morph_slot.push_back(-1);
                    continue;
                }
                had.push_back(k);
                for (u32 copy = 2;; ++copy) {
                    const auto it = m_morph_slots.find(name);
                    if (it == m_morph_slots.end() || m_claimed[static_cast<usize>(it->second)] == 0) break;
                    const std::string suffix = " (" + std::to_string(copy) + ")";
                    name = cut_name(first.c_str(), k_max_morph_name_bytes - suffix.size()) + suffix;
                    if (copy == 2) warn_once(m_warned_morph_names, "a mesh's morph targets repeating a name but moving otherwise were kept as \"name (2)\"");
                }
                i32 slot = -1;
                if (const auto it = m_morph_slots.find(name); it != m_morph_slots.end()) {
                    slot = it->second;
                } else if (target.morphs->size() < k_max_morph_targets) {
                    slot = static_cast<i32>(target.morphs->size());
                    m_morph_slots.emplace(name, slot);
                    target.morphs->emplace_back().name = std::move(name);
                } else {
                    warn_once(m_warned_morph_count,
                              "morph targets past the " + std::to_string(k_max_morph_targets) + "th were skipped");
                    m_morph_slot.push_back(-1);
                    continue;
                }
                m_claimed[static_cast<usize>(slot)] = 1;
                // The rest weight: the first mesh's that gives one not 0.
                const float w = k < rest_count ? rest[k] : 0.0f;
                MorphTarget& morph = (*target.morphs)[static_cast<usize>(slot)];
                if (std::isfinite(w) && morph.weight == 0.0f) morph.weight = w;
                m_morph_slot.push_back(slot);
            }
            for (const i32 slot : m_morph_slot) {
                if (slot >= 0) m_claimed[static_cast<usize>(slot)] = 0;
            }
            m_mesh_slots[node->mesh] = m_morph_slot;
        }
        for (cgltf_size i = 0; i < node->mesh->primitives_count; ++i) {
            const usize before = target.mesh->indices.size();
            if (!primitive(node->mesh->primitives[i], transform, target)) {
                return false;
            }
            const u64 added = (target.mesh->indices.size() - before) / 3;
            if (added > 0) {
                m_material_triangles[node->mesh->primitives[i].material] += added; // null: glTF's default
                m_triangle_material.insert(m_triangle_material.end(), added, node->mesh->primitives[i].material);
            }
        }
        return true;
    }

    // Which morph each of a mesh's targets went to (-1: dropped), for
    // weight animation; null for a mesh read without morphs.
    const std::vector<i32>* morph_slots(const cgltf_mesh* mesh) const {
        const auto it = m_mesh_slots.find(mesh);
        return it == m_mesh_slots.end() ? nullptr : &it->second;
    }

    // Triangles drawn with each material (of the meshes read; null: none given).
    const std::unordered_map<const cgltf_material*, u64>& material_triangles() const { return m_material_triangles; }
    // Each triangle's, in the order the triangles were read.
    const std::vector<const cgltf_material*>& triangle_material() const { return m_triangle_material; }

    bool fail(std::string text) {
        m_result.error = std::move(text);
        return false;
    }

    void warn_once(bool& flag, const std::string& text) {
        if (!flag) {
            flag = true;
            m_result.warnings.emplace_back(text);
        }
    }

private:
    std::unordered_map<const cgltf_material*, u64> m_material_triangles;
    std::vector<const cgltf_material*> m_triangle_material;
    // A vertex's joints and weights from up to two sets: the four heaviest,
    // in 255ths summing to 255.
    bool vertex_weights(const std::array<const std::vector<Vec4>*, 2>& joints,
                        const std::array<const std::vector<Vec4>*, 2>& weights, usize v,
                        const std::vector<u16>& skin_joints, SkinWeights& out) {
        std::array<std::pair<float, u32>, 8> found{};
        usize count = 0;
        for (usize set = 0; set < 2; ++set) {
            if (joints[set] == nullptr || weights[set] == nullptr) continue;
            const Vec4 j = (*joints[set])[v];
            const Vec4 w = (*weights[set])[v];
            const float js[4] = {j.x, j.y, j.z, j.w};
            const float ws[4] = {w.x, w.y, w.z, w.w};
            for (usize k = 0; k < 4; ++k) {
                if (!std::isfinite(ws[k]) || ws[k] < 0.0f) return fail("a vertex weight is negative or not a number");
                if (ws[k] == 0.0f) continue;
                if (!(js[k] >= 0.0f) || js[k] >= static_cast<float>(skin_joints.size())) {
                    return fail("a vertex names a joint the skin does not have");
                }
                const u32 joint = skin_joints[static_cast<usize>(js[k])];
                bool merged = false;
                for (usize i = 0; i < count; ++i) {
                    if (found[i].second == joint) {
                        found[i].first += ws[k];
                        merged = true;
                    }
                }
                if (!merged) found[count++] = {ws[k], joint};
            }
        }
        out = {};
        if (count == 0) {
            // No weight at all: on the first joint it lists.
            warn_once(m_warned_unweighted, "vertices with no joint weights were bound to their first joint");
            const float j0 = joints[0] != nullptr ? (*joints[0])[v].x : 0.0f;
            const usize index = j0 >= 0.0f && j0 < static_cast<float>(skin_joints.size()) ? static_cast<usize>(j0) : 0;
            out.joints[0] = skin_joints.empty() ? 0 : skin_joints[index];
            out.weights[0] = 255;
            return true;
        }
        // Heaviest first (an insertion sort: at most eight).
        for (usize i = 1; i < count; ++i) {
            for (usize k = i; k > 0; --k) {
                const auto& x = found[k - 1];
                const auto& y = found[k];
                if (y.first > x.first || (y.first == x.first && y.second < x.second)) {
                    std::swap(found[k - 1], found[k]);
                } else {
                    break;
                }
            }
        }
        if (count > 4) {
            warn_once(m_warned_weights, "vertices moved by more than four joints keep the four heaviest");
            count = 4;
        }
        float total = 0.0f;
        for (usize i = 0; i < count; ++i) total += found[i].first;
        if (!std::isfinite(total) || !(total > 0.0f)) return fail("a vertex's weights are too large to add up");
        // 255ths by largest remainder, so they sum to 255 exactly.
        std::array<float, 4> rest{};
        u32 given = 0;
        for (usize i = 0; i < count; ++i) {
            const float share = found[i].first / total * 255.0f;
            const float whole = std::floor(share);
            out.joints[i] = static_cast<u16>(found[i].second);
            out.weights[i] = static_cast<u8>(whole);
            rest[i] = share - whole;
            given += static_cast<u32>(whole);
        }
        while (given < 255) {
            usize best = 0;
            for (usize i = 1; i < count; ++i) {
                if (rest[i] > rest[best]) best = i;
            }
            ++out.weights[best];
            rest[best] = -1.0f;
            ++given;
        }
        return true;
    }

    // A vec4 accessor as floats (joints and weights), read once per node:
    // a file of hair strips is a primitive a strand over shared vertices.
    // Null (and failed) when it cannot be used.
    const std::vector<Vec4>* unpack4(const cgltf_accessor* accessor, usize count, bool joints) {
        if (accessor->type != cgltf_type_vec4 || accessor->count != count) {
            fail("a skinned mesh's joints or weights do not match its vertices");
            return nullptr;
        }
        if (!readable(accessor)) {
            fail("a skinned mesh's joints or weights have no data, or are sparse and interleaved");
            return nullptr;
        }
        if (joints && ((accessor->component_type != cgltf_component_type_r_8u &&
                        accessor->component_type != cgltf_component_type_r_16u) ||
                       accessor->normalized)) {
            fail("a skinned mesh's joint indices are not unsigned bytes or shorts");
            return nullptr;
        }
        if (const auto it = m_unpacked4.find(accessor); it != m_unpacked4.end()) {
            return &it->second;
        }
        std::vector<Vec4>& out = m_unpacked4[accessor];
        out.assign(count, Vec4{});
        if (count > 0 && cgltf_accessor_unpack_floats(accessor, &out[0].x, count * 4) != count * 4) {
            fail("could not read joints or weights");
            return nullptr;
        }
        return &out;
    }

    // A uv (2) or tangent (4) accessor as floats, read once per node. Its
    // count matches the positions', so it is not counted again.
    const std::vector<float>* unpack_floats(const cgltf_accessor* accessor, usize components) {
        if (const auto it = m_unpacked_floats.find(accessor); it != m_unpacked_floats.end()) {
            return &it->second;
        }
        std::vector<float>& out = m_unpacked_floats[accessor];
        // (Many accessors over one stretch of the file cost it nothing: what is read of them is bounded.)
        m_floats_read += accessor->count;
        if (m_floats_read > k_max_import_triangles * 3 * 4) {
            fail("the file's vertices have too many texture coordinates, tangents and colours");
            return nullptr;
        }
        const usize n = accessor->count * components;
        out.resize(n);
        if (n > 0 && cgltf_accessor_unpack_floats(accessor, out.data(), n) != n) {
            fail("could not read vertex data");
            return nullptr;
        }
        return &out;
    }

    // A line primitive's curves (hair strands): a strip or loop is one, the
    // segments of a list are joined where one starts at the vertex the last
    // ended on (or at the very same place). Kept where `transform` places
    // them; curves with a point that is no number, under two points or of
    // no length are left out.
    bool curves(const cgltf_primitive& prim, const NodeTransform& transform, const Target& target) {
        const cgltf_accessor* positions = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
        if (positions == nullptr || positions->type != cgltf_type_vec3) {
            warn_once(m_warned_positions, "a primitive without vec3 positions was skipped");
            return true;
        }
        const cgltf_size vertex_count = positions->count;
        const cgltf_size index_count = prim.indices != nullptr ? prim.indices->count : vertex_count;
        // Bound the work by what is kept, over the whole file (a mesh of
        // lines may be shown by many nodes, and index data costs a byte an
        // index): once the curves are full nothing more is read, a strip
        // that cannot fit is not read, and lines read in all are counted.
        // Hair is extra: lines that cannot be read are skipped with a
        // warning, where triangles would refuse the file.
        const bool list = prim.type == cgltf_primitive_type_lines;
        if (m_result.curves.size() >= k_max_import_curves || m_curve_points >= k_max_import_curve_points ||
            index_count > k_max_import_curve_points * 2 - m_line_indices ||
            (!list && index_count > k_max_import_curve_points - m_curve_points)) {
            warn_once(m_warned_curves, "hair curves past the first 262144 (or 16 million points) were skipped");
            return true;
        }
        // (As for triangles: real data only, and no sparse values on interleaved buffers.)
        bool readable_lines = positions->buffer_view != nullptr && (prim.indices == nullptr || prim.indices->buffer_view != nullptr);
        for (const cgltf_accessor* a : std::initializer_list<const cgltf_accessor*>{positions, prim.indices}) {
            readable_lines = readable_lines && (a == nullptr || !a->is_sparse || a->stride == cgltf_calc_size(a->type, a->component_type));
        }
        if (!readable_lines) {
            warn_once(m_warned_lines, "lines without data, or sparse on interleaved buffers, were skipped");
            return true;
        }
        m_line_indices += index_count;
        const std::vector<Vec3>* p = unpack(positions, true);
        if (p == nullptr) {
            return false;
        }
        std::vector<u32> indices(index_count);
        if (prim.indices != nullptr) {
            if (index_count > 0 &&
                cgltf_accessor_unpack_indices(prim.indices, indices.data(), sizeof(u32), index_count) != index_count) {
                return fail("could not read line indices");
            }
            for (const u32 i : indices) {
                if (i >= vertex_count) {
                    return fail("a line index is out of range");
                }
            }
        } else {
            for (cgltf_size i = 0; i < index_count; ++i) {
                indices[i] = static_cast<u32>(i);
            }
        }
        // A skinned mesh's lines: each point where its joints hold it at rest.
        std::array<const std::vector<Vec4>*, 2> joint_sets{};
        std::array<const std::vector<Vec4>*, 2> weight_sets{};
        const bool skinned = target.curve_skin != nullptr && target.skin_joints != nullptr;
        if (skinned) {
            for (cgltf_int set = 0; set < 2; ++set) {
                const cgltf_accessor* j = cgltf_find_accessor(&prim, cgltf_attribute_type_joints, set);
                const cgltf_accessor* w = cgltf_find_accessor(&prim, cgltf_attribute_type_weights, set);
                if (j == nullptr || w == nullptr) continue;
                const std::vector<Vec4>* joints = unpack4(j, vertex_count, true);
                const std::vector<Vec4>* weights = joints != nullptr ? unpack4(w, vertex_count, false) : nullptr;
                if (weights == nullptr) {
                    return false;
                }
                joint_sets[static_cast<usize>(set)] = joints;
                weight_sets[static_cast<usize>(set)] = weights;
            }
        }
        std::vector<Vec3> curve;
        bool sound = true;
        bool failed = false;
        float run = 0.0f; // its length so far
        const auto add = [&](u32 index) {
            Vec3 at = transform.point((*p)[index]);
            if (skinned) {
                SkinWeights w;
                if (!vertex_weights(joint_sets, weight_sets, index, *target.skin_joints, w)) {
                    failed = true;
                    return;
                }
                Vec3 held{};
                float all = 0.0f;
                for (usize k = 0; k < w.joints.size(); ++k) {
                    if (w.weights[k] == 0 || w.joints[k] >= target.curve_skin->size()) continue;
                    const Mat4& m = (*target.curve_skin)[w.joints[k]];
                    const float share = static_cast<float>(w.weights[k]);
                    held = held + Vec3{m.at(0, 0) * at.x + m.at(0, 1) * at.y + m.at(0, 2) * at.z + m.at(0, 3),
                                       m.at(1, 0) * at.x + m.at(1, 1) * at.y + m.at(1, 2) * at.z + m.at(1, 3),
                                       m.at(2, 0) * at.x + m.at(2, 1) * at.y + m.at(2, 2) * at.z + m.at(2, 3)} * share;
                    all += share;
                }
                if (all > 0.0f) at = held * (1.0f / all);
            }
            sound = sound && std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
            if (sound && !curve.empty()) run += length(at - curve.back());
            curve.push_back(at);
        };
        const auto end = [&] {
            // (One of no length is no strand.)
            if (sound && curve.size() >= 2 && std::isfinite(run) && run > 0.0f) {
                if (m_result.curves.size() >= k_max_import_curves || m_curve_points + curve.size() > k_max_import_curve_points) {
                    warn_once(m_warned_curves, "hair curves past the first 262144 (or 16 million points) were skipped");
                } else {
                    m_curve_points += curve.size();
                    m_result.curves.push_back(curve);
                }
            }
            curve.clear();
            sound = true;
            run = 0.0f;
        };
        if (list) {
            // (Joined where a segment starts on the vertex the last ended
            // on, or at the very same place: lines without indices repeat
            // their vertices.)
            u32 last = 0;
            for (usize i = 0; i + 1 < indices.size() && !failed; i += 2) {
                const Vec3& from = (*p)[indices[i]];
                const Vec3& before = (*p)[last];
                if (curve.empty() || (indices[i] != last && !(from.x == before.x && from.y == before.y && from.z == before.z))) {
                    end();
                    add(indices[i]);
                }
                add(indices[i + 1]);
                last = indices[i + 1];
            }
        } else {
            for (usize i = 0; i < indices.size() && !failed; ++i) add(indices[i]);
        }
        if (failed) return false; // (vertex_weights said why)
        end();
        return true;
    }

    // A vec3 accessor as floats, read once per node (primitives often share
    // one). Positions are counted against the file's vertex budget; normals
    // match them in count, so they are not counted again.
    const std::vector<Vec3>* unpack(const cgltf_accessor* accessor, bool count_vertices) {
        if (const auto it = m_unpacked.find(accessor); it != m_unpacked.end()) {
            return &it->second;
        }
        const cgltf_size count = accessor->count;
        m_vertices_read += count_vertices ? count : 0;
        if (m_vertices_read > k_max_import_vertices) {
            fail("the file has more than 48 million vertices");
            return nullptr;
        }
        std::vector<Vec3>& out = m_unpacked[accessor];
        out.resize(count);
        if (count > 0 && cgltf_accessor_unpack_floats(accessor, &out[0].x, count * 3) != count * 3) {
            fail("could not read vertex data");
            return nullptr;
        }
        return &out;
    }

    bool primitive(const cgltf_primitive& prim, const NodeTransform& transform, const Target& target) {
        if (prim.type == cgltf_primitive_type_lines || prim.type == cgltf_primitive_type_line_strip ||
            prim.type == cgltf_primitive_type_line_loop) {
            return curves(prim, target.curves != nullptr ? *target.curves : transform, target);
        }
        if (prim.type != cgltf_primitive_type_triangles &&
            prim.type != cgltf_primitive_type_triangle_strip &&
            prim.type != cgltf_primitive_type_triangle_fan) {
            warn_once(m_warned_type, "points are skipped: only triangles and lines are imported");
            return true;
        }
        if (prim.has_draco_mesh_compression) {
            return fail("Draco-compressed meshes are not supported; re-export without compression");
        }
        if (prim.targets_count > 0 && target.morphs == nullptr) {
            warn_once(m_warned_morph, "morph targets are imported for skinned meshes only: the base shape was kept");
        }
        const cgltf_accessor* positions = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
        if (positions == nullptr || positions->type != cgltf_type_vec3) {
            warn_once(m_warned_positions, "a primitive without vec3 positions was skipped");
            return true;
        }
        const cgltf_size vertex_count = positions->count;
        const cgltf_accessor* normals = cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0);
        if (normals != nullptr && (normals->type != cgltf_type_vec3 || normals->count != vertex_count)) {
            normals = nullptr;
            warn_once(m_warned_normals, "unusable normals were replaced by flat ones");
        }
        // Texture coordinates (floats, or normalised integers), and tangents
        // (used only with the file's normals, as glTF asks).
        // (The set and tiling its material's maps go by: uv_use.)
        const UvUse use = prim.material != nullptr ? uv_use(*prim.material) : UvUse{};
        const cgltf_accessor* uvs = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, use.set);
        const bool first_set = use.set == 0 || uvs == nullptr;
        if (uvs == nullptr && use.set != 0) {
            uvs = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, 0);
            warn_once(m_warned_uv_set, "a material's maps go by a set of texture coordinates its mesh does not have: "
                                       "its first set was used");
        }
        if (uvs != nullptr && (uvs->type != cgltf_type_vec2 || uvs->count != vertex_count)) {
            uvs = nullptr;
            warn_once(m_warned_uvs, "unusable texture coordinates were left at 0");
        }
        // (The file's tangents run along TEXCOORD_0 as it stands: with another set, a turn or a
        // flip they are made from the uvs instead.)
        const bool own_tangents = first_set && use.rotation == 0.0f && use.scale[0] > 0.0f && use.scale[1] > 0.0f;
        const cgltf_accessor* tangents = own_tangents ? cgltf_find_accessor(&prim, cgltf_attribute_type_tangent, 0) : nullptr;
        if (tangents != nullptr && (normals == nullptr || tangents->type != cgltf_type_vec4 ||
                                    tangents->count != vertex_count)) {
            if (normals != nullptr) warn_once(m_warned_tangents, "unusable tangents were made from the uvs");
            tangents = nullptr;
        }
        const cgltf_size index_count = prim.indices != nullptr ? prim.indices->count : vertex_count;
        // Bound the work before allocating: any primitive type makes at
        // most index_count triangles. Vertices are counted over the whole
        // file (a mesh shared by many nodes is read once per node), since an
        // accessor without data costs nothing in the file.
        if (index_count > k_max_import_triangles * 3) {
            return fail("the mesh has more than 16 million triangles");
        }
        // Accessors without a bufferView are zeros and cost nothing in the
        // file, so positions and indices must have real data: that keeps
        // the work bounded by the file's size. (This also refuses sparse
        // positions over a zero base, which no common exporter writes.)
        if (positions->buffer_view == nullptr || (prim.indices != nullptr && prim.indices->buffer_view == nullptr)) {
            return fail("a mesh has positions or indices without data");
        }
        // cgltf 1.15 reads sparse values with the base view's stride, but
        // the spec packs them tightly: refuse rather than read wrong data.
        for (const cgltf_accessor* a :
             std::initializer_list<const cgltf_accessor*>{positions, normals, uvs, tangents, prim.indices}) {
            if (a != nullptr && a->is_sparse &&
                a->stride != cgltf_calc_size(a->type, a->component_type)) {
                return fail("sparse accessors on interleaved buffers are not supported");
            }
        }
        const std::vector<Vec3>* p = unpack(positions, true);
        if (p == nullptr) {
            return false;
        }
        const std::vector<Vec3>* n = normals != nullptr ? unpack(normals, false) : nullptr;
        if (normals != nullptr && n == nullptr) {
            return false;
        }
        const std::vector<float>* uv = uvs != nullptr ? unpack_floats(uvs, 2) : nullptr;
        const std::vector<float>* tan = tangents != nullptr ? unpack_floats(tangents, 4) : nullptr;
        if ((uvs != nullptr && uv == nullptr) || (tangents != nullptr && tan == nullptr)) {
            return false;
        }
        if (uv != nullptr) m_result.has_uvs = true;
        // The colours painted on the vertices (the first set), as the file has them.
        const cgltf_accessor* painted = cgltf_find_accessor(&prim, cgltf_attribute_type_color, 0);
        const usize channels = painted != nullptr && painted->type == cgltf_type_vec4 ? 4 : 3;
        const std::vector<float>* paint = nullptr;
        if (painted != nullptr) {
            const bool numbers = painted->component_type == cgltf_component_type_r_32f ||
                                 (painted->normalized && (painted->component_type == cgltf_component_type_r_8u ||
                                                          painted->component_type == cgltf_component_type_r_16u));
            if (!numbers || (painted->type != cgltf_type_vec3 && painted->type != cgltf_type_vec4) || painted->count != vertex_count ||
                !readable(painted)) {
                warn_once(m_warned_paint, "colours painted on a mesh's vertices could not be read and were left white");
            } else {
                paint = unpack_floats(painted, channels);
                if (paint == nullptr) return false;
            }
        }
        const auto paint_of = [paint, channels](u32 i) {
            if (paint == nullptr) return k_no_paint;
            u32 rgba = channels == 4 ? 0u : 0xFF000000u;
            for (usize k = 0; k < channels; ++k) {
                const float c = (*paint)[usize{i} * channels + k];
                rgba |= static_cast<u32>(std::lround(std::clamp(std::isfinite(c) ? c : 1.0f, 0.0f, 1.0f) * 255.0f)) << (8 * k);
            }
            return rgba;
        };
        // KHR_texture_transform: scaled, turned, then moved.
        const float uv_cos = std::cos(use.rotation), uv_sin = std::sin(use.rotation);
        const bool uv_plain = use.plain() || (use.set != 0 && UvUse{use.set} == use);
        const auto uv_of = [uv, use, uv_cos, uv_sin, uv_plain](u32 i) {
            if (uv == nullptr) return TexCoord{};
            float u = (*uv)[usize{i} * 2], v = (*uv)[usize{i} * 2 + 1];
            if (!uv_plain) {
                const float su = u * use.scale[0], sv = v * use.scale[1];
                u = uv_cos * su + uv_sin * sv + use.offset[0];
                v = -uv_sin * su + uv_cos * sv + use.offset[1];
            }
            return std::isfinite(u) && std::isfinite(v) ? TexCoord{u, v} : TexCoord{};
        };
        std::vector<u32> indices(index_count);
        if (prim.indices != nullptr) {
            if (index_count > 0 &&
                cgltf_accessor_unpack_indices(prim.indices, indices.data(), sizeof(u32), index_count) !=
                    index_count) {
                return fail("could not read triangle indices");
            }
            for (const u32 i : indices) {
                if (i >= vertex_count) {
                    return fail("a triangle index is out of range");
                }
            }
        } else {
            for (cgltf_size i = 0; i < index_count; ++i) {
                indices[i] = static_cast<u32>(i);
            }
        }
        const std::vector<u32> triangles = to_triangle_list(prim.type, indices, transform.mirrored);

        TriangleMesh& mesh = *target.mesh;
        if ((mesh.indices.size() + triangles.size()) / 3 > k_max_import_triangles) {
            return fail("the mesh has more than 16 million triangles");
        }
        // Skinned: each vertex's joints and weights, read like its position.
        std::array<const std::vector<Vec4>*, 2> joint_sets{};
        std::array<const std::vector<Vec4>*, 2> weight_sets{};
        if (target.weights != nullptr && target.rigid < 0) {
            for (cgltf_int set = 0; set < 2; ++set) {
                const cgltf_accessor* j = cgltf_find_accessor(&prim, cgltf_attribute_type_joints, set);
                const cgltf_accessor* w = cgltf_find_accessor(&prim, cgltf_attribute_type_weights, set);
                if (j == nullptr || w == nullptr) continue;
                const std::vector<Vec4>* joints = unpack4(j, vertex_count, true);
                const std::vector<Vec4>* weights = joints != nullptr ? unpack4(w, vertex_count, false) : nullptr;
                if (weights == nullptr) {
                    return false;
                }
                joint_sets[static_cast<usize>(set)] = joints;
                weight_sets[static_cast<usize>(set)] = weights;
            }
            if (cgltf_find_accessor(&prim, cgltf_attribute_type_joints, 2) != nullptr) {
                warn_once(m_warned_weights, "vertices moved by more than four joints keep the four heaviest");
            }
        }
        const auto weigh = [&](u32 v) {
            const u32 color = paint_of(v);
            if ((color & 0xFFFFFFu) != 0xFFFFFFu) m_result.painted = true;
            if (target.colors != nullptr) target.colors->push_back(color);
            if (target.weights == nullptr) return true;
            SkinWeights w;
            if (target.rigid >= 0) {
                w.joints[0] = static_cast<u16>(target.rigid);
                w.weights[0] = 255;
            } else if (!vertex_weights(joint_sets, weight_sets, v, *target.skin_joints, w)) {
                return false;
            }
            target.weights->push_back(w);
            return true;
        };
        // Only the vertices that triangles use are kept, so the mesh stays
        // bounded by its triangle count.
        constexpr u32 unused = ~u32{0};
        const usize first_vertex = mesh.vertices.size();
        m_sources.clear(); // per vertex added: the primitive's vertex it came from
        m_remap.assign(vertex_count, unused);
        m_points.resize(vertex_count);
        for (const u32 i : triangles) {
            if (m_remap[i] == unused) {
                m_points[i] = transform.point((*p)[i]);
                if (!finite(m_points[i])) {
                    return fail("a vertex position is not a finite number");
                }
                m_remap[i] = 0;
            }
        }
        if (n != nullptr) {
            for (const u32 i : triangles) {
                if (m_remap[i] == 0) {
                    m_remap[i] = static_cast<u32>(mesh.vertices.size()) + 1;
                    Vec3 d = transform.direction((*n)[i]);
                    if (!finite(d) || length_squared(d) == 0.0f) {
                        d = {0, 1, 0};
                    }
                    Vertex vertex{m_points[i], d, uv_of(i)};
                    u8 given = 0;
                    if (tan != nullptr) {
                        const float* t4 = &(*tan)[usize{i} * 4];
                        const Vec3 t = transform.vector({t4[0], t4[1], t4[2]});
                        if (finite(t) && length_squared(t) > 0.0f && std::isfinite(t4[3])) {
                            vertex.tangent = t;
                            // A mirroring node turns the bitangent the other way.
                            vertex.bitangent_sign = (t4[3] < 0.0f) != transform.mirrored ? -1.0f : 1.0f;
                            given = 1;
                        }
                    }
                    mesh.vertices.push_back(vertex);
                    m_given.push_back(given);
                    m_sources.push_back(i);
                    if (!weigh(i)) return false;
                }
                mesh.indices.push_back(m_remap[i] - 1);
            }
        } else {
            // glTF: without normals, a mesh is flat shaded.
            for (usize t = 0; t + 2 < triangles.size(); t += 3) {
                const Vec3 a = m_points[triangles[t]], b = m_points[triangles[t + 1]],
                           c = m_points[triangles[t + 2]];
                Vec3 face = normalize_or_zero(cross(b - a, c - a));
                if (length_squared(face) == 0.0f) {
                    face = {0, 1, 0};
                }
                const u32 base = static_cast<u32>(mesh.vertices.size());
                mesh.vertices.push_back({a, face, uv_of(triangles[t])});
                mesh.vertices.push_back({b, face, uv_of(triangles[t + 1])});
                mesh.vertices.push_back({c, face, uv_of(triangles[t + 2])});
                m_given.insert(m_given.end(), 3, 0);
                for (usize k = 0; k < 3; ++k) {
                    m_sources.push_back(triangles[t + k]);
                    if (!weigh(triangles[t + k])) return false;
                }
                mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
            }
        }
        if (target.morphs != nullptr && prim.targets_count > 0) {
            return morphs(prim, transform, *target.morphs, first_vertex, n != nullptr);
        }
        return true;
    }

    // A unit vector, or +Y for zero (as the import does for its normals).
    static Vec3 up_if_zero(const Vec3& unit) {
        return !finite(unit) || length_squared(unit) == 0.0f ? Vec3{0, 1, 0} : unit;
    }

    // A vec3 accessor of a morph target, for one primitive (not cached:
    // a mesh may have hundreds). Not readable(): a target without a
    // bufferView is zeros (sparse values over them are common), so its
    // reads are bounded by the vertices instead.
    bool unpack_delta(const cgltf_accessor* accessor, cgltf_size vertex_count, std::vector<Vec3>& out) {
        if (accessor->type != cgltf_type_vec3 || accessor->count != vertex_count) {
            return fail("a morph target does not match its mesh's vertices");
        }
        if (accessor->is_sparse && accessor->stride != cgltf_calc_size(accessor->type, accessor->component_type)) {
            return fail("sparse accessors on interleaved buffers are not supported");
        }
        // Bounded like vertices (a target over zeros costs the file nothing).
        m_morph_values_read += vertex_count;
        if (m_morph_values_read > m_morph_values) {
            return fail("the file's morph targets move more than " + std::to_string(m_morph_values / 1000000) + " million vertices");
        }
        out.resize(vertex_count);
        if (vertex_count > 0 && cgltf_accessor_unpack_floats(accessor, &out[0].x, vertex_count * 3) != vertex_count * 3) {
            return fail("could not read a morph target");
        }
        return true;
    }

    // The primitive's morph targets on the vertices it added (from
    // `first_vertex`, each from m_sources): what each moves, placed by
    // `transform`. Flat-shaded vertices (no file normals) take their face's
    // turn.
    bool morphs(const cgltf_primitive& prim, const NodeTransform& transform, std::vector<MorphTarget>& out,
                usize first_vertex, bool smooth) {
        const cgltf_accessor* positions = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
        const cgltf_size vertex_count = positions->count;
        const std::vector<Vec3>* base_n = // (read already: cached)
            smooth ? unpack(cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0), false) : nullptr;
        if (smooth && base_n == nullptr) return false;
        for (cgltf_size k = 0; k < prim.targets_count && k < m_morph_slot.size(); ++k) {
            if (m_morph_slot[k] < 0) continue;
            const cgltf_morph_target& mt = prim.targets[k];
            const cgltf_accessor* dp = nullptr;
            const cgltf_accessor* dn = nullptr;
            for (cgltf_size a = 0; a < mt.attributes_count; ++a) {
                const cgltf_attribute& attr = mt.attributes[a];
                if (attr.index != 0) continue;
                if (attr.type == cgltf_attribute_type_position) dp = attr.data;
                if (attr.type == cgltf_attribute_type_normal) dn = attr.data;
            }
            const bool normals = dn != nullptr && smooth;
            if (dp == nullptr && !normals) continue;
            // Every vertex added is visited (flat ones: three per triangle).
            m_morph_values_read += m_sources.size();
            if (m_morph_values_read > m_morph_values) {
                return fail("the file's morph targets move more than " + std::to_string(m_morph_values / 1000000) + " million vertices");
            }
            if (dp != nullptr && !unpack_delta(dp, vertex_count, m_delta_p)) return false;
            if (dp == nullptr) m_delta_p.assign(vertex_count, Vec3{});
            if (normals && !unpack_delta(dn, vertex_count, m_delta_n)) return false;
            MorphTarget& morph = out[static_cast<usize>(m_morph_slot[k])];
            // Where a primitive vertex goes at full weight.
            const auto moved = [&](u32 i) { return m_points[i] + transform.linear(m_delta_p[i]); };
            for (usize o = 0; o < m_sources.size(); ++o) {
                const u32 i = m_sources[o];
                const Vec3 dpos = transform.linear(m_delta_p[i]);
                Vec3 dnor{};
                if (normals) {
                    // (Where the import replaced the normal with +Y, no turn.)
                    const Vec3 before = transform.direction((*base_n)[i]);
                    const Vec3 after = transform.direction((*base_n)[i] + m_delta_n[i]);
                    if (finite(before) && length_squared(before) > 0.0f && length_squared(after) > 0.0f) {
                        dnor = after - before;
                    }
                } else if (!smooth) {
                    // Flat: its face's normal at full weight, less its own.
                    const usize c = o - o % 3;
                    const u32 i0 = m_sources[c], i1 = m_sources[c + 1], i2 = m_sources[c + 2];
                    const Vec3 before =
                        up_if_zero(normalize_or_zero(cross(m_points[i1] - m_points[i0], m_points[i2] - m_points[i0])));
                    const Vec3 after = normalize_or_zero(cross(moved(i1) - moved(i0), moved(i2) - moved(i0)));
                    if (length_squared(after) > 0.0f) dnor = after - before;
                }
                if (!finite(dnor)) {
                    warn_once(m_warned_morph_values, "morph target values that are not finite numbers were left out");
                    dnor = {};
                }
                if (!finite(dpos)) {
                    warn_once(m_warned_morph_values, "morph target values that are not finite numbers were left out");
                    continue;
                }
                // Moves under a micrometre, turns under 1e-4: nothing.
                if (length_squared(dpos) <= 1e-12f && length_squared(dnor) <= 1e-8f) continue;
                morph.deltas.push_back({static_cast<u32>(first_vertex + o), dpos, dnor});
            }
        }
        return true;
    }

    static std::vector<u32> to_triangle_list(cgltf_primitive_type type, const std::vector<u32>& in,
                                             bool mirrored) {
        std::vector<u32> out;
        const auto add = [&out, mirrored](u32 a, u32 b, u32 c) {
            if (mirrored) {
                std::swap(b, c);
            }
            out.insert(out.end(), {a, b, c});
        };
        if (type == cgltf_primitive_type_triangles) {
            out.reserve(in.size());
            for (usize i = 0; i + 2 < in.size(); i += 3) {
                add(in[i], in[i + 1], in[i + 2]);
            }
        } else if (type == cgltf_primitive_type_triangle_strip) {
            for (usize i = 0; i + 2 < in.size(); ++i) {
                // Every other triangle of a strip is wound the other way.
                if (i % 2 == 0) {
                    add(in[i], in[i + 1], in[i + 2]);
                } else {
                    add(in[i + 1], in[i], in[i + 2]);
                }
            }
        } else { // fan
            for (usize i = 1; i + 1 < in.size(); ++i) {
                add(in[0], in[i], in[i + 1]);
            }
        }
        return out;
    }

    ImportResult& m_result;
    bool m_warned_unweighted = false;
    bool m_warned_weights = false;
    bool m_warned_type = false;
    bool m_warned_curves = false;
    bool m_warned_lines = false;
    u64 m_curve_points = 0;
    u64 m_line_indices = 0; // read, over the whole file
    bool m_warned_morph = false;
    bool m_warned_positions = false;
    bool m_warned_normals = false;
    u64 m_floats_read = 0; // vertices whose uvs, tangents or colours were unpacked
    bool m_warned_uvs = false;
    bool m_warned_paint = false;
    bool m_warned_uv_set = false;
    bool m_warned_tangents = false;
    u64 m_vertices_read = 0; // over the whole file
    std::unordered_map<const cgltf_accessor*, std::vector<Vec3>> m_unpacked; // this node's
    std::unordered_map<const cgltf_accessor*, std::vector<float>> m_unpacked_floats; // this node's
    std::unordered_map<const cgltf_accessor*, std::vector<Vec4>> m_unpacked4; // this node's
    std::vector<u8> m_given; // per target vertex: the file gave its tangent
    std::vector<u32> m_remap;  // per primitive: 0 used, else output index + 1
    std::vector<u32> m_sources; // per primitive: each added vertex's primitive vertex
    std::vector<i32> m_morph_slot; // per mesh: each of its targets' morph (-1: dropped)
    std::vector<Vec3> m_delta_p, m_delta_n; // one morph target's, per primitive vertex
    u64 m_morph_values_read = 0;
    bool m_local = false;
    u64 m_morph_values = k_max_gltf_morph_values; // read at most
    bool m_warned_morph_count = false;
    bool m_warned_morph_names = false;
    bool m_warned_morph_copies = false;
    const std::vector<MorphTarget>* m_morph_owner = nullptr; // what m_morph_slots indexes
    std::unordered_map<std::string, i32> m_morph_slots;
    std::vector<u8> m_claimed; // per morph: this mesh has one of that name
    std::unordered_map<std::string, std::vector<cgltf_size>> m_first_of_name; // this mesh's targets kept, by name
    std::vector<float> m_compare_a, m_compare_b; // (same_target's)
    std::unordered_map<const cgltf_mesh*, std::vector<i32>> m_mesh_slots;
    bool m_warned_morph_values = false;
    std::vector<Vec3> m_points; // per primitive: transformed positions
};

// --- Skins ---------------------------------------------------------------

// The skin's skeleton: its joints and any nodes between two of them, parents
// first. `joint_of` maps each such node to its joint; `skin_joints` each of
// the skin's joints (as JOINTS_0 indexes them) to its joint.
bool build_skeleton(const cgltf_skin& skin, anim::Skeleton& out,
                    std::unordered_map<const cgltf_node*, u32>& joint_of, std::vector<u16>& skin_joints,
                    std::string& error) {
    if (skin.joints_count == 0) {
        error = "the skin has no joints";
        return false;
    }
    std::unordered_map<const cgltf_node*, usize> in_skin;
    for (cgltf_size i = 0; i < skin.joints_count; ++i) {
        if (!in_skin.emplace(skin.joints[i], i).second) {
            error = "the skin lists a joint twice";
            return false;
        }
    }
    std::vector<const cgltf_node*> members(skin.joints, skin.joints + skin.joints_count);
    std::unordered_map<const cgltf_node*, bool> member;
    for (const cgltf_node* j : members) member[j] = true;
    bool root_seen = false;
    const cgltf_node* root_parent = nullptr;
    for (cgltf_size i = 0; i < skin.joints_count; ++i) {
        std::vector<const cgltf_node*> path;
        const cgltf_node* p = skin.joints[i]->parent;
        while (p != nullptr && in_skin.count(p) == 0) {
            path.push_back(p);
            p = p->parent;
            if (path.size() > 100000) {
                error = "the node hierarchy has a cycle";
                return false;
            }
        }
        if (p != nullptr) {
            for (const cgltf_node* between : path) {
                if (member.emplace(between, true).second) members.push_back(between);
            }
        } else {
            if (root_seen && skin.joints[i]->parent != root_parent) {
                error = "the skin's root joints hang under different nodes; give them one parent";
                return false;
            }
            root_seen = true;
            root_parent = skin.joints[i]->parent;
        }
    }
    if (members.size() > anim::k_max_joints) {
        error = "the skeleton has more than 1024 joints";
        return false;
    }
    // Parents first: by depth among the members, else as listed.
    const auto member_parent = [&member](const cgltf_node* n) -> const cgltf_node* {
        for (const cgltf_node* p = n->parent; p != nullptr; p = p->parent) {
            if (member.count(p) != 0) return p;
        }
        return nullptr;
    };
    std::vector<usize> depth(members.size(), 0);
    for (usize i = 0; i < members.size(); ++i) {
        for (const cgltf_node* p = member_parent(members[i]); p != nullptr; p = member_parent(p)) ++depth[i];
    }
    std::vector<usize> order(members.size());
    for (usize i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&depth](usize a, usize b) { return depth[a] < depth[b]; });
    for (usize i = 0; i < order.size(); ++i) joint_of[members[order[i]]] = static_cast<u32>(i);

    std::vector<Mat4> inverse_bind(skin.joints_count);
    if (skin.inverse_bind_matrices != nullptr) {
        const cgltf_accessor* a = skin.inverse_bind_matrices;
        if (a->type != cgltf_type_mat4 || a->count != skin.joints_count || !readable(a)) {
            error = "the skin's inverse bind matrices do not match its joints";
            return false;
        }
        if (cgltf_accessor_unpack_floats(a, inverse_bind[0].m, skin.joints_count * 16) != skin.joints_count * 16) {
            error = "could not read the skin's inverse bind matrices";
            return false;
        }
    }
    const usize n = members.size();
    out.names.resize(n);
    out.parents.resize(n);
    out.rest.resize(n);
    out.inverse_bind.resize(n);
    for (usize i = 0; i < n; ++i) {
        const cgltf_node* node = members[order[i]];
        out.names[i] = node->name != nullptr && node->name[0] != '\0' ? node->name : "joint " + std::to_string(i);
        const cgltf_node* parent = member_parent(node);
        out.parents[i] = parent != nullptr ? static_cast<i32>(joint_of[parent]) : -1;
        anim::JointTransform& r = out.rest[i];
        if (node->has_matrix) {
            Mat4 local;
            std::copy_n(node->matrix, 16, local.m);
            r = anim::decompose(local);
        } else {
            if (node->has_translation) r.translation = {node->translation[0], node->translation[1], node->translation[2]};
            if (node->has_rotation) {
                r.rotation = normalize(Quat{node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3]});
            }
            if (node->has_scale) r.scale = {node->scale[0], node->scale[1], node->scale[2]};
        }
        const auto it = in_skin.find(node);
        // Between two joints (nothing bound to it): its own place.
        out.inverse_bind[i] = it != in_skin.end() ? inverse_bind[it->second] : anim::affine_inverse(world_matrix(node));
    }
    out.root = world_matrix(root_parent);
    skin_joints.resize(skin.joints_count);
    for (cgltf_size i = 0; i < skin.joints_count; ++i) skin_joints[i] = static_cast<u16>(joint_of[skin.joints[i]]);
    error = anim::validate(out);
    return error.empty();
}

anim::Interpolation interpolation(cgltf_interpolation_type t) {
    switch (t) {
    case cgltf_interpolation_type_step: return anim::Interpolation::step;
    case cgltf_interpolation_type_cubic_spline: return anim::Interpolation::cubic;
    default: return anim::Interpolation::linear;
    }
}

// Every animation's joint channels and morph weight channels, as clips.
bool read_clips(const cgltf_data& data, const anim::Skeleton& skeleton,
                const std::unordered_map<const cgltf_node*, u32>& joint_of, Importer& importer,
                usize morph_targets, std::vector<anim::Clip>& clips) {
    bool warned_morph = false;
    bool warned_other = false;
    usize keys = 0;
    if (data.animations_count > anim::k_max_clips) {
        return importer.fail("the file has more than 4096 animations");
    }
    std::unordered_set<std::string> names;
    for (cgltf_size a = 0; a < data.animations_count; ++a) {
        const cgltf_animation& animation = data.animations[a];
        anim::Clip clip;
        std::string name = animation.name != nullptr && animation.name[0] != '\0' ? animation.name
                                                                                  : "clip " + std::to_string(a + 1);
        // At most k_max_clip_name_bytes (the editor saves clips by name), cut
        // on a UTF-8 character's start; a repeat's " (k)" fits within it too.
        const auto cut = [](std::string text, usize bytes) {
            if (text.size() <= bytes) return text;
            while (bytes > 0 && (static_cast<u8>(text[bytes]) & 0xC0) == 0x80) --bytes;
            text.resize(bytes);
            return text;
        };
        name = cut(std::move(name), anim::k_max_clip_name_bytes);
        std::string unique = name;
        for (int k = 2; names.count(unique) != 0; ++k) {
            const std::string suffix = " (" + std::to_string(k) + ")";
            unique = cut(name, anim::k_max_clip_name_bytes - suffix.size()) + suffix;
        }
        names.insert(unique);
        clip.name = unique;
        for (cgltf_size c = 0; c < animation.channels_count; ++c) {
            const cgltf_animation_channel& ch = animation.channels[c];
            if (ch.target_path == cgltf_animation_path_type_weights) {
                // A node's mesh's weights, every target's in one sampler: a
                // channel per target the import kept (by its morph).
                const std::vector<i32>* slots =
                    ch.target_node != nullptr && ch.target_node->mesh != nullptr
                        ? importer.morph_slots(ch.target_node->mesh)
                        : nullptr;
                if (slots == nullptr || slots->empty() || ch.sampler == nullptr) {
                    importer.warn_once(warned_morph, "morph weight animation of meshes with no morph targets imported is skipped");
                    continue;
                }
                const cgltf_animation_sampler& sampler = *ch.sampler;
                const anim::Interpolation how = interpolation(sampler.interpolation);
                const cgltf_accessor* in = sampler.input;
                const cgltf_accessor* values = sampler.output;
                const usize per = how == anim::Interpolation::cubic ? 3 : 1;
                const usize targets = slots->size();
                if (!readable(in) || !readable(values) || in->type != cgltf_type_scalar ||
                    values->type != cgltf_type_scalar || in->count > anim::k_max_keys ||
                    values->count != in->count * per * targets) {
                    return importer.fail("the clip " + clip.name + " has a channel whose values do not match its keys");
                }
                keys += in->count * per * targets;
                if (keys > anim::k_max_keys) {
                    return importer.fail("the file's animations have more than 8 million keys");
                }
                if (in->count == 0) continue;
                std::vector<float> times(in->count);
                if (cgltf_accessor_unpack_floats(in, times.data(), in->count) != in->count) {
                    return importer.fail("could not read the clip " + clip.name);
                }
                std::vector<float> raw(values->count);
                if (cgltf_accessor_unpack_floats(values, raw.data(), raw.size()) != raw.size()) {
                    return importer.fail("could not read the clip " + clip.name);
                }
                // Laid out key by key: (cubic: in tangents, values, out
                // tangents, each) one per target.
                for (usize t = 0; t < targets; ++t) {
                    if ((*slots)[t] < 0) continue;
                    anim::Channel out;
                    out.joint = static_cast<u32>((*slots)[t]);
                    out.path = anim::Path::morph;
                    out.interpolation = how;
                    out.times = times;
                    out.values.resize(in->count * per);
                    for (usize k = 0; k < in->count; ++k) {
                        for (usize part = 0; part < per; ++part) {
                            out.values[k * per + part] = {raw[(k * per + part) * targets + t], 0.0f, 0.0f, 0.0f};
                        }
                    }
                    clip.duration = std::max(clip.duration, out.times.back());
                    clip.channels.push_back(std::move(out));
                }
                continue;
            }
            const auto joint = joint_of.find(ch.target_node);
            if (ch.target_node == nullptr || joint == joint_of.end() || ch.sampler == nullptr ||
                (ch.target_path != cgltf_animation_path_type_translation &&
                 ch.target_path != cgltf_animation_path_type_rotation &&
                 ch.target_path != cgltf_animation_path_type_scale)) {
                importer.warn_once(warned_other, "animation of nodes that are not joints is skipped");
                continue;
            }
            const cgltf_animation_sampler& sampler = *ch.sampler;
            anim::Channel out;
            out.joint = joint->second;
            out.path = ch.target_path == cgltf_animation_path_type_translation ? anim::Path::translation
                       : ch.target_path == cgltf_animation_path_type_rotation  ? anim::Path::rotation
                                                                               : anim::Path::scale;
            out.interpolation = interpolation(sampler.interpolation);
            const cgltf_accessor* in = sampler.input;
            const cgltf_accessor* values = sampler.output;
            const usize per = out.interpolation == anim::Interpolation::cubic ? 3 : 1;
            const cgltf_type want = out.path == anim::Path::rotation ? cgltf_type_vec4 : cgltf_type_vec3;
            if (!readable(in) || !readable(values) || in->type != cgltf_type_scalar || values->type != want ||
                in->count > anim::k_max_keys || values->count != in->count * per) {
                return importer.fail("the clip " + clip.name + " has a channel whose values do not match its keys");
            }
            keys += in->count * per;
            if (keys > anim::k_max_keys) {
                return importer.fail("the file's animations have more than 8 million keys");
            }
            out.times.resize(in->count);
            if (in->count > 0 && cgltf_accessor_unpack_floats(in, out.times.data(), in->count) != in->count) {
                return importer.fail("could not read the clip " + clip.name);
            }
            const usize width = want == cgltf_type_vec4 ? 4 : 3;
            std::vector<float> raw(values->count * width);
            if (!raw.empty() && cgltf_accessor_unpack_floats(values, raw.data(), raw.size()) != raw.size()) {
                return importer.fail("could not read the clip " + clip.name);
            }
            out.values.resize(values->count);
            for (usize v = 0; v < values->count; ++v) {
                out.values[v] = {raw[v * width], raw[v * width + 1], raw[v * width + 2], width == 4 ? raw[v * width + 3] : 0.0f};
            }
            if (out.times.empty()) continue;
            clip.duration = std::max(clip.duration, out.times.back());
            clip.channels.push_back(std::move(out));
        }
        const std::string error = anim::validate(clip, skeleton, morph_targets);
        if (!error.empty()) return importer.fail(error);
        clips.push_back(std::move(clip));
    }
    return true;
}

// A skinned file: its meshes in bind space with their weights, the
// skeleton, the clips, and `mesh` as the skin has it at rest.
bool import_skinned(const cgltf_data& data, const cgltf_skin& skin, const std::vector<const cgltf_node*>& shown,
                    Importer& importer, ImportResult& result) {
    SkinnedImport& out = result.skinned.emplace();
    std::unordered_map<const cgltf_node*, u32> joint_of;
    std::vector<u16> skin_joints;
    std::string error;
    if (!build_skeleton(skin, out.skeleton, joint_of, skin_joints, error)) return importer.fail(error);
    const anim::Skeleton& skeleton = out.skeleton;
    // The rest pose's skin matrices.
    std::vector<Mat4> model(skeleton.size());
    std::vector<Mat4> rest(skeleton.size());
    anim::model_matrices(skeleton, skeleton.rest, model);
    anim::skin_matrices(skeleton, model, rest);
    std::unordered_set<const cgltf_mesh*> skinned_meshes; // each once: bind space ignores the node
    for (const cgltf_node* node : shown) {
        if (node->mesh == nullptr) continue;
        Target target;
        target.mesh = &out.mesh.mesh;
        target.weights = &out.mesh.weights;
        target.colors = &out.mesh.colors;
        target.morphs = &out.mesh.morphs;
        if (node->skin == &skin) {
            if (!skinned_meshes.insert(node->mesh).second) continue;
            // In bind space as written: a skinned mesh's node does not place it.
            target.skin_joints = &skin_joints;
            // (Its hair curves are skinned to where they stand at rest.)
            target.curve_skin = &rest;
            float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (!importer.mesh(node, matrix_transform(identity), target)) return false;
            continue;
        }
        // Not skinned: carried by the joint above it (else the first root),
        // where it is now.
        i32 joint = -1;
        for (const cgltf_node* p = node; p != nullptr && joint < 0; p = p->parent) {
            if (const auto it = joint_of.find(p); it != joint_of.end()) joint = static_cast<i32>(it->second);
        }
        if (joint < 0) joint = 0; // (joint 0 is a root: parents come first)
        target.rigid = joint;
        const Mat4 world = world_matrix(node);
        const Mat4 bind = anim::affine_inverse(rest[static_cast<usize>(joint)]) * world;
        // (Its hair curves stay where they stand at rest: the hair's side picks their joint.)
        const NodeTransform at_rest = matrix_transform(world.m);
        target.curves = &at_rest;
        if (!importer.mesh(node, matrix_transform(bind.m), target)) return false;
    }
    if (!read_clips(data, skeleton, joint_of, importer, out.mesh.morphs.size(), out.clips)) return false;
    // Tangents the file did not give, in bind space (split vertices keep
    // their weights and morph deltas).
    {
        const usize before = out.mesh.mesh.vertices.size();
        std::vector<u32> split_from;
        generate_tangents(out.mesh.mesh, &out.mesh.weights, importer.tangents_given(), &split_from);
        if (std::all_of(out.mesh.colors.begin(), out.mesh.colors.end(), [](u32 c) { return (c & 0xFFFFFFu) == 0xFFFFFFu; })) {
            out.mesh.colors = {}; // (white: as none)
        } else {
            for (const u32 from : split_from) out.mesh.colors.push_back(u32{out.mesh.colors[from]});
        }
        for (MorphTarget& morph : out.mesh.morphs) {
            const usize moved = morph.deltas.size();
            for (usize c = 0; c < split_from.size(); ++c) {
                const auto it = std::lower_bound(
                    morph.deltas.begin(), morph.deltas.begin() + static_cast<std::ptrdiff_t>(moved), split_from[c],
                    [](const MorphDelta& d, u32 v) { return d.vertex < v; });
                if (it == morph.deltas.begin() + static_cast<std::ptrdiff_t>(moved) || it->vertex != split_from[c]) {
                    continue;
                }
                MorphDelta copy = *it; // (push_back may move the array)
                copy.vertex = static_cast<u32>(before + c);
                morph.deltas.push_back(copy);
            }
        }
        // Targets that move nothing are kept (a name animation may drive).
    }
    // At rest, for whatever draws it unanimated; and each joint's reach.
    const TriangleMesh& bound = out.mesh.mesh;
    result.mesh.indices = bound.indices;
    result.mesh.vertices.resize(bound.vertices.size());
    out.joint_radius.assign(skeleton.size(), 0.0f);
    std::vector<Vec3> origin(skeleton.size());
    for (usize j = 0; j < skeleton.size(); ++j) {
        const Mat4 at = anim::affine_inverse(skeleton.inverse_bind[j]);
        origin[j] = {at.at(0, 3), at.at(1, 3), at.at(2, 3)};
    }
    for (usize v = 0; v < bound.vertices.size(); ++v) {
        const SkinWeights& w = out.mesh.weights[v];
        Vertex& to = result.mesh.vertices[v];
        to.position = anim::skin_point(rest, w.joints, w.weights, bound.vertices[v].position);
        to.normal = anim::skin_direction(rest, w.joints, w.weights, bound.vertices[v].normal);
        if (length_squared(to.normal) == 0.0f) to.normal = {0, 1, 0};
        to.uv = bound.vertices[v].uv;
        to.tangent = anim::skin_direction(rest, w.joints, w.weights, bound.vertices[v].tangent);
        to.bitangent_sign = bound.vertices[v].bitangent_sign;
        {
            // A mirroring joint turns the bitangent the other way.
            const Mat4& m = rest[w.joints[0]];
            const auto a = [&m](int r, int c) { return m.at(r, c); };
            const float det = a(0, 0) * (a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1)) -
                              a(0, 1) * (a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0)) +
                              a(0, 2) * (a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0));
            if (det < 0.0f) to.bitangent_sign = -to.bitangent_sign;
        }
        if (!finite(to.position)) return importer.fail("the skin's rest pose places a vertex at infinity");
        for (usize k = 0; k < 4; ++k) {
            if (w.weights[k] == 0) continue;
            float& r = out.joint_radius[w.joints[k]];
            r = std::max(r, length(bound.vertices[v].position - origin[w.joints[k]]));
        }
    }
    // Each vertex's main joint, for the bones' hit capsules.
    {
        std::vector<Vec3> bind(bound.vertices.size());
        std::vector<u16> dominant(bound.vertices.size(), 0xFFFF);
        for (usize v = 0; v < bound.vertices.size(); ++v) {
            bind[v] = bound.vertices[v].position;
            const SkinWeights& w = out.mesh.weights[v];
            u8 best = 0;
            for (usize k = 0; k < 4; ++k) {
                if (w.weights[k] > best) {
                    best = w.weights[k];
                    dominant[v] = w.joints[k];
                }
            }
        }
        out.capsules = anim::fit_capsules(skeleton, bind, dominant, 2);
        if (out.mesh.weights.size() == out.mesh.mesh.vertices.size()) {
            out.soft_parts = add_soft_parts(skeleton, dominant, out.mesh);
            add_swell_morphs(skeleton, out.mesh); // (after: the soft parts' place in the morphs is kept)
        }
        const anim::ReachJoints joints = anim::find_reach_joints(skeleton);
        for (usize side = 0; side < 2; ++side) {
            const u32 foot = joints.foot[side];
            if (foot == anim::k_no_reach_joint) continue;
            anim::BoneHull hull = anim::fit_hull(skeleton, bind, dominant, foot, joints.calf[side]);
            if (!hull.points.empty()) out.hulls.push_back(std::move(hull));
            anim::FootSole sole = anim::fit_sole(skeleton, bind, dominant, foot, joints.calf[side]);
            if (!sole.points.empty()) out.soles.push_back(std::move(sole));
        }
        // Every other bone with a capsule: the hull round the vertices it moves a quarter or more of (so
        // a bone's hull and its neighbour's overlap at the seam, no groove between them), the skin's own
        // shape, as a capsule fits a shin or a chest only loosely (thinner than most of it, poking out
        // elsewhere): what a giant's legs and body are to climb. (Not under a foot with a hull.)
        const usize feet_hulls = out.hulls.size();
        const auto under_hulled_foot = [&](u32 j) {
            for (usize h = 0; h < feet_hulls; ++h) {
                for (u32 k = j, guard = 0; k < skeleton.parents.size() && guard <= skeleton.parents.size(); ++guard) {
                    if (k == out.hulls[h].joint) return true;
                    if (skeleton.parents[k] < 0) break;
                    k = static_cast<u32>(skeleton.parents[k]);
                }
            }
            return false;
        };
        std::vector<std::vector<Vec3>> moved(skeleton.size());
        for (usize v = 0; v < bound.vertices.size(); ++v) {
            const SkinWeights& w = out.mesh.weights[v];
            for (usize k = 0; k < 4; ++k) {
                if (w.weights[k] >= k_bone_hull_share && w.joints[k] < moved.size()) moved[w.joints[k]].push_back(bind[v]);
            }
        }
        // And where each child bone with flesh of its own (a capsule at least a quarter as thick, not a
        // hair strand's or a finger's) turns, when that lies within twice its thickness of its capsule,
        // with the child's skin round that joint on this side of it: a part skinned whole to one bone (a box for a chest,
        // another for an arm) is drawn out to the part that hangs from it, as its capsule was, with no
        // gap between the two to fall into. (On a skinned body that is flesh both hulls nearly hold.)
        std::vector<const anim::BoneCapsule*> capsule_of(skeleton.size(), nullptr);
        for (const anim::BoneCapsule& c : out.capsules) {
            if (c.joint < capsule_of.size()) capsule_of[c.joint] = &c;
        }
        const auto in_joint = [&](u32 j, const Vec3& p) {
            const Mat4& m = skeleton.inverse_bind[j];
            return Vec3{m.at(0, 0) * p.x + m.at(0, 1) * p.y + m.at(0, 2) * p.z + m.at(0, 3),
                        m.at(1, 0) * p.x + m.at(1, 1) * p.y + m.at(1, 2) * p.z + m.at(1, 3),
                        m.at(2, 0) * p.x + m.at(2, 1) * p.y + m.at(2, 2) * p.z + m.at(2, 3)};
        };
        // How much of a joint's skin another moves too (a tenth or more of it, k_shared_weight): a
        // twist joint shares most of its own with the bone it turns along, a head with the neck it
        // turns on only a seam, a part skinned whole as a box none. (In one pass over the skin.)
        std::vector<u32> own_skin(skeleton.size(), 0);
        std::unordered_map<u64, u32> both_skin;
        for (const SkinWeights& w : out.mesh.weights) {
            for (usize k = 0; k < 4; ++k) {
                if (w.weights[k] < k_bone_hull_share || w.joints[k] >= skeleton.size()) continue;
                ++own_skin[w.joints[k]];
                for (usize m = 0; m < 4; ++m) {
                    if (m != k && w.weights[m] >= k_shared_weight && w.joints[m] != w.joints[k]) {
                        ++both_skin[static_cast<u64>(w.joints[k]) << 32 | w.joints[m]];
                    }
                }
            }
        }
        const auto shared = [&](u32 joint, u32 with) {
            const auto it = both_skin.find(static_cast<u64>(joint) << 32 | with);
            return own_skin[joint] > 0 && it != both_skin.end() ? static_cast<float>(it->second) / static_cast<float>(own_skin[joint]) : 0.0f;
        };
        // A twist or share joint (one with a capsule but none under it, no thicker than the bone it sits
        // on nor under a quarter of it, sharing two fifths or more of its skin with it, its turn within
        // one and a half of that bone's thickness of its capsule: a shin's lower twist, a knee's share
        // joint; not a head on its neck) is held by the hull of that bone (its parent's; a sibling's only
        // when the parent has no capsule, moving no skin, as a CC calf), not one of its own: a shin is one
        // shape, with no seam between two rigid pieces of it for a climber's head to wedge in, nor a knee
        // cap's edge standing out over it when she is posed.
        constexpr u32 k_none = ~u32{0};
        std::vector<u32> into(skeleton.size(), k_none);
        {
            std::vector<bool> has_below(skeleton.size(), false);
            for (usize j = skeleton.size(); j-- > 0;) {
                const i32 p = skeleton.parents[j];
                if (p >= 0 && static_cast<usize>(p) < j && (has_below[j] || capsule_of[j] != nullptr)) has_below[static_cast<usize>(p)] = true;
            }
            float thickest = 0.0f;
            for (const anim::BoneCapsule& c : out.capsules) thickest = std::max(thickest, c.radius);
            for (const anim::BoneCapsule& l : out.capsules) {
                // (Not a finger's tip, an eye or a tooth: small beside the body, they turn on their own.)
                if (l.joint >= skeleton.size() || has_below[l.joint] || under_hulled_foot(l.joint) || l.radius < 0.08f * thickest) continue;
                const i32 parent = skeleton.parents[l.joint];
                if (parent < 0) continue;
                float best = 1.5f;
                const bool parent_bone = capsule_of[static_cast<usize>(parent)] != nullptr;
                for (const anim::BoneCapsule& c : out.capsules) {
                    if (c.joint == l.joint || c.joint >= skeleton.size() || !has_below[c.joint] || under_hulled_foot(c.joint) ||
                        !(static_cast<i32>(c.joint) == parent || (!parent_bone && skeleton.parents[c.joint] == parent)) ||
                        l.radius > c.radius || l.radius < 0.25f * c.radius) {
                        continue;
                    }
                    const Vec3 at = in_joint(c.joint, origin[l.joint]);
                    const Vec3 ab = c.b - c.a;
                    const float t = dot(ab, ab) > 0.0f ? std::clamp(dot(at - c.a, ab) / dot(ab, ab), 0.0f, 1.0f) : 0.0f;
                    const float off = length(at - (c.a + ab * t)) / c.radius;
                    if (off > best || shared(l.joint, c.joint) < 0.4f) continue;
                    best = off;
                    into[l.joint] = c.joint;
                }
                if (into[l.joint] != k_none) {
                    std::vector<Vec3>& to = moved[into[l.joint]];
                    to.insert(to.end(), moved[l.joint].begin(), moved[l.joint].end());
                }
            }
        }
        for (const anim::BoneCapsule& c : out.capsules) {
            if (c.joint >= moved.size() || under_hulled_foot(c.joint) || into[c.joint] != k_none) continue;
            for (u32 child = c.joint + 1; child < skeleton.size(); ++child) {
                const anim::BoneCapsule* k = capsule_of[child];
                // (Only a part skinned whole, with no blend into this one: a skinned body's two hulls already
                // overlap where their skin blends, and taking the child's here would stand rigid in this
                // bone's frame as the child turns, a thigh's top at her hip as she lifts her leg.)
                if (skeleton.parents[child] != static_cast<i32>(c.joint) || k == nullptr || k->radius < 0.25f * c.radius || into[child] != k_none ||
                    shared(child, c.joint) > 0.05f) {
                    continue;
                }
                const Vec3 at = in_joint(c.joint, origin[child]);
                const Vec3 ab = c.b - c.a;
                const float t = dot(ab, ab) > 0.0f ? std::clamp(dot(at - c.a, ab) / dot(ab, ab), 0.0f, 1.0f) : 0.0f;
                if (length(at - (c.a + ab * t)) > 2.0f * c.radius) continue;
                // (Its own skin round that joint, as far as its capsule is thick there, so the two hulls meet whole.)
                moved[c.joint].push_back(origin[child]);
                const usize own = moved[child].size(); // (the child's, not what it takes from its own children: they come later)
                const float reach = 1.25f * std::min(k->radius, c.radius);
                const Vec3 back = -normalize_or_zero(at); // (toward this joint, in its space)
                for (usize i = 0; i < own; ++i) {
                    const Vec3 p = in_joint(c.joint, moved[child][i]) - at;
                    if (length(p) <= reach && dot(p, back) >= -0.05f * reach) moved[c.joint].push_back(moved[child][i]);
                }
            }
            anim::BoneHull hull = anim::fit_bone_hull(skeleton, c.joint, moved[c.joint]);
            for (u32 j = 0; j < into.size(); ++j) {
                if (into[j] == c.joint) hull.holds.push_back(j);
            }
            if (!hull.points.empty()) out.hulls.push_back(std::move(hull));
        }
    }
    // Triangles whose joints mirror them at rest are turned back to face out.
    for (usize t = 0; t + 2 < result.mesh.indices.size(); t += 3) {
        const SkinWeights& w = out.mesh.weights[result.mesh.indices[t]];
        const Mat4& m = rest[w.joints[0]];
        const auto a = [&m](int r, int c) { return m.at(r, c); };
        const float det = a(0, 0) * (a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1)) -
                          a(0, 1) * (a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0)) +
                          a(0, 2) * (a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0));
        if (det < 0.0f) std::swap(result.mesh.indices[t + 1], result.mesh.indices[t + 2]);
    }
    return true;
}

// The exact byte count of base64 text (with or without padding); false if
// it cannot be whole base64.
bool base64_size(std::string_view text, cgltf_size& size) {
    while (text.ends_with('=')) text.remove_suffix(1);
    if (text.size() % 4 == 1) return false;
    size = text.size() / 4 * 3 + (text.size() % 4 == 0 ? 0 : text.size() % 4 - 1);
    return true;
}

// The image a texture view shows: inside the file (a buffer view or a data
// URI: its index) or a file beside it (its URI, decoded, relative to the
// glTF's folder; never outside it, never a scheme or a backslash). Empty
// (with a warning) if it cannot be had. A map on another uv set than its material's colour
// map is left out (uv_use); KTX2 images are not read.
// The image itself first.
ImportedImage read_image(const cgltf_data& data, const cgltf_image* image, std::vector<std::string>& warnings) {
    ImportedImage out;
    const auto warn = [&warnings](const std::string& text) {
        if (std::find(warnings.begin(), warnings.end(), text) == warnings.end()) warnings.push_back(text);
    };
    const std::string_view uri = image->uri != nullptr ? image->uri : "";
    if (image->buffer_view != nullptr || uri.starts_with("data:")) {
        out.embedded = static_cast<i32>(image - data.images);
        return out;
    }
    std::string decoded(uri);
    decoded.resize(cgltf_decode_uri(decoded.data()));
    // A relative path inside the folder, spelled with forward slashes.
    const bool bad_text = decoded.empty() || decoded.find_first_of(std::string_view("\\:\0", 3)) != std::string::npos ||
                          decoded.front() == '/';
    const std::filesystem::path relative =
        std::filesystem::path(std::u8string(decoded.begin(), decoded.end())).lexically_normal();
    if (bad_text || relative.empty() || relative == "." || *relative.begin() == ".." || relative.is_absolute() ||
        relative.has_root_name() || std::string_view(decoded).ends_with("/")) {
        warn("an image outside the file's folder, or not a file path, was left out");
        return out;
    }
    const std::u8string u8 = relative.generic_u8string();
    out.path.assign(u8.begin(), u8.end());
    return out;
}

// `own`: the set and tiling its material's maps go by (uv_use), which the mesh's uvs hold.
ImportedImage read_image(const cgltf_data& data, const cgltf_texture_view& view, const UvUse& own,
                         std::vector<std::string>& warnings) {
    const auto warn = [&warnings](const std::string& text) {
        if (std::find(warnings.begin(), warnings.end(), text) == warnings.end()) warnings.push_back(text);
    };
    if (view.texture == nullptr) return {};
    if (const UvUse use = uv_use(view); use.set != own.set) {
        warn("a map on another set of texture coordinates than its material's colour map was left out "
             "(a mesh keeps one set): bake it onto the colour map's set");
        return {};
    } else if (use != own) {
        warn("a map tiled differently from its material's colour map (KHR_texture_transform) is drawn with the "
             "colour map's tiling");
    }
    // Its PNG or JPEG where it has one, else its WebP (EXT_texture_webp).
    const cgltf_image* image = view.texture->image;
    if (image == nullptr && view.texture->has_webp) image = view.texture->webp_image;
    if (image == nullptr) {
        warn("a texture without a PNG, JPEG or WebP image (KTX2) was left out");
        return {};
    }
    return read_image(data, image, warnings);
}

// What follows `"key":` among the top keys of a material's extras (a JSON object; keys inside its
// strings and nested values are passed over), "" when not there.
std::string_view extras_value(std::string_view extras, std::string_view key) {
    const auto space = [&](usize i) {
        while (i < extras.size() && (extras[i] == ' ' || extras[i] == '\t' || extras[i] == '\n' || extras[i] == '\r')) ++i;
        return i;
    };
    int depth = 0;
    for (usize i = 0; i < extras.size(); ++i) {
        const char c = extras[i];
        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        } else if (c == '"') {
            usize end = i + 1;
            while (end < extras.size() && extras[end] != '"') end += extras[end] == '\\' ? usize{2} : usize{1};
            if (end >= extras.size()) return {};
            const usize after = space(end + 1);
            if (depth == 1 && after < extras.size() && extras[after] == ':' && extras.substr(i + 1, end - i - 1) == key) {
                return extras.substr(space(after + 1));
            }
            i = end;
        }
    }
    return {};
}

ImportedMaterial read_material(const cgltf_data& data, const cgltf_material& m, std::vector<std::string>& warnings) {
    ImportedMaterial out;
    const UvUse uvs = uv_use(m);
    out.name = m.name != nullptr ? m.name : "";
    const auto unit = [](float v, float otherwise) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : otherwise; };
    if (m.has_pbr_metallic_roughness) {
        const cgltf_pbr_metallic_roughness& pbr = m.pbr_metallic_roughness;
        out.base_color = {unit(pbr.base_color_factor[0], 1), unit(pbr.base_color_factor[1], 1),
                          unit(pbr.base_color_factor[2], 1)};
        out.alpha = unit(pbr.base_color_factor[3], 1);
        out.roughness = unit(pbr.roughness_factor, 1);
        out.metallic = unit(pbr.metallic_factor, 1);
        out.says_metallic = true;
        out.base_color_image = read_image(data, pbr.base_color_texture, uvs, warnings);
        out.roughness_metal_image = read_image(data, pbr.metallic_roughness_texture, uvs, warnings);
        out.names_roughness_metal = pbr.metallic_roughness_texture.texture != nullptr;
    } else if (m.has_pbr_specular_glossiness) {
        // As a non-metal: its diffuse colour and map, roughness from glossiness.
        const cgltf_pbr_specular_glossiness& sg = m.pbr_specular_glossiness;
        out.base_color = {unit(sg.diffuse_factor[0], 1), unit(sg.diffuse_factor[1], 1), unit(sg.diffuse_factor[2], 1)};
        out.alpha = unit(sg.diffuse_factor[3], 1);
        out.metallic = 0.0f;
        out.roughness = 1.0f - unit(sg.glossiness_factor, 0);
        out.base_color_image = read_image(data, sg.diffuse_texture, uvs, warnings);
        warnings.emplace_back("specular-glossiness materials are read as non-metals (diffuse colour and map, "
                              "roughness from glossiness); re-export as metallic-roughness for metals");
    }
    const float strength = m.has_emissive_strength && std::isfinite(m.emissive_strength.emissive_strength)
                               ? std::clamp(m.emissive_strength.emissive_strength, 0.0f, 1000.0f)
                               : 1.0f;
    out.emissive = {unit(m.emissive_factor[0], 0) * strength, unit(m.emissive_factor[1], 0) * strength,
                    unit(m.emissive_factor[2], 0) * strength};
    out.normal_image = read_image(data, m.normal_texture, uvs, warnings);
    out.occlusion_image = read_image(data, m.occlusion_texture, uvs, warnings);
    out.names_emissive = m.emissive_texture.texture != nullptr;
    out.emissive_image = read_image(data, m.emissive_texture, uvs, warnings);
    out.cut_out = m.alpha_mode != cgltf_alpha_mode_opaque;
    out.blended = m.alpha_mode == cgltf_alpha_mode_blend;
    out.alpha_cutoff = m.alpha_mode == cgltf_alpha_mode_mask ? unit(m.alpha_cutoff, 0.5f) : 0.5f;
    out.two_sided = m.double_sided != 0;
    if (m.has_diffuse_transmission) {
        const cgltf_diffuse_transmission& t = m.diffuse_transmission;
        const float amount = 2.0f * unit(t.diffuse_transmission_factor, 0.0f);
        out.through_tinted = true;
        out.through_color = {amount * unit(t.diffuse_transmission_color_factor[0], 1.0f),
                             amount * unit(t.diffuse_transmission_color_factor[1], 1.0f),
                             amount * unit(t.diffuse_transmission_color_factor[2], 1.0f)};
        out.through_image = read_image(data, t.diffuse_transmission_color_texture, uvs, warnings);
        if (t.diffuse_transmission_texture.texture != nullptr) {
            warnings.push_back("\"" + out.name + "\"'s diffuse transmission strength map is not drawn (its factor and "
                               "colour map are): fold it into the colour map for its look");
        }
    }
    if (m.has_transmission) out.transmission = unit(m.transmission.transmission_factor, 0);
    if (m.has_volume && std::isfinite(m.volume.thickness_factor) && m.volume.thickness_factor > 0.0f)
        out.thickness = m.volume.thickness_factor;
    if (m.extras.data != nullptr) {
        const std::string_view extras = m.extras.data;
        out.leaves = extras_value(extras, "giant_leaves").starts_with("true");
        const std::string_view through = extras_value(extras, "giant_through");
        float said = 0.0f;
        const auto got = std::from_chars(through.data(), through.data() + through.size(), said);
        if (got.ec == std::errc{} && std::isfinite(said)) out.through = std::clamp(said, 0.0f, 1.0f);
        // An FBX's maps of one thing each, by image index (fbx.cpp).
        const auto own = [&](std::string_view key, ImportedImage& into) {
            const std::string_view value = extras_value(extras, key);
            cgltf_size index = 0;
            const auto read = std::from_chars(value.data(), value.data() + value.size(), index);
            if (read.ec == std::errc{} && index < data.images_count) into = read_image(data, &data.images[index], warnings);
        };
        own("giant_roughness_image", out.roughness_image);
        own("giant_metallic_image", out.metallic_image);
        own("giant_opacity_image", out.opacity_image);
    }
    return out;
}

// A file of animations with no skinned mesh (a skeleton and its clips): its skeleton is its skin's
// (one no mesh uses; of several, as a body and its clothes each have theirs, the one of the most
// joints), else every node its animations move and every node above them.
bool import_animations_alone(const cgltf_data& data, Importer& importer, ImportResult& result) {
    cgltf_skin made{};
    std::vector<cgltf_node*> nodes;
    // Of several, the one whose joints the animations move most (a body's, not its skirt's), then
    // the one of the most.
    const cgltf_skin* skin = nullptr;
    std::unordered_map<const cgltf_node*, usize> moved;
    for (cgltf_size a = 0; a < data.animations_count && data.skins_count > 1; ++a) {
        for (cgltf_size c = 0; c < data.animations[a].channels_count; ++c) ++moved[data.animations[a].channels[c].target_node];
    }
    usize most = 0;
    for (cgltf_size s = 0; s < data.skins_count; ++s) {
        usize count = 0;
        for (cgltf_size j = 0; j < data.skins[s].joints_count; ++j) {
            if (const auto it = moved.find(data.skins[s].joints[j]); it != moved.end()) count += it->second;
        }
        if (skin == nullptr || count > most || (count == most && data.skins[s].joints_count > skin->joints_count)) {
            skin = &data.skins[s];
            most = count;
        }
    }
    if (skin == nullptr) {
        std::unordered_set<const cgltf_node*> seen;
        for (cgltf_size a = 0; a < data.animations_count; ++a) {
            const cgltf_animation& animation = data.animations[a];
            for (cgltf_size c = 0; c < animation.channels_count; ++c) {
                // (Parents after their children here: build_skeleton orders them.)
                for (cgltf_node* n = animation.channels[c].target_node; n != nullptr && seen.insert(n).second; n = n->parent) {
                    nodes.push_back(n);
                    if (nodes.size() > anim::k_max_joints) return importer.fail("the skeleton has more than 1024 joints");
                }
            }
        }
        if (nodes.empty()) return importer.fail("the file has no skeleton: no skin, and no node is animated");
        made.joints = nodes.data();
        made.joints_count = nodes.size();
        skin = &made;
    }
    SkinnedImport& out = result.skinned.emplace();
    std::unordered_map<const cgltf_node*, u32> joint_of;
    std::vector<u16> skin_joints;
    std::string error;
    if (!build_skeleton(*skin, out.skeleton, joint_of, skin_joints, error)) return importer.fail(error);
    if (!read_clips(data, out.skeleton, joint_of, importer, 0, out.clips)) return false;
    out.joint_radius.assign(out.skeleton.size(), 0.0f);
    return true;
}

// `animations_only`: as import_gltf_animations.
// A file parsed for import, its buffers in and checked (warnings into `result`); null with
// result.error.
std::unique_ptr<cgltf_data, DataDeleter> load_for_import(std::span<const u8> bytes, const std::string& path_utf8,
                                                         bool allow_files, ImportResult& result) {
    FileContext context;
    context.allow_files = allow_files;
    if (allow_files) {
        const std::u8string u8(path_utf8.begin(), path_utf8.end());
        context.folder = std::filesystem::path(u8).parent_path().lexically_normal();
    }
    cgltf_options options{};
    options.file.read = &read_file;
    options.file.release = &release_file;
    options.file.user_data = &context;

    cgltf_data* raw = nullptr;
    cgltf_result r = cgltf_parse(&options, bytes.data(), bytes.size(), &raw);
    std::unique_ptr<cgltf_data, DataDeleter> data(raw);
    if (r != cgltf_result_success) {
        result.error = describe(r);
        return nullptr;
    }
    for (cgltf_size i = 0; i < data->extensions_required_count; ++i) {
        const std::string_view name = data->extensions_required[i];
        if (name.find("compression") != std::string_view::npos) {
            result.error = "compressed glTF (" + std::string(name) +
                           ") is not supported yet; re-export without compression";
            return nullptr;
        }
        if (name != "KHR_mesh_quantization" && name != "KHR_texture_transform" && name != "EXT_texture_webp") {
            result.warnings.push_back("the required extension " + std::string(name) +
                                      " is ignored");
        }
    }
    r = cgltf_load_buffers(&options, data.get(), path_utf8.c_str());
    if (r != cgltf_result_success) {
        result.error = context.refusal != nullptr ? context.refusal
                       : allow_files || r != cgltf_result_file_not_found
                           ? describe(r)
                           : "the file refers to external buffers; import it from a file instead";
        return nullptr;
    }
    if (cgltf_validate(data.get()) != cgltf_result_success) {
        result.error = describe(cgltf_result_invalid_gltf);
        return nullptr;
    }

    return data;
}

// The nodes a file shows, in order; false with result.error.
bool shown_nodes(const cgltf_data& file, std::vector<const cgltf_node*>& shown, ImportResult& result) {
    // The default scene, else the first, else every root node.
    std::vector<const cgltf_node*> stack;
    const cgltf_scene* scene = file.scene != nullptr        ? file.scene
                               : file.scenes_count > 0 ? &file.scenes[0]
                                                        : nullptr;
    if (scene != nullptr) {
        for (cgltf_size i = scene->nodes_count; i > 0; --i) {
            stack.push_back(scene->nodes[i - 1]);
        }
    } else {
        for (cgltf_size i = file.nodes_count; i > 0; --i) {
            if (file.nodes[i - 1].parent == nullptr) {
                stack.push_back(&file.nodes[i - 1]);
            }
        }
    }
    // The nodes shown, in order. cgltf_validate rejects cycles; the visit
    // count bounds a bad file anyway.
    while (!stack.empty()) {
        const cgltf_node* node = stack.back();
        stack.pop_back();
        if (shown.size() > file.nodes_count) {
            result.error = "the node hierarchy has a cycle";
            return false;
        }
        shown.push_back(node);
        for (cgltf_size i = node->children_count; i > 0; --i) {
            stack.push_back(node->children[i - 1]);
        }
    }
    return true;
}

// Only the object named `only_node` of `shown`, in its own frame (import_gltf_node: a pre-cut
// piece); false with result.error.
bool pick_node(std::vector<const cgltf_node*>& shown, std::string_view only_node, ImportResult& result) {
    const cgltf_node* found = nullptr;
    for (const cgltf_node* node : shown) {
        if (node->name == nullptr || only_node != node->name) continue;
        if (found != nullptr) {
            result.error = "two objects are named \"" + std::string(only_node) + "\"";
            return false;
        }
        found = node;
    }
    if (found == nullptr || found->mesh == nullptr) {
        result.error = "no mesh object named \"" + std::string(only_node) + "\"";
        return false;
    }
    if (found->skin != nullptr) {
        result.error = "\"" + std::string(only_node) + "\" is skinned (a piece cannot be)";
        return false;
    }
    shown.assign(1, found);
    return true;
}

// The mesh, skin and materials of `shown` (`local`: one node in its own frame).
ImportResult finish_import(const cgltf_data& file, const std::vector<const cgltf_node*>& shown, ImportResult result,
                           u64 morph_values, bool animations_only, bool local) {
    const cgltf_skin* skin = nullptr;
    for (const cgltf_node* node : shown) {
        if (node->mesh == nullptr || node->skin == nullptr) continue;
        if (skin != nullptr && node->skin != skin) {
            if (animations_only) { // (only their skeleton is wanted)
                skin = nullptr;
                break;
            }
            result.error = "the file has more than one skin; export one character per file";
            return result;
        }
        skin = node->skin;
    }
    Importer importer(result, morph_values);
    importer.set_local(local);
    if (animations_only && skin == nullptr) {
        if (!import_animations_alone(file, importer, result)) result.skinned.reset();
        return result;
    }
    if (skin != nullptr) {
        if (!import_skinned(file, *skin, shown, importer, result)) {
            result.mesh = {};
            result.skinned.reset();
            return result;
        }
    } else {
        for (const cgltf_node* node : shown) {
            if (!importer.node(node)) {
                result.mesh = {};
                return result;
            }
        }
        generate_tangents(result.mesh, nullptr, importer.tangents_given());
    }
    if (result.mesh.indices.empty()) {
        result.error = "the file has no triangles";
        result.skinned.reset();
        return result;
    }
    // The materials the shown meshes use, most triangles first.
    std::vector<std::pair<const cgltf_material*, u64>> used(importer.material_triangles().begin(),
                                                            importer.material_triangles().end());
    std::sort(used.begin(), used.end(), [&](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first; // (pointers: file order)
    });
    std::unordered_map<const cgltf_material*, u16> index_of;
    for (const auto& [material, triangles] : used) {
        if (material == nullptr) {
            result.default_material_triangles = triangles;
            continue;
        }
        // (Past the 65535th, which no file has, triangles count as the default's.)
        if (result.materials.size() < k_default_material) index_of[material] = static_cast<u16>(result.materials.size());
        result.materials.push_back(read_material(file, *material, result.warnings));
        result.materials.back().triangles = triangles;
    }
    // Each triangle's material (the triangles were appended primitive by primitive, never reordered).
    const std::vector<const cgltf_material*>& of_triangle = importer.triangle_material();
    if (of_triangle.size() == result.mesh.indices.size() / 3) {
        result.triangle_materials.reserve(of_triangle.size());
        for (const cgltf_material* material : of_triangle) {
            const auto it = index_of.find(material);
            result.triangle_materials.push_back(it != index_of.end() ? it->second : k_default_material);
        }
    }
    // Repeated warnings (one per material) once.
    std::vector<std::string> unique;
    for (std::string& w : result.warnings) {
        if (std::find(unique.begin(), unique.end(), w) == unique.end()) unique.push_back(std::move(w));
    }
    result.warnings = std::move(unique);
    return result;
}

ImportResult import(std::span<const u8> bytes, const std::string& path_utf8, bool allow_files,
                    u64 morph_values = k_max_gltf_morph_values, bool animations_only = false,
                    std::string_view only_node = {}) {
    ImportResult result;
    const auto data = load_for_import(bytes, path_utf8, allow_files, result);
    if (data == nullptr) return result;
    std::vector<const cgltf_node*> shown;
    if (!shown_nodes(*data, shown, result)) return result;
    if (!only_node.empty() && !pick_node(shown, only_node, result)) return result;
    return finish_import(*data, shown, std::move(result), morph_values, animations_only, !only_node.empty());
}

} // namespace

namespace {

// The whole file, and its path made absolute (so buffer URIs can be checked
// against its folder); false with why.
bool read_gltf_bytes(const std::filesystem::path& path, std::vector<u8>& bytes, std::string& full_utf8,
                     std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "could not open the file";
        return false;
    }
    const std::streamoff length = file.tellg();
    if (length < 0 || static_cast<u64>(length) > k_max_import_file_bytes) {
        error = describe(cgltf_result_io_error);
        return false;
    }
    bytes.resize(static_cast<usize>(length));
    file.seekg(0);
    if (length > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), length)) {
        error = describe(cgltf_result_io_error);
        return false;
    }
    std::error_code ec;
    std::filesystem::path full = std::filesystem::absolute(path, ec);
    if (ec) {
        full = path;
    }
    const std::u8string utf8 = full.u8string();
    full_utf8.assign(utf8.begin(), utf8.end());
    return true;
}

} // namespace

ImportResult import_gltf_bytes(std::span<const u8> bytes, const std::string& path_utf8, bool allow_files, u64 morph_values,
                               bool animations_only) {
    return import(bytes, path_utf8, allow_files, morph_values, animations_only);
}

namespace {

// `animations_only`: as import_gltf_animations.
ImportResult import_gltf_path(const std::filesystem::path& path, bool animations_only) {
    std::vector<u8> bytes;
    std::string full;
    ImportResult result;
    if (!read_gltf_bytes(path, bytes, full, result.error)) return result;
    return import(bytes, full, true, k_max_gltf_morph_values, animations_only);
}

} // namespace

ImportResult import_gltf_file(const std::filesystem::path& path) { return import_gltf_path(path, false); }

ImportResult import_gltf_animations(const std::filesystem::path& path) { return import_gltf_path(path, true); }

bool read_gltf_image(const std::filesystem::path& path, u32 index, std::vector<u8>& out, std::string& error) {
    if (is_fbx_path(path)) return read_fbx_image(path, index, out, error);
    out.clear();
    std::vector<u8> bytes;
    std::string full;
    if (!read_gltf_bytes(path, bytes, full, error)) return false;
    FileContext context;
    context.allow_files = true;
    const std::u8string full_u8(full.begin(), full.end());
    context.folder = std::filesystem::path(full_u8).parent_path().lexically_normal();
    cgltf_options options{};
    options.file.read = &read_file;
    options.file.release = &release_file;
    options.file.user_data = &context;
    cgltf_data* raw = nullptr;
    cgltf_result r = cgltf_parse(&options, bytes.data(), bytes.size(), &raw);
    std::unique_ptr<cgltf_data, DataDeleter> data(raw);
    if (r != cgltf_result_success) {
        error = describe(r);
        return false;
    }
    if (index >= data->images_count) {
        error = "the file has no image " + std::to_string(index);
        return false;
    }
    const cgltf_image& image = data->images[index];
    const std::string_view uri = image.uri != nullptr ? image.uri : "";
    if (image.buffer_view != nullptr) {
        r = cgltf_load_buffers(&options, data.get(), full.c_str());
        if (r != cgltf_result_success || cgltf_validate(data.get()) != cgltf_result_success) {
            error = context.refusal != nullptr ? context.refusal : describe(r == cgltf_result_success ? cgltf_result_invalid_gltf : r);
            return false;
        }
        const u8* view = cgltf_buffer_view_data(image.buffer_view);
        if (view == nullptr) {
            error = "image " + std::to_string(index) + "'s buffer has no data";
            return false;
        }
        out.assign(view, view + image.buffer_view->size);
        return true;
    }
    if (uri.starts_with("data:")) {
        const usize comma = uri.find(',');
        if (comma == std::string_view::npos || !uri.substr(0, comma).ends_with(";base64")) {
            error = "image " + std::to_string(index) + " is a data URI that is not base64";
            return false;
        }
        const std::string_view text = uri.substr(comma + 1);
        cgltf_size size = 0;
        void* decoded = nullptr;
        if (!base64_size(text, size) ||
            (size > 0 && cgltf_load_buffer_base64(&options, size, text.data(), &decoded) != cgltf_result_success)) {
            error = "image " + std::to_string(index) + "'s data URI is not valid base64";
            return false;
        }
        if (decoded != nullptr) {
            out.assign(static_cast<const u8*>(decoded), static_cast<const u8*>(decoded) + size);
            std::free(decoded);
        }
        return true;
    }
    error = "image " + std::to_string(index) + " is a file beside the glTF, not inside it";
    return false;
}

ImportResult import_gltf_memory(std::span<const u8> data) { return import(data, std::string(), false); }

std::vector<std::filesystem::path> gltf_buffer_files(const std::filesystem::path& path) {
    std::vector<std::filesystem::path> files;
    if (is_fbx_path(path)) return files; // (an FBX's images kept inside it: in the FBX itself)
    std::vector<u8> bytes;
    std::string full;
    std::string error;
    if (!read_gltf_bytes(path, bytes, full, error)) return files;
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    const cgltf_result r = cgltf_parse(&options, bytes.data(), bytes.size(), &raw);
    std::unique_ptr<cgltf_data, DataDeleter> data(raw);
    if (r != cgltf_result_success) return files;
    const std::u8string full_u8(full.begin(), full.end());
    const std::filesystem::path folder = std::filesystem::path(full_u8).parent_path().lexically_normal(); // (as import's)
    for (cgltf_size i = 0; i < data->buffers_count; ++i) {
        const char* uri = data->buffers[i].uri;
        if (uri == nullptr || std::string_view(uri).starts_with("data:")) continue;
        std::string decoded(uri);
        cgltf_decode_uri(decoded.data());
        decoded.resize(std::strlen(decoded.c_str()));
        // (As read_file: a buffer may not be outside the file's folder, so none there is ever looked at.)
        const std::filesystem::path file = folder / std::filesystem::path(std::u8string(decoded.begin(), decoded.end()));
        const std::filesystem::path relative = file.lexically_normal().lexically_relative(folder);
        if (relative.empty() || *relative.begin() == "..") continue;
        files.push_back(file);
    }
    return files;
}


// Pre-cut breakable files (breakable.h).

namespace {

// A file parsed and its buffers in (as import's: buffers beside it only). Null with why.
std::unique_ptr<cgltf_data, DataDeleter> parse_loaded(std::span<const u8> bytes, const std::string& path_utf8, bool allow_files,
                                                      bool buffers, std::string& error) {
    FileContext context;
    context.allow_files = allow_files;
    if (allow_files) {
        const std::u8string u8(path_utf8.begin(), path_utf8.end());
        context.folder = std::filesystem::path(u8).parent_path().lexically_normal();
    }
    cgltf_options options{};
    options.file.read = &read_file;
    options.file.release = &release_file;
    options.file.user_data = &context;
    cgltf_data* raw = nullptr;
    cgltf_result r = cgltf_parse(&options, bytes.data(), bytes.size(), &raw);
    std::unique_ptr<cgltf_data, DataDeleter> data(raw);
    if (r != cgltf_result_success) {
        error = describe(r);
        return nullptr;
    }
    if (!buffers) return data;
    r = cgltf_load_buffers(&options, data.get(), path_utf8.c_str());
    if (r != cgltf_result_success) {
        error = context.refusal != nullptr ? context.refusal : describe(r);
        return nullptr;
    }
    if (cgltf_validate(data.get()) != cgltf_result_success) {
        error = describe(cgltf_result_invalid_gltf);
        return nullptr;
    }
    return data;
}

std::string_view node_extras(const cgltf_node* node) {
    return node != nullptr && node->extras.data != nullptr ? std::string_view(node->extras.data) : std::string_view();
}

// An extras value read as a number (true: 1, false: 0); none: not there or not a number.
std::optional<double> extras_number(std::string_view extras, std::string_view key) {
    const std::string_view v = extras_value(extras, key);
    if (v.starts_with("true")) return 1.0;
    if (v.starts_with("false")) return 0.0;
    double out = 0.0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
    if (ec != std::errc() || end == v.data() || !std::isfinite(out)) return std::nullopt;
    return out;
}

std::string extras_text(std::string_view extras, std::string_view key) {
    const std::string_view v = extras_value(extras, key);
    if (!v.starts_with('"')) return {};
    const usize end = v.find('"', 1);
    return end == std::string_view::npos ? std::string() : std::string(v.substr(1, end - 1));
}

bool breakable_root(const cgltf_node* node) {
    const auto v = extras_number(node_extras(node), "giant_breakable");
    return v && *v != 0.0;
}

// The default scene's nodes (else every root), depth first, each once (a bad file bounded).
std::vector<const cgltf_node*> scene_nodes(const cgltf_data& data) {
    std::vector<const cgltf_node*> stack;
    const cgltf_scene* scene = data.scene != nullptr ? data.scene : data.scenes_count > 0 ? &data.scenes[0] : nullptr;
    if (scene != nullptr) {
        for (cgltf_size i = scene->nodes_count; i > 0; --i) stack.push_back(scene->nodes[i - 1]);
    } else {
        for (cgltf_size i = data.nodes_count; i > 0; --i) {
            if (data.nodes[i - 1].parent == nullptr) stack.push_back(&data.nodes[i - 1]);
        }
    }
    std::vector<const cgltf_node*> out;
    while (!stack.empty() && out.size() <= data.nodes_count) {
        const cgltf_node* node = stack.back();
        stack.pop_back();
        out.push_back(node);
        for (cgltf_size i = node->children_count; i > 0; --i) stack.push_back(node->children[i - 1]);
    }
    return out;
}

// Column-major 4x4 (as cgltf's).
struct Affine {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Vec3 point(const Vec3& p) const {
        return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
    }
};

Affine multiply(const Affine& a, const Affine& b) {
    Affine out;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a.m[k * 4 + r] * b.m[c * 4 + k];
            out.m[c * 4 + r] = sum;
        }
    }
    return out;
}

// The inverse of an affine matrix (its last row 0 0 0 1); false: not invertible.
bool invert(const Affine& a, Affine& out) {
    const auto e = [&a](int r, int c) { return a.m[c * 4 + r]; };
    const float det = e(0, 0) * (e(1, 1) * e(2, 2) - e(1, 2) * e(2, 1)) - e(0, 1) * (e(1, 0) * e(2, 2) - e(1, 2) * e(2, 0)) +
                      e(0, 2) * (e(1, 0) * e(2, 1) - e(1, 1) * e(2, 0));
    if (!(std::fabs(det) > 1e-12f)) return false;
    const float k = 1.0f / det;
    float inv[3][3];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;
            inv[r][c] = k * (e(r1, c1) * e(r2, c2) - e(r1, c2) * e(r2, c1));
        }
    }
    out = Affine{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) out.m[c * 4 + r] = inv[r][c];
        out.m[12 + r] = -(inv[r][0] * a.m[12] + inv[r][1] * a.m[13] + inv[r][2] * a.m[14]);
    }
    return true;
}

Affine world_of(const cgltf_node* node) {
    Affine a;
    cgltf_node_transform_world(node, a.m);
    return a;
}

Affine local_of(const cgltf_node* node) {
    Affine a;
    cgltf_node_transform_local(node, a.m);
    return a;
}

// Position, rotation and scale of an affine matrix with no shear (a mirror goes into x's scale).
void decompose(const Affine& a, Vec3& position, Quat& rotation, Vec3& scale) {
    position = {a.m[12], a.m[13], a.m[14]};
    Vec3 x{a.m[0], a.m[1], a.m[2]}, y{a.m[4], a.m[5], a.m[6]}, z{a.m[8], a.m[9], a.m[10]};
    scale = {length(x), length(y), length(z)};
    const float det = dot(x, cross(y, z));
    if (det < 0.0f) scale.x = -scale.x;
    x = scale.x != 0.0f ? x * (1.0f / scale.x) : Vec3{1, 0, 0};
    y = scale.y != 0.0f ? y * (1.0f / scale.y) : Vec3{0, 1, 0};
    z = scale.z != 0.0f ? z * (1.0f / scale.z) : Vec3{0, 0, 1};
    // (Rows of the rotation: r(i, j) = column j's i-th.)
    const float trace = x.x + y.y + z.z;
    Quat q;
    if (trace > 0.0f) {
        const float t = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(y.z - z.y) / t, (z.x - x.z) / t, (x.y - y.x) / t, 0.25f * t};
    } else if (x.x > y.y && x.x > z.z) {
        const float t = std::sqrt(1.0f + x.x - y.y - z.z) * 2.0f;
        q = {0.25f * t, (y.x + x.y) / t, (z.x + x.z) / t, (y.z - z.y) / t};
    } else if (y.y > z.z) {
        const float t = std::sqrt(1.0f + y.y - x.x - z.z) * 2.0f;
        q = {(y.x + x.y) / t, 0.25f * t, (z.y + y.z) / t, (z.x - x.z) / t};
    } else {
        const float t = std::sqrt(1.0f + z.z - x.x - y.y) * 2.0f;
        q = {(z.x + x.z) / t, (z.y + y.z) / t, 0.25f * t, (x.y - y.x) / t};
    }
    rotation = normalize(q);
}

// A node's mesh's points (its own frame) and triangles; `inside`: some use an "Inside..." material.
void mesh_points(const cgltf_node* node, std::vector<Vec3>& points, u64& triangles, bool& inside) {
    if (node == nullptr || node->mesh == nullptr) return;
    std::vector<float> unpacked;
    for (cgltf_size p = 0; p < node->mesh->primitives_count; ++p) {
        const cgltf_primitive& prim = node->mesh->primitives[p];
        if (prim.type != cgltf_primitive_type_triangles) continue;
        const cgltf_accessor* position = nullptr;
        for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
            if (prim.attributes[a].type == cgltf_attribute_type_position) position = prim.attributes[a].data;
        }
        if (position == nullptr || !readable(position) || position->type != cgltf_type_vec3) continue;
        unpacked.resize(position->count * 3);
        if (cgltf_accessor_unpack_floats(position, unpacked.data(), unpacked.size()) != unpacked.size()) continue;
        for (cgltf_size v = 0; v < position->count; ++v) {
            const Vec3 point{unpacked[v * 3], unpacked[v * 3 + 1], unpacked[v * 3 + 2]};
            if (std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z)) points.push_back(point);
        }
        triangles += (prim.indices != nullptr ? prim.indices->count : position->count) / 3;
        if (prim.material != nullptr && prim.material->name != nullptr && std::string_view(prim.material->name).starts_with("Inside")) {
            inside = true;
        }
    }
}

// "L<n>_..." -> n (1 to 4); 0: not a level's name.
u32 level_of(std::string_view name) {
    if (name.size() < 3 || name[0] != 'L' || name[2] != '_' || name[1] < '1' || name[1] > '4') return 0;
    return static_cast<u32>(name[1] - '0');
}

bool known_material(std::string_view m) {
    return m == "concrete" || m == "brick" || m == "stone" || m == "wood" || m == "plaster" || m == "drywall" ||
           m == "glass" || m == "metal";
}

// Why a piece's name cannot address its mesh ("file.glb|name"); "" when it can.
std::string unusable_name(const std::string& name, const std::unordered_map<std::string, u32>& count) {
    if (const auto it = count.find(name); it != count.end() && it->second > 1) {
        return "another object in the file has this name (names must differ)";
    }
    if (name.find_first_of("|/\\#") != std::string::npos) return "its name has | / \\ or # in it (rename it)";
    return {};
}

// Whether every point lies within a millimetre of one plane (a pane with no depth: no hull).
bool flat(std::span<const Vec3> points) {
    const Vec3 a = points[0];
    Vec3 normal{};
    float best = 0.0f;
    for (usize i = 1; i < points.size(); ++i) {
        for (usize j = i + 1; j < points.size(); ++j) {
            const Vec3 n = cross(points[i] - a, points[j] - a);
            const float l = dot(n, n);
            if (l > best) {
                best = l;
                normal = n;
            }
        }
    }
    if (best <= 1e-12f) return true; // (all on a line)
    normal = normal * (1.0f / std::sqrt(best));
    return std::all_of(points.begin(), points.end(), [&](const Vec3& p) { return std::fabs(dot(p - a, normal)) < 0.001f; });
}

BreakableFile read_breakable(std::span<const u8> bytes, const std::string& path_utf8, bool allow_files) {
    BreakableFile out;
    const auto data = parse_loaded(bytes, path_utf8, allow_files, true, out.error);
    if (data == nullptr) return out;
    const std::vector<const cgltf_node*> nodes = scene_nodes(*data);
    const cgltf_node* root = nullptr;
    for (const cgltf_node* n : nodes) {
        if (!breakable_root(n)) continue;
        if (root != nullptr) {
            out.error = "two objects say giant_breakable; export one breakable thing per file";
            return out;
        }
        root = n;
    }
    if (root == nullptr) {
        out.error = "no object says giant_breakable (the root empty needs the custom property giant_breakable = 1)";
        return out;
    }
    out.root = root->name != nullptr ? root->name : "";
    Affine to_root;
    if (!invert(world_of(root), to_root)) {
        out.error = "the root object is scaled to nothing";
        return out;
    }
    std::string root_material = extras_text(node_extras(root), "giant_material"); // (every piece's unless it says)
    if (!known_material(root_material)) {
        if (!root_material.empty()) {
            out.problems.push_back(out.root + ": giant_material \"" + root_material +
                                   "\" is not one of concrete, brick, stone, wood, plaster, drywall, glass, metal (taken as not said)");
        }
        root_material.clear();
    }
    // Names used more than once anywhere in the file: such a piece cannot be told from the other
    // when its mesh is imported by name, so both are left out.
    std::unordered_map<std::string, u32> name_count;
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        if (data->nodes[i].name != nullptr) ++name_count[data->nodes[i].name];
    }
    std::unordered_set<std::string> names;
    const auto name_of = [](const cgltf_node* n) { return n->name != nullptr ? std::string(n->name) : std::string("(unnamed)"); };
    const auto add_piece = [&](const cgltf_node* n, u32 parent, u32 level, bool whole) -> u32 {
        BreakablePiece p;
        p.name = name_of(n);
        p.parent = parent;
        p.level = level;
        p.whole = whole;
        decompose(multiply(to_root, world_of(n)), p.position, p.rotation, p.scale);
        std::vector<Vec3> points;
        mesh_points(n, points, p.triangles, p.inside_faces);
        if (!points.empty()) {
            p.lo = p.hi = points.front();
            for (const Vec3& v : points) {
                p.lo = {std::min(p.lo.x, v.x), std::min(p.lo.y, v.y), std::min(p.lo.z, v.z)};
                p.hi = {std::max(p.hi.x, v.x), std::max(p.hi.y, v.y), std::max(p.hi.z, v.z)};
            }
        }
        const std::string_view extras = node_extras(n);
        p.material = extras_text(extras, "giant_material");
        if (!p.material.empty() && !known_material(p.material)) {
            out.problems.push_back(p.name + ": giant_material \"" + p.material +
                                   "\" is not one of concrete, brick, stone, wood, plaster, drywall, glass, metal (taken as not said)");
            p.material.clear();
        }
        if (p.material.empty()) p.material = parent != k_breakable_no_parent ? out.pieces[parent].material : root_material;
        if (const auto v = extras_number(extras, "giant_strength"); v && *v > 0.0) p.strength = static_cast<float>(std::min(*v, 1e9));
        if (const auto v = extras_number(extras, "giant_support")) p.support = *v != 0.0;
        if (const auto v = extras_number(extras, "giant_anchor")) p.anchor = *v != 0.0;
        if (!whole) {
            // Its collision: a _col child's points in its frame, else its own.
            std::vector<Vec3> col;
            for (cgltf_size c = 0; c < n->children_count; ++c) {
                const cgltf_node* child = n->children[c];
                if (child->name == nullptr || !std::string_view(child->name).ends_with("_col")) continue;
                std::vector<Vec3> raw;
                u64 tris = 0;
                bool in = false;
                mesh_points(child, raw, tris, in);
                const Affine local = local_of(child);
                for (const Vec3& v : raw) col.push_back(local.point(v));
            }
            p.hull = hull_points(col.empty() ? points : col);
            std::vector<Vec3> as_placed; // (its scale counted: one of 0 flattens it too)
            for (const Vec3& v : p.hull) as_placed.push_back({v.x * p.scale.x, v.y * p.scale.y, v.z * p.scale.z});
            if (p.hull.size() >= 4 && flat(as_placed)) {
                out.problems.push_back(p.name + ": flat (no thickness: it will not be solid; give it some depth)");
                p.hull.clear();
            }
            const Vec3 extent = p.hi - p.lo;
            const Vec3 size{extent.x * std::fabs(p.scale.x), extent.y * std::fabs(p.scale.y), extent.z * std::fabs(p.scale.z)};
            if (std::max({size.x, size.y, size.z}) < k_smallest_breakable_piece) {
                out.problems.push_back(p.name + ": smaller than 5 cm across (it will turn to dust in play; cut fewer, larger pieces)");
            }
            if (p.triangles > k_breakable_piece_triangles) {
                out.problems.push_back(p.name + ": " + std::to_string(p.triangles) + " triangles (keep a piece under " +
                                       std::to_string(k_breakable_piece_triangles) + ")");
            }
        }
        out.pieces.push_back(std::move(p));
        return static_cast<u32>(out.pieces.size() - 1);
    };
    // The whole first, then the levels depth first (each piece before its children).
    for (cgltf_size c = 0; c < root->children_count; ++c) {
        const cgltf_node* n = root->children[c];
        const std::string name = name_of(n);
        if (!name.ends_with("_whole")) continue;
        if (n->mesh == nullptr) {
            out.problems.push_back(name + ": has no mesh (left out)");
            continue;
        }
        if (const std::string why = unusable_name(name, name_count); !why.empty()) {
            out.problems.push_back(name + ": " + why + " (left out)");
            continue;
        }
        if (std::any_of(out.pieces.begin(), out.pieces.end(), [](const BreakablePiece& p) { return p.whole; })) {
            out.problems.push_back(name + ": a second _whole (left out; one a file)");
            continue;
        }
        names.insert(name);
        add_piece(n, k_breakable_no_parent, 0, true);
    }
    struct Visit {
        const cgltf_node* node;
        u32 parent;
        u32 level; // its parent's level (the root: 0)
    };
    std::vector<Visit> stack;
    for (cgltf_size c = root->children_count; c > 0; --c) stack.push_back({root->children[c - 1], k_breakable_no_parent, 0});
    bool full = false;
    while (!stack.empty()) {
        const Visit v = stack.back();
        stack.pop_back();
        const std::string name = name_of(v.node);
        if (name.ends_with("_col") && v.level > 0) continue; // (read with its piece)
        if (name.ends_with("_whole") && v.level == 0) continue;
        const u32 level = level_of(name);
        if (level == 0) {
            out.problems.push_back(name + ": not named L1_ to L4_, _whole or _col (left out, with what is under it)");
            continue;
        }
        if (level != v.level + 1) {
            out.problems.push_back(name + ": an L" + std::to_string(level) + "_ piece under " +
                                   (v.level == 0 ? std::string("the root") : "an L" + std::to_string(v.level) + "_ piece") +
                                   " (it should be L" + std::to_string(v.level + 1) + "_; left out, with what is under it)");
            continue;
        }
        if (v.node->mesh == nullptr) {
            out.problems.push_back(name + ": has no mesh (left out, with what is under it)");
            continue;
        }
        if (const std::string why = unusable_name(name, name_count); !why.empty()) {
            out.problems.push_back(name + ": " + why + " (left out, with what is under it)");
            continue;
        }
        if (!names.insert(name).second) {
            out.problems.push_back(name + ": a second object of this name (left out, with what is under it; names must differ)");
            continue;
        }
        if (out.pieces.size() >= k_max_breakable_pieces) {
            if (!full) out.problems.push_back("more than " + std::to_string(k_max_breakable_pieces) + " pieces: the rest are left out");
            full = true;
            continue;
        }
        const u32 index = add_piece(v.node, v.parent, level, false);
        u32 children = 0;
        std::vector<Visit> mine;
        for (cgltf_size c = 0; c < v.node->children_count; ++c) {
            const cgltf_node* child = v.node->children[c];
            if (child->name != nullptr && std::string_view(child->name).ends_with("_col")) continue;
            if (++children > k_max_breakable_children) {
                out.problems.push_back(name + ": more than " + std::to_string(k_max_breakable_children) +
                                       " pieces cut from it (the rest are left out)");
                break;
            }
            mine.push_back({child, index, level});
        }
        for (auto it = mine.rbegin(); it != mine.rend(); ++it) stack.push_back(*it);
    }
    if (std::none_of(out.pieces.begin(), out.pieces.end(), [](const BreakablePiece& p) { return !p.whole; })) {
        out.error = "it has no L1_ pieces under the root";
    }
    return out;
}

} // namespace

bool is_breakable_gltf(const std::filesystem::path& path) {
    std::vector<u8> bytes;
    std::string full;
    std::string error;
    if (!read_gltf_bytes(path, bytes, full, error)) return false;
    const auto data = parse_loaded(bytes, full, true, false, error);
    if (data == nullptr) return false;
    for (const cgltf_node* n : scene_nodes(*data)) {
        if (breakable_root(n)) return true;
    }
    return false;
}

BreakableFile read_breakable_gltf(const std::filesystem::path& path) {
    std::vector<u8> bytes;
    std::string full;
    BreakableFile out;
    if (!read_gltf_bytes(path, bytes, full, out.error)) return out;
    return read_breakable(bytes, full, true);
}

BreakableFile read_breakable_gltf_memory(std::span<const u8> data) { return read_breakable(data, std::string(), false); }

ImportResult import_gltf_node(const std::filesystem::path& path, std::string_view node_name) {
    std::vector<u8> bytes;
    std::string full;
    ImportResult result;
    if (node_name.empty()) {
        result.error = "no object named";
        return result;
    }
    if (!read_gltf_bytes(path, bytes, full, result.error)) return result;
    return import(bytes, full, true, k_max_gltf_morph_values, false, node_name);
}

std::vector<ImportResult> import_gltf_nodes(const std::filesystem::path& path, std::span<const std::string> names) {
    std::vector<ImportResult> out(names.size());
    std::vector<u8> bytes;
    std::string full;
    ImportResult base;
    std::unique_ptr<cgltf_data, DataDeleter> data;
    std::vector<const cgltf_node*> shown;
    if (read_gltf_bytes(path, bytes, full, base.error)) data = load_for_import(bytes, full, true, base);
    if (data == nullptr || !shown_nodes(*data, shown, base)) {
        for (ImportResult& r : out) r.error = base.error;
        return out;
    }
    for (usize i = 0; i < names.size(); ++i) {
        ImportResult result = base;
        std::vector<const cgltf_node*> one = shown;
        if (names[i].empty()) {
            result.error = "no object named";
        } else if (pick_node(one, names[i], result)) {
            result = finish_import(*data, one, std::move(result), k_max_gltf_morph_values, false, true);
        }
        out[i] = std::move(result);
    }
    return out;
}

ImportResult import_gltf_node_memory(std::span<const u8> data, std::string_view node_name) {
    if (node_name.empty()) {
        ImportResult result;
        result.error = "no object named";
        return result;
    }
    return import(data, std::string(), false, k_max_gltf_morph_values, false, node_name);
}

std::vector<Vec3> hull_points(std::span<const Vec3> points, usize most) {
    std::vector<Vec3> out;
    if (points.empty() || most == 0) return out;
    // Few enough: each distinct point.
    std::vector<Vec3> distinct(points.begin(), points.end());
    std::sort(distinct.begin(), distinct.end(), [](const Vec3& a, const Vec3& b) {
        return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z;
    });
    distinct.erase(std::unique(distinct.begin(), distinct.end(),
                               [](const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }),
                   distinct.end());
    if (distinct.size() <= most) return distinct;
    // The farthest along `most` directions spread over the sphere (a Fibonacci spiral), each once.
    Vec3 centre{};
    for (const Vec3& p : distinct) centre = centre + p;
    centre = centre * (1.0f / static_cast<float>(distinct.size()));
    std::vector<u8> taken(distinct.size(), 0);
    const float golden = 2.39996323f;
    // (Several directions land on one corner: passes of more and more directions, each over the
    // whole sphere, until `most` corners are found. One pass of many stopped part way would keep
    // only the corners of one side.)
    for (usize directions = most; out.size() < most && directions <= most * 8; directions *= 2) {
        for (usize d = 0; d < directions && out.size() < most; ++d) {
            const float y = 1.0f - 2.0f * (static_cast<float>(d) + 0.5f) / static_cast<float>(directions);
            const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
            const float a = golden * static_cast<float>(d);
            const Vec3 dir{r * std::cos(a), y, r * std::sin(a)};
            usize best = 0;
            float far = -std::numeric_limits<float>::max();
            for (usize i = 0; i < distinct.size(); ++i) {
                const float along = dot(distinct[i] - centre, dir);
                if (along > far) {
                    far = along;
                    best = i;
                }
            }
            if (taken[best] == 0) {
                taken[best] = 1;
                out.push_back(distinct[best]);
            }
        }
    }
    return out;
}

} // namespace giant::geometry
