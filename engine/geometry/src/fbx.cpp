// FBX import: the ufbx scene written out as a .glb in memory, which the
// glTF import then reads (src/gltf.cpp), so a skinned FBX becomes the same
// character a skinned glTF does: one reader of skeletons, clips, morph
// targets, hit capsules and materials to keep right.
#include "giant/geometry/fbx.h"

#include "gltf_bytes.h"

#include <ufbx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace giant::geometry {

namespace {

struct SceneDeleter {
    void operator()(ufbx_scene* scene) const { ufbx_free_scene(scene); }
};
struct BakeDeleter {
    void operator()(ufbx_baked_anim* bake) const { ufbx_free_baked_anim(bake); }
};

// The .glb holds at most this much (its lengths are 32 bits).
constexpr usize k_max_glb_bytes = usize{3} << 30;
constexpr usize k_max_fbx_memory = usize{12} << 30; // ufbx may take, reading

std::string text(const ufbx_string& s) { return std::string(s.data, s.length); }

std::string json_text(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(u));
            out += buffer;
        } else {
            out += c;
        }
    }
    out += '"';
    return out;
}

std::string number(double v) {
    if (!std::isfinite(v)) return "0";
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.9g", v);
    return buffer;
}

std::string joined(const std::vector<std::string>& parts) {
    std::string out;
    for (usize i = 0; i < parts.size(); ++i) {
        if (i > 0) out += ',';
        out += parts[i];
    }
    return out;
}

float to_float(ufbx_real v) {
    const double d = static_cast<double>(v);
    return std::isfinite(d) ? static_cast<float>(std::clamp(d, -1e30, 1e30)) : 0.0f;
}

ufbx_vec3 normalized(const ufbx_vec3& v) {
    const double x = static_cast<double>(v.x), y = static_cast<double>(v.y), z = static_cast<double>(v.z);
    const double l = std::sqrt(x * x + y * y + z * z);
    ufbx_vec3 out;
    if (!(l > 0.0) || !std::isfinite(l)) {
        out.x = 0;
        out.y = 0;
        out.z = 0;
        return out;
    }
    out.x = static_cast<ufbx_real>(x / l);
    out.y = static_cast<ufbx_real>(y / l);
    out.z = static_cast<ufbx_real>(z / l);
    return out;
}

bool finite(const ufbx_matrix& m) {
    for (const ufbx_vec3& c : m.cols) {
        if (!std::isfinite(static_cast<double>(c.x)) || !std::isfinite(static_cast<double>(c.y)) ||
            !std::isfinite(static_cast<double>(c.z))) {
            return false;
        }
    }
    return true;
}

// The .glb being written: its buffer and what its JSON lists.
struct Glb {
    std::vector<u8> bin;
    std::vector<std::string> views, accessors;

    u32 view(const void* data, usize bytes) {
        while (bin.size() % 4 != 0) bin.push_back(0);
        const usize at = bin.size();
        bin.resize(at + bytes);
        if (bytes > 0) std::memcpy(bin.data() + at, data, bytes);
        views.push_back("{\"buffer\":0,\"byteOffset\":" + std::to_string(at) + ",\"byteLength\":" + std::to_string(bytes) + "}");
        return static_cast<u32>(views.size() - 1);
    }
    u32 accessor(std::string json) {
        accessors.push_back(std::move(json));
        return static_cast<u32>(accessors.size() - 1);
    }
    // Floats, `components` to an element. `bounds`: with min and max (positions, key times).
    u32 floats(const std::vector<float>& values, usize components, const char* type, bool bounds = false) {
        const usize count = values.size() / components;
        std::string json = "{\"bufferView\":" + std::to_string(view(values.data(), values.size() * sizeof(float))) +
                           ",\"componentType\":5126,\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"";
        if (bounds && count > 0) {
            std::vector<std::string> lo(components), hi(components);
            for (usize c = 0; c < components; ++c) {
                float a = values[c], b = values[c];
                for (usize i = 1; i < count; ++i) {
                    a = std::min(a, values[i * components + c]);
                    b = std::max(b, values[i * components + c]);
                }
                lo[c] = number(a);
                hi[c] = number(b);
            }
            json += ",\"min\":[" + joined(lo) + "],\"max\":[" + joined(hi) + "]";
        }
        return accessor(json + "}");
    }
    // Vec3s that are zero but at `indices` (rising), of `count` in all.
    u32 sparse(const std::vector<u32>& indices, const std::vector<float>& values, usize count) {
        const u32 at = view(indices.data(), indices.size() * sizeof(u32));
        const u32 of = view(values.data(), values.size() * sizeof(float));
        return accessor("{\"componentType\":5126,\"count\":" + std::to_string(count) + ",\"type\":\"VEC3\",\"sparse\":{\"count\":" +
                        std::to_string(indices.size()) + ",\"indices\":{\"bufferView\":" + std::to_string(at) +
                        ",\"componentType\":5125},\"values\":{\"bufferView\":" + std::to_string(of) + "}}}");
    }
};

// A path a map is named by, as one inside the FBX's folder with '/': empty if it is not one.
std::string inside(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.starts_with("./")) path.erase(0, 2);
    if (path.empty() || path.front() == '/' || path.back() == '/' || path.find(':') != std::string::npos) return {};
    for (const char c : path) {
        if (static_cast<unsigned char>(c) < 0x20) return {};
    }
    usize at = 0;
    while (at <= path.size()) {
        const usize end = std::min(path.find('/', at), path.size());
        const std::string_view part = std::string_view(path).substr(at, end - at);
        if (part.empty() || part == ".." || part == ".") return {};
        at = end + 1;
    }
    return path;
}

// The image file a texture names, as a path from the FBX's folder (in `folder`; the FBX is
// `stem`.fbx): its relative name, else a file of its name beside the FBX, in "textures" or in
// "<stem>.fbm". With `look`, the first that is a file there (empty: none); without, the first that
// could be. `base`: the file's own name.
std::string image_path(const ufbx_texture& texture, bool look, const std::filesystem::path& folder, const std::string& stem,
                       std::string& base) {
    std::string named = text(texture.filename);
    std::replace(named.begin(), named.end(), '\\', '/');
    base = named.substr(named.find_last_of('/') == std::string::npos ? 0 : named.find_last_of('/') + 1);
    const std::string candidates[] = {inside(text(texture.relative_filename)), inside(base), inside("textures/" + base),
                                      inside(stem + ".fbm/" + base)};
    for (const std::string& candidate : candidates) {
        if (candidate.empty()) continue;
        if (!look) return candidate;
        std::error_code ec;
        if (std::filesystem::is_regular_file(folder / std::filesystem::path(std::u8string(candidate.begin(), candidate.end())), ec)) {
            return candidate;
        }
    }
    return {};
}

// Where a skinned mesh's vertices go: to where they were bound, in the world, so every mesh on the
// skeleton shares its space. FBX poses a vertex as the sum over its bones of weight * the bone *
// the cluster's geometry-to-bone; the skin made here poses it as weight * the bone * the inverse
// of the bind kept for that bone (the first mesh's). The two agree when the vertex is placed by
// the sum of weight * that kept bind * its own cluster's geometry-to-bone: one matrix for the
// whole mesh in a file bound in one pose (`place`), a blend by the vertex's weights otherwise
// (a mesh bound with a bone somewhere else, as clothes fitted later can be).
struct Placement {
    ufbx_matrix place = ufbx_identity_matrix;
    ufbx_matrix turn = ufbx_identity_matrix; // for normals
    bool blended = false;
    const ufbx_skin_deformer* skin = nullptr;
    std::vector<ufbx_matrix> of_cluster;
    std::vector<u8> has; // per cluster: it has a matrix

    ufbx_matrix at(u32 vertex) const {
        if (!blended || skin == nullptr || vertex >= skin->vertices.count) return place;
        const ufbx_skin_vertex sv = skin->vertices.data[vertex];
        ufbx_matrix sum{};
        double total = 0.0;
        for (u32 w = 0; w < sv.num_weights && sv.weight_begin + w < skin->weights.count; ++w) {
            const ufbx_skin_weight& sw = skin->weights.data[sv.weight_begin + w];
            const double weight = static_cast<double>(sw.weight);
            if (sw.cluster_index >= of_cluster.size() || has[sw.cluster_index] == 0 || !(weight > 0.0) || !std::isfinite(weight)) continue;
            const ufbx_matrix& m = of_cluster[sw.cluster_index];
            for (int c = 0; c < 4; ++c) {
                sum.cols[c].x += static_cast<ufbx_real>(weight) * m.cols[c].x;
                sum.cols[c].y += static_cast<ufbx_real>(weight) * m.cols[c].y;
                sum.cols[c].z += static_cast<ufbx_real>(weight) * m.cols[c].z;
            }
            total += weight;
        }
        if (!(total > 0.0)) return place;
        for (ufbx_vec3& c : sum.cols) {
            c.x = static_cast<ufbx_real>(static_cast<double>(c.x) / total);
            c.y = static_cast<ufbx_real>(static_cast<double>(c.y) / total);
            c.z = static_cast<ufbx_real>(static_cast<double>(c.z) / total);
        }
        return finite(sum) ? sum : place;
    }
    ufbx_matrix turn_at(u32 vertex) const {
        if (!blended) return turn;
        const ufbx_matrix m = at(vertex);
        const ufbx_matrix n = ufbx_matrix_for_normals(&m);
        return finite(n) ? n : turn;
    }
};

// One material's triangles of a mesh, its vertices welded.
struct Part {
    const ufbx_material* material = nullptr;
    std::vector<float> positions, normals, uvs, weights;
    std::vector<u32> colors; // rgba
    std::vector<u16> joints;
    std::vector<u32> indices;
    std::vector<u32> source; // each vertex's FBX vertex
};

struct WeldKey {
    u32 vertex;
    float values[5]; // normal, uv
    u32 color;       // painted on it, rgba
    bool operator==(const WeldKey& o) const { return vertex == o.vertex && color == o.color && std::memcmp(values, o.values, sizeof(values)) == 0; }
};
struct WeldHash {
    usize operator()(const WeldKey& k) const {
        u64 h = (1469598103934665603ull ^ k.vertex) * 1099511628211ull ^ k.color;
        for (const float f : k.values) {
            u32 bits;
            std::memcpy(&bits, &f, sizeof(bits));
            h = (h ^ bits) * 1099511628211ull;
        }
        return static_cast<usize>(h ^ (h >> 29));
    }
};

// A blend shape's weight over a clip (the clip by its place among those written).
struct FbxMorphCurve {
    usize clip = 0;
    std::string name;
    std::vector<float> times, values;
};

class Converter {
public:
    // `animations_only`: a file of no skinned mesh still gives its skeleton (its bones) and clips.
    Converter(const ufbx_scene& scene, ImportResult& result, bool look, std::filesystem::path folder, std::string stem,
              bool animations_only = false)
        : m_scene(scene), m_result(result), m_look(look), m_animations_only(animations_only), m_folder(std::move(folder)),
          m_stem(std::move(stem)) {}

    // Writes the scene out: the .glb's JSON (m_json) and buffer (take_bin). False with m_result.error set.
    bool run() {
        m_joint_of.assign(m_scene.nodes.count, -1);
        m_mesh_of.assign(m_scene.meshes.count, -1);
        m_mesh_skinned.assign(m_scene.meshes.count, 0);
        m_material_of.assign(m_scene.materials.count, -1);
        find_joints();
        for (usize i = 0; i < m_scene.meshes.count; ++i) {
            const ufbx_mesh& mesh = *m_scene.meshes.data[i];
            if (mesh.instances.count == 0) continue;
            if (!convert(mesh)) return false;
        }
        std::vector<std::string> nodes;
        nodes.reserve(m_scene.nodes.count);
        for (usize i = 0; i < m_scene.nodes.count; ++i) nodes.push_back(node(*m_scene.nodes.data[i]));
        std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Giant FBX import\"},\"scene\":0,\"scenes\":[{\"nodes\":[" +
                           std::to_string(m_scene.root_node->typed_id) + "]}],\"nodes\":[" + joined(nodes) + "]";
        if (!m_meshes.empty()) json += ",\"meshes\":[" + joined(m_meshes) + "]";
        if (!m_joints.empty()) {
            std::vector<float> inverse;
            std::vector<std::string> members;
            for (usize j = 0; j < m_joints.size(); ++j) {
                ufbx_matrix m = ufbx_matrix_invert(&m_bind[j]);
                if (!finite(m)) m = ufbx_identity_matrix;
                for (int c = 0; c < 4; ++c) {
                    inverse.insert(inverse.end(), {to_float(m.cols[c].x), to_float(m.cols[c].y), to_float(m.cols[c].z), c == 3 ? 1.0f : 0.0f});
                }
                members.push_back(std::to_string(m_joints[j]->typed_id));
            }
            json += ",\"skins\":[{\"joints\":[" + joined(members) + "],\"inverseBindMatrices\":" +
                    std::to_string(m_glb.floats(inverse, 16, "MAT4")) + "}]";
            if (!animations(json)) return false;
        }
        if (!m_materials.empty()) json += ",\"materials\":[" + joined(m_materials) + "]";
        if (!m_images.empty()) {
            std::vector<std::string> textures;
            for (usize i = 0; i < m_images.size(); ++i) textures.push_back("{\"source\":" + std::to_string(i) + "}");
            json += ",\"textures\":[" + joined(textures) + "],\"images\":[" + joined(m_images) + "]";
        }
        if (!m_glb.accessors.empty()) {
            json += ",\"accessors\":[" + joined(m_glb.accessors) + "],\"bufferViews\":[" + joined(m_glb.views) +
                    "],\"buffers\":[{\"byteLength\":" + std::to_string((m_glb.bin.size() + 3) / 4 * 4) + "}]";
        }
        json += "}";
        while (json.size() % 4 != 0) json += ' ';
        std::vector<u8>& bin = m_glb.bin;
        while (bin.size() % 4 != 0) bin.push_back(0);
        if (json.size() > k_max_glb_bytes || bin.size() > k_max_glb_bytes - json.size()) {
            m_result.error = "the file is too big to import (over 3 GiB of meshes and animation)";
            return false;
        }
        m_json = std::move(json);
        return true;
    }
    std::vector<u8> take_bin() { return std::move(m_glb.bin); }
    std::string m_json;

private:
    void warn(const std::string& text_) {
        if (std::find(m_result.warnings.begin(), m_result.warnings.end(), text_) == m_result.warnings.end()) {
            m_result.warnings.push_back(text_);
        }
    }

    // The deformer that skins a mesh: its first with a bone.
    static const ufbx_skin_deformer* skin_of(const ufbx_mesh& mesh) {
        for (usize d = 0; d < mesh.skin_deformers.count; ++d) {
            const ufbx_skin_deformer* skin = mesh.skin_deformers.data[d];
            for (usize c = 0; c < skin->clusters.count; ++c) {
                if (skin->clusters.data[c]->bone_node != nullptr) return skin;
            }
        }
        return nullptr;
    }

    // Every bone a shown mesh is skinned to: the one skin's joints.
    void find_joints() {
        for (usize i = 0; i < m_scene.meshes.count; ++i) {
            const ufbx_mesh& mesh = *m_scene.meshes.data[i];
            const ufbx_skin_deformer* skin = mesh.instances.count > 0 ? skin_of(mesh) : nullptr;
            if (skin == nullptr) continue;
            for (usize c = 0; c < skin->clusters.count; ++c) {
                const ufbx_skin_cluster& cluster = *skin->clusters.data[c];
                if (cluster.bone_node == nullptr || !finite(cluster.bind_to_world)) continue;
                i32& joint = m_joint_of[cluster.bone_node->typed_id];
                if (joint >= 0) continue; // (bound again in another pose: the first stands, and Placement makes up for it)
                joint = static_cast<i32>(m_joints.size());
                m_joints.push_back(cluster.bone_node);
                m_bind.push_back(cluster.bind_to_world);
            }
        }
        // A file of animations alone (Character Creator's "Motion" export: the skeleton and its
        // clips, no mesh): its bones are the joints, bound where they stand.
        if (m_joints.empty() && m_animations_only) {
            for (usize i = 0; i < m_scene.nodes.count; ++i) {
                const ufbx_node* bone = m_scene.nodes.data[i];
                if (bone->bone == nullptr || bone->is_root || m_joint_of[bone->typed_id] >= 0) continue;
                m_joint_of[bone->typed_id] = static_cast<i32>(m_joints.size());
                m_joints.push_back(bone);
                m_bind.push_back(finite(bone->node_to_world) ? bone->node_to_world : ufbx_identity_matrix);
            }
        }
        // Every node above a bone is a joint too (none skinned to it), up to the scene's root: the
        // root bone a file skinned nothing to, the armature it hangs under. So what moves them moves
        // the character (a walk's root motion), and bones under different parents share a skeleton.
        const usize bones = m_joints.size();
        for (usize j = 0; j < bones; ++j) {
            for (const ufbx_node* p = m_joints[j]->parent; p != nullptr && !p->is_root && m_joint_of[p->typed_id] < 0; p = p->parent) {
                m_joint_of[p->typed_id] = static_cast<i32>(m_joints.size());
                m_joints.push_back(p);
                m_bind.push_back(finite(p->node_to_world) ? p->node_to_world : ufbx_identity_matrix);
            }
        }
    }

    bool convert(const ufbx_mesh& mesh) {
        if (!mesh.vertex_position.exists || !mesh.vertex_normal.exists || mesh.num_triangles == 0) return true;
        m_triangles += mesh.num_triangles;
        if (m_triangles > k_max_import_triangles) {
            m_result.error = "the file has more than 16 million triangles";
            return false;
        }
        const ufbx_skin_deformer* skin = skin_of(mesh);
        // What each cluster is in the skin, and where it puts the mesh (Placement).
        std::vector<i32> cluster_joint;
        Placement placement;
        if (skin != nullptr) {
            cluster_joint.resize(skin->clusters.count, -1);
            placement.of_cluster.resize(skin->clusters.count, ufbx_identity_matrix);
            placement.has.resize(skin->clusters.count, 0);
            bool any = false;
            double size = 0.0, apart = 0.0;
            for (usize c = 0; c < skin->clusters.count; ++c) {
                const ufbx_skin_cluster& cluster = *skin->clusters.data[c];
                const i32 joint = cluster.bone_node != nullptr ? m_joint_of[cluster.bone_node->typed_id] : -1;
                if (joint < 0) continue;
                cluster_joint[c] = joint;
                const ufbx_matrix m = ufbx_matrix_mul(&m_bind[static_cast<usize>(joint)], &cluster.geometry_to_bone);
                const double det = static_cast<double>(ufbx_matrix_determinant(&m));
                if (!finite(m) || !std::isfinite(det) || det == 0.0) continue;
                placement.of_cluster[c] = m;
                placement.has[c] = 1;
                if (!any) {
                    any = true;
                    placement.place = m;
                }
                for (int k = 0; k < 4; ++k) {
                    const ufbx_vec3& a = placement.place.cols[k];
                    const ufbx_vec3& b = m.cols[k];
                    size = std::max({size, std::abs(static_cast<double>(a.x)), std::abs(static_cast<double>(a.y)), std::abs(static_cast<double>(a.z))});
                    apart = std::max({apart, std::abs(static_cast<double>(a.x - b.x)), std::abs(static_cast<double>(a.y - b.y)),
                                      std::abs(static_cast<double>(a.z - b.z))});
                }
            }
            if (!any) {
                skin = nullptr; // (no bone of it could be used: the mesh as it stands)
                cluster_joint.clear();
            } else {
                placement.skin = skin;
                placement.blended = apart > 1e-5 * (1.0 + size);
                if (mesh.skin_deformers.count > 1) warn("a mesh with two skins: its first is used");
            }
        }
        placement.turn = ufbx_matrix_for_normals(&placement.place);
        const bool mirrored = static_cast<double>(ufbx_matrix_determinant(&placement.place)) < 0.0;
        // (A part's uvs are the set its material's colour map is laid on, with that map's tiling
        // worked in: said when another map of the material's is laid on another set, or tiled
        // another way, the only losses. A set no map uses, as a lightmap's, changes nothing here.)
        if (maps_on_other_uvs(mesh)) {
            warn("a map laid on another set of texture coordinates than its material's colour map, or tiled "
                 "differently from it, is drawn as the colour map is (a mesh keeps one set)");
        }

        std::vector<Part> parts;
        std::vector<u32> corners(std::max<usize>(mesh.max_face_triangles, 1) * 3);
        const bool painted = is_painted(mesh);
        const auto build = [&](const ufbx_material* material, const u32* faces, usize face_count, usize all_faces) {
            Part part;
            part.material = material;
            // The set its colour map is laid on, and that map's tiling. A texture's Translation,
            // Rotation and Scaling are Maya's frame offset, frame turn and repeat: the uv moved
            // back by the translation, turned back, then times the scale (4: four repeats).
            // Blender writes one over its own Mapping node's scale for the same picture: checked
            // against a file Blender wrote, which comes out as Blender draws it.
            const ufbx_texture* lead = material != nullptr ? lead_texture(*material) : nullptr;
            const ufbx_vertex_vec2& part_uv = mesh.uv_sets.count > 0 ? mesh.uv_sets.data[uv_set_of(mesh, lead)].vertex_uv : mesh.vertex_uv;
            const bool has_uv = part_uv.exists;
            const bool tiled = lead != nullptr && lead->has_uv_transform;
            std::unordered_map<WeldKey, u32, WeldHash> welded;
            const usize count = faces != nullptr ? face_count : all_faces;
            for (usize f = 0; f < count; ++f) {
                const usize face_index = faces != nullptr ? faces[f] : f;
                if (face_index >= mesh.faces.count) continue;
                const ufbx_face face = mesh.faces.data[face_index];
                if (face.num_indices < 3) continue;
                const u32 triangles = ufbx_triangulate_face(corners.data(), corners.size(), &mesh, face);
                for (u32 t = 0; t < triangles; ++t) {
                    u32 three[3];
                    for (u32 k = 0; k < 3; ++k) {
                        const u32 ix = corners[t * 3 + k];
                        const ufbx_vec3 n = ufbx_get_vertex_vec3(&mesh.vertex_normal, ix);
                        WeldKey key{};
                        key.vertex = mesh.vertex_indices.data[ix];
                        key.values[0] = to_float(n.x);
                        key.values[1] = to_float(n.y);
                        key.values[2] = to_float(n.z);
                        if (has_uv) {
                            ufbx_vec2 uv = ufbx_get_vertex_vec2(&part_uv, ix);
                            if (tiled) {
                                const ufbx_transform& by = lead->uv_transform;
                                // (Set by name: ufbx's vectors are unions, and clang wants braces round a list.)
                                ufbx_quat back = by.rotation;
                                back.x = -back.x;
                                back.y = -back.y;
                                back.z = -back.z;
                                ufbx_vec3 from{};
                                from.x = uv.x - by.translation.x;
                                from.y = uv.y - by.translation.y;
                                const ufbx_vec3 turned = ufbx_quat_rotate_vec3(back, from);
                                ufbx_vec2 moved{};
                                moved.x = turned.x * by.scale.x;
                                moved.y = turned.y * by.scale.y;
                                if (std::isfinite(static_cast<double>(moved.x)) && std::isfinite(static_cast<double>(moved.y))) uv = moved;
                            }
                            key.values[3] = to_float(uv.x);
                            key.values[4] = 1.0f - to_float(uv.y); // (FBX's v runs up)
                        }
                        // (Only a file with bones keeps them: another's vertices are not parted by them.)
                        if (painted && !m_bind.empty()) key.color = color_at(mesh, ix) | 0xFF000000u;
                        const auto [it, added] = welded.try_emplace(key, static_cast<u32>(part.source.size()));
                        if (added) {
                            const ufbx_matrix here = placement.at(key.vertex), here_turn = placement.turn_at(key.vertex);
                            const ufbx_vec3 p = ufbx_transform_position(&here, mesh.vertices.data[key.vertex]);
                            const ufbx_vec3 turned = normalized(ufbx_transform_direction(&here_turn, n));
                            part.positions.insert(part.positions.end(), {to_float(p.x), to_float(p.y), to_float(p.z)});
                            part.normals.insert(part.normals.end(), {to_float(turned.x), to_float(turned.y), to_float(turned.z)});
                            if (has_uv) part.uvs.insert(part.uvs.end(), {key.values[3], key.values[4]});
                            if (painted) part.colors.push_back(color_at(mesh, ix));
                            if (skin != nullptr) bind(*skin, cluster_joint, key.vertex, part);
                            part.source.push_back(key.vertex);
                        }
                        three[k] = it->second;
                    }
                    if (mirrored) std::swap(three[1], three[2]);
                    part.indices.insert(part.indices.end(), {three[0], three[1], three[2]});
                }
            }
            if (!part.indices.empty()) parts.push_back(std::move(part));
        };
        if (mesh.material_parts.count > 0) {
            for (usize p = 0; p < mesh.material_parts.count; ++p) {
                const ufbx_mesh_part& mp = mesh.material_parts.data[p];
                if (mp.num_triangles == 0) continue;
                build(mp.index < mesh.materials.count ? mesh.materials.data[mp.index] : nullptr, mp.face_indices.data,
                      mp.face_indices.count, 0);
            }
        } else {
            build(mesh.materials.count > 0 ? mesh.materials.data[0] : nullptr, nullptr, 0, mesh.faces.count);
        }
        if (parts.empty()) return true;

        // Blend shapes, as morph targets every part has (an empty one where the shape does not move it).
        struct Target {
            std::string name;
            const ufbx_blend_shape* shape;
            double weight;
        };
        std::vector<Target> targets;
        const std::vector<std::string> shape_names = mesh_shape_names(mesh);
        usize shape_at = 0;
        for (usize d = 0; d < mesh.blend_deformers.count; ++d) {
            const ufbx_blend_deformer& deformer = *mesh.blend_deformers.data[d];
            for (usize c = 0; c < deformer.channels.count; ++c) {
                const ufbx_blend_channel& channel = *deformer.channels.data[c];
                if (channel.target_shape == nullptr) continue;
                if (channel.keyframes.count > 1) warn("blend shapes with in-between shapes: only their last shape is read");
                const std::string& name = shape_names[shape_at++];
                if (name.empty()) continue; // (an exact copy of an earlier shape of its name)
                if (targets.size() >= usize{k_max_morph_targets} * 4) {
                    warn("a mesh has over " + std::to_string(k_max_morph_targets * 4) + " blend shapes: the rest were left out");
                    break;
                }
                targets.push_back({name, channel.target_shape, static_cast<double>(channel.weight)});
            }
        }
        // (Each part lists every target: a file of very many parts and shapes is not a character.)
        if (!targets.empty() && parts.size() * targets.size() > (usize{1} << 20)) {
            warn("a mesh of " + std::to_string(parts.size()) + " material parts and " + std::to_string(targets.size()) +
                 " blend shapes: its shapes were left out");
            targets.clear();
        }
        std::vector<std::vector<std::string>> part_targets(parts.size());
        if (!targets.empty()) {
            // The parts' vertices by the FBX vertex they came from: (part, vertex in it), from at[v] to at[v + 1].
            std::vector<u32> at(mesh.num_vertices + 1, 0);
            for (const Part& part : parts) {
                for (const u32 v : part.source) ++at[v + 1];
            }
            for (usize v = 0; v < mesh.num_vertices; ++v) at[v + 1] += at[v];
            std::vector<std::pair<u32, u32>> made(at[mesh.num_vertices]);
            {
                std::vector<u32> fill(at.begin(), at.end() - 1);
                for (u32 p = 0; p < parts.size(); ++p) {
                    for (u32 i = 0; i < parts[p].source.size(); ++i) made[fill[parts[p].source[i]]++] = {p, i};
                }
            }
            if (!morphs(mesh, targets.size(), [&targets](usize t) { return targets[t].shape; }, placement, parts, at, made, part_targets)) {
                return false;
            }
        }

        std::vector<std::string> primitives;
        for (usize p = 0; p < parts.size(); ++p) {
            const Part& part = parts[p];
            std::string json = "{\"attributes\":{\"POSITION\":" + std::to_string(m_glb.floats(part.positions, 3, "VEC3", true)) +
                               ",\"NORMAL\":" + std::to_string(m_glb.floats(part.normals, 3, "VEC3"));
            if (!part.uvs.empty()) json += ",\"TEXCOORD_0\":" + std::to_string(m_glb.floats(part.uvs, 2, "VEC2"));
            if (!part.colors.empty()) {
                const u32 colors = m_glb.accessor("{\"bufferView\":" + std::to_string(m_glb.view(part.colors.data(), part.colors.size() * sizeof(u32))) +
                                                  ",\"componentType\":5121,\"normalized\":true,\"count\":" +
                                                  std::to_string(part.colors.size()) + ",\"type\":\"VEC4\"}");
                json += ",\"COLOR_0\":" + std::to_string(colors);
            }
            if (!part.joints.empty()) {
                const u32 joints = m_glb.accessor("{\"bufferView\":" + std::to_string(m_glb.view(part.joints.data(), part.joints.size() * sizeof(u16))) +
                                                  ",\"componentType\":5123,\"count\":" + std::to_string(part.joints.size() / 4) +
                                                  ",\"type\":\"VEC4\"}");
                json += ",\"JOINTS_0\":" + std::to_string(joints) + ",\"WEIGHTS_0\":" + std::to_string(m_glb.floats(part.weights, 4, "VEC4"));
            }
            const u32 indices = m_glb.accessor("{\"bufferView\":" + std::to_string(m_glb.view(part.indices.data(), part.indices.size() * sizeof(u32))) +
                                               ",\"componentType\":5125,\"count\":" + std::to_string(part.indices.size()) +
                                               ",\"type\":\"SCALAR\"}");
            json += "},\"indices\":" + std::to_string(indices);
            const i32 material = part.material != nullptr ? material_index(*part.material) : -1;
            if (material >= 0) json += ",\"material\":" + std::to_string(material);
            if (!targets.empty()) json += ",\"targets\":[" + joined(part_targets[p]) + "]";
            primitives.push_back(json + "}");
            if (m_glb.bin.size() > k_max_glb_bytes) {
                m_result.error = "the file is too big to import (over 3 GiB of meshes)";
                return false;
            }
        }
        std::string json = "{\"name\":" + json_text(text(mesh.name).empty() && mesh.instances.count > 0 ? text(mesh.instances.data[0]->name) : text(mesh.name)) +
                           ",\"primitives\":[" + joined(primitives) + "]";
        if (!targets.empty()) {
            std::vector<std::string> weights, names;
            for (const Target& t : targets) {
                weights.push_back(number(std::clamp(t.weight, 0.0, 1.0)));
                names.push_back(json_text(t.name));
            }
            json += ",\"weights\":[" + joined(weights) + "],\"extras\":{\"targetNames\":[" + joined(names) + "]}";
        }
        m_mesh_of[mesh.typed_id] = static_cast<i32>(m_meshes.size());
        m_mesh_skinned[mesh.typed_id] = skin != nullptr && !parts[0].joints.empty() ? 1 : 0;
        m_meshes.push_back(json + "}");
        return true;
    }

    // A vertex's four heaviest bones, their weights summing to one.
    void bind(const ufbx_skin_deformer& skin, const std::vector<i32>& cluster_joint, u32 vertex, Part& part) {
        std::array<std::pair<float, u16>, 4> best{};
        if (vertex < skin.vertices.count) {
            const ufbx_skin_vertex sv = skin.vertices.data[vertex];
            for (u32 w = 0; w < sv.num_weights && sv.weight_begin + w < skin.weights.count; ++w) {
                const ufbx_skin_weight& sw = skin.weights.data[sv.weight_begin + w];
                const float weight = to_float(sw.weight);
                if (sw.cluster_index >= cluster_joint.size() || cluster_joint[sw.cluster_index] < 0 || !(weight > 0.0f)) continue;
                std::pair<float, u16> entry{weight, static_cast<u16>(cluster_joint[sw.cluster_index])};
                for (auto& slot : best) {
                    if (entry.first > slot.first) std::swap(entry, slot);
                }
            }
        }
        float sum = 0.0f;
        for (const auto& slot : best) sum += slot.first;
        if (!(sum > 0.0f)) {
            warn("vertices of a skinned mesh that no bone moves were bound to its first bone");
            best = {};
            best[0] = {1.0f, 0};
            for (const i32 j : cluster_joint) {
                if (j >= 0) {
                    best[0].second = static_cast<u16>(j);
                    break;
                }
            }
            sum = 1.0f;
        }
        for (const auto& slot : best) {
            part.joints.push_back(slot.first > 0.0f ? slot.second : u16{0});
            part.weights.push_back(slot.first / sum);
        }
    }

    // Each blend shape's moves of the parts' vertices, and the turn of their normals: made from the
    // surface as the shape leaves it (each vertex's normal over its faces, by their areas, before and
    // after), which holds whatever the file wrote for the shape's normals.
    template <typename ShapeOf>
    bool morphs(const ufbx_mesh& mesh, usize target_count, const ShapeOf& shape_of, const Placement& placement,
                const std::vector<Part>& parts, const std::vector<u32>& made_at, const std::vector<std::pair<u32, u32>>& made,
                std::vector<std::vector<std::string>>& part_targets) {
        const usize vertex_count = mesh.num_vertices;
        const auto vertex_of = [&mesh](usize index) { return mesh.vertex_indices.data[index]; };
        struct V3 {
            double x = 0, y = 0, z = 0;
        };
        // A face's normal times its area (Newell), with `at` giving each vertex's place.
        const auto face_normal = [&](const ufbx_face& face, const auto& at) {
            V3 n;
            for (u32 k = 0; k < face.num_indices; ++k) {
                const V3 a = at(vertex_of(face.index_begin + k));
                const V3 b = at(vertex_of(face.index_begin + (k + 1) % face.num_indices));
                n.x += (a.y - b.y) * (a.z + b.z);
                n.y += (a.z - b.z) * (a.x + b.x);
                n.z += (a.x - b.x) * (a.y + b.y);
            }
            return n;
        };
        const auto base = [&mesh](u32 v) {
            const ufbx_vec3& p = mesh.vertices.data[v];
            return V3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
        };
        // Each vertex's faces, and its normal summed over them.
        std::vector<u32> first(vertex_count + 1, 0), faces_of;
        std::vector<V3> summed(vertex_count);
        for (usize f = 0; f < mesh.faces.count; ++f) {
            const ufbx_face& face = mesh.faces.data[f];
            if (face.num_indices < 3) continue;
            const V3 n = face_normal(face, base);
            for (u32 k = 0; k < face.num_indices; ++k) {
                const u32 v = vertex_of(face.index_begin + k);
                ++first[v + 1];
                summed[v].x += n.x;
                summed[v].y += n.y;
                summed[v].z += n.z;
            }
        }
        for (usize v = 0; v < vertex_count; ++v) first[v + 1] += first[v];
        faces_of.resize(first[vertex_count]);
        {
            std::vector<u32> fill(first.begin(), first.end() - 1);
            for (usize f = 0; f < mesh.faces.count; ++f) {
                const ufbx_face& face = mesh.faces.data[f];
                if (face.num_indices < 3) continue;
                for (u32 k = 0; k < face.num_indices; ++k) faces_of[fill[vertex_of(face.index_begin + k)]++] = static_cast<u32>(f);
            }
        }
        const auto unit = [](const V3& v) {
            const double l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
            return l > 0.0 && std::isfinite(l) ? V3{v.x / l, v.y / l, v.z / l} : V3{};
        };
        const auto turned = [&placement, &unit](u32 vertex, const V3& n) {
            const ufbx_matrix turn = placement.turn_at(vertex);
            ufbx_vec3 v;
            v.x = static_cast<ufbx_real>(n.x);
            v.y = static_cast<ufbx_real>(n.y);
            v.z = static_cast<ufbx_real>(n.z);
            const ufbx_vec3 t = ufbx_transform_direction(&turn, v);
            return unit(V3{static_cast<double>(t.x), static_cast<double>(t.y), static_cast<double>(t.z)});
        };

        std::vector<V3> offset(vertex_count), change(vertex_count);
        std::vector<u32> moved_at(vertex_count, ~0u), changed_at(vertex_count, ~0u), face_at(mesh.faces.count, ~0u);
        std::vector<u32> moved, changed; // this shape's vertices
        std::vector<V3> turns;           // of `changed`, in bind space
        using Found = std::pair<u32, std::array<float, 3>>;
        std::vector<std::vector<Found>> found_moves(parts.size()), found_turns(parts.size()); // per part
        std::vector<u32> sparse_at;
        std::vector<float> sparse_values;
        for (usize t = 0; t < target_count; ++t) {
            const ufbx_blend_shape& shape = *shape_of(t);
            const u32 stamp = static_cast<u32>(t);
            moved.clear();
            changed.clear();
            turns.clear();
            const usize offsets = std::min({shape.num_offsets, shape.offset_vertices.count, shape.position_offsets.count});
            m_morph_values += offsets;
            if (m_morph_values > k_max_fbx_morph_values) {
                m_result.error = "the file's blend shapes move more than " + std::to_string(k_max_fbx_morph_values / 1000000) + " million vertices";
                return false;
            }
            for (usize o = 0; o < offsets; ++o) {
                const u32 v = shape.offset_vertices.data[o];
                const ufbx_vec3& d = shape.position_offsets.data[o];
                const V3 delta{static_cast<double>(d.x), static_cast<double>(d.y), static_cast<double>(d.z)};
                if (v >= vertex_count || !std::isfinite(delta.x + delta.y + delta.z) || moved_at[v] == stamp) continue;
                if (delta.x == 0.0 && delta.y == 0.0 && delta.z == 0.0) continue;
                moved_at[v] = stamp;
                offset[v] = delta;
                moved.push_back(v);
            }
            const auto after = [&](u32 v) {
                V3 p = base(v);
                if (moved_at[v] == stamp) {
                    p.x += offset[v].x;
                    p.y += offset[v].y;
                    p.z += offset[v].z;
                }
                return p;
            };
            for (const u32 v : moved) {
                for (u32 at = first[v]; at < first[v + 1]; ++at) {
                    const u32 f = faces_of[at];
                    if (face_at[f] == stamp) continue;
                    face_at[f] = stamp;
                    const ufbx_face& face = mesh.faces.data[f];
                    const V3 was = face_normal(face, base), now = face_normal(face, after);
                    for (u32 k = 0; k < face.num_indices; ++k) {
                        const u32 c = vertex_of(face.index_begin + k);
                        if (changed_at[c] != stamp) {
                            changed_at[c] = stamp;
                            change[c] = {};
                            changed.push_back(c);
                        }
                        change[c].x += now.x - was.x;
                        change[c].y += now.y - was.y;
                        change[c].z += now.z - was.z;
                    }
                }
            }
            turns.reserve(changed.size());
            for (const u32 c : changed) {
                const V3 was = turned(c, summed[c]);
                const V3 now = turned(c, V3{summed[c].x + change[c].x, summed[c].y + change[c].y, summed[c].z + change[c].z});
                const bool both = (was.x != 0.0 || was.y != 0.0 || was.z != 0.0) && (now.x != 0.0 || now.y != 0.0 || now.z != 0.0);
                turns.push_back(both ? V3{now.x - was.x, now.y - was.y, now.z - was.z} : V3{});
            }
            // Each of `vertices` with its three values, to the parts' vertices made from it.
            const auto spread = [&](const std::vector<u32>& vertices, const auto& value, std::vector<std::vector<Found>>& into) {
                for (std::vector<Found>& list : into) list.clear();
                for (usize i = 0; i < vertices.size(); ++i) {
                    const u32 v = vertices[i];
                    if (made_at[v] == made_at[v + 1]) continue;
                    const std::array<float, 3> d = value(i, v);
                    if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= 1e-12f) continue;
                    for (u32 e = made_at[v]; e < made_at[v + 1]; ++e) into[made[e].first].push_back({made[e].second, d});
                }
            };
            spread(moved, [&](usize, u32 v) {
                ufbx_vec3 d;
                d.x = static_cast<ufbx_real>(offset[v].x);
                d.y = static_cast<ufbx_real>(offset[v].y);
                d.z = static_cast<ufbx_real>(offset[v].z);
                const ufbx_matrix here = placement.at(v);
                const ufbx_vec3 placed = ufbx_transform_direction(&here, d);
                return std::array<float, 3>{to_float(placed.x), to_float(placed.y), to_float(placed.z)};
            }, found_moves);
            spread(changed, [&](usize i, u32) {
                // (Under 1e-4 of a turn is none: the square's floor here is 1e-12, so cut at 1e-8 first.)
                const V3& d = turns[i];
                if (d.x * d.x + d.y * d.y + d.z * d.z <= 1e-8) return std::array<float, 3>{0.0f, 0.0f, 0.0f};
                return std::array<float, 3>{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)};
            }, found_turns);
            for (usize p = 0; p < parts.size(); ++p) {
                std::string json = "{";
                // A sparse accessor of the part's vertices found (in rising order).
                const auto write = [&](std::vector<Found>& found, const char* name) {
                    if (found.empty()) return;
                    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.first < b.first; });
                    sparse_at.clear();
                    sparse_values.clear();
                    for (const Found& entry : found) {
                        sparse_at.push_back(entry.first);
                        sparse_values.insert(sparse_values.end(), entry.second.begin(), entry.second.end());
                    }
                    if (json.size() > 1) json += ',';
                    json += std::string("\"") + name + "\":" + std::to_string(m_glb.sparse(sparse_at, sparse_values, parts[p].source.size()));
                };
                write(found_moves[p], "POSITION");
                write(found_turns[p], "NORMAL");
                part_targets[p].push_back(json + "}");
            }
            if (m_glb.bin.size() > k_max_glb_bytes) {
                m_result.error = "the file is too big to import (over 3 GiB of blend shapes)";
                return false;
            }
        }
        return true;
    }

    // The colour painted on a corner (the mesh's first set of them), rgba.
    static u32 color_at(const ufbx_mesh& mesh, u32 corner) {
        const ufbx_vec4 c = ufbx_get_vertex_vec4(&mesh.vertex_color, corner);
        u32 rgba = 0;
        for (u32 k = 0; k < 4; ++k) {
            const double v = static_cast<double>(c.v[k]);
            rgba |= static_cast<u32>(std::lround(std::clamp(std::isfinite(v) ? v : 1.0, 0.0, 1.0) * 255.0)) << (8 * k);
        }
        return rgba;
    }
    // Whether any corner of the mesh is painted another colour than white.
    static bool is_painted(const ufbx_mesh& mesh) {
        if (!mesh.vertex_color.exists) return false;
        for (u32 i = 0; i < mesh.num_indices; ++i) {
            if ((color_at(mesh, i) & 0xFFFFFFu) != 0xFFFFFFu) return true;
        }
        return false;
    }

    // The mesh's uv set a texture is laid on (by the texture's named set; one naming none, or a
    // set the mesh lacks, is on the first).
    static usize uv_set_of(const ufbx_mesh& mesh, const ufbx_texture* texture) {
        if (texture == nullptr || texture->uv_set.length == 0) return 0;
        const std::string_view named(texture->uv_set.data, texture->uv_set.length);
        for (usize u = 1; u < mesh.uv_sets.count; ++u) {
            if (named == std::string_view(mesh.uv_sets.data[u].name.data, mesh.uv_sets.data[u].name.length)) return u;
        }
        return 0;
    }

    // The maps of a material that are handed on (drawn), its colour map first.
    static std::array<const ufbx_texture*, 7> drawn_textures(const ufbx_material& material) {
        const auto either = [](const ufbx_texture* a, const ufbx_texture* b) { return file_texture(a != nullptr ? a : b); };
        return {either(material.pbr.base_color.texture, material.fbx.diffuse_color.texture),
                either(material.pbr.normal_map.texture, material.fbx.normal_map.texture),
                either(material.pbr.opacity.texture, material.fbx.transparency_color.texture),
                file_texture(material.pbr.roughness.texture),
                file_texture(material.pbr.metalness.texture),
                file_texture(material.pbr.ambient_occlusion.texture),
                either(material.pbr.emission_color.texture, material.pbr.emission_factor.texture)};
    }

    // The map a material's uvs go by: its colour map, else the first other map it is drawn with.
    static const ufbx_texture* lead_texture(const ufbx_material& material) {
        for (const ufbx_texture* texture : drawn_textures(material)) {
            if (texture != nullptr) return texture;
        }
        return nullptr;
    }

    // A map one of the mesh's materials is drawn with, laid on another uv set than the material's
    // colour map (lead_texture), or tiled another way.
    static bool maps_on_other_uvs(const ufbx_mesh& mesh) {
        for (usize m = 0; m < mesh.materials.count; ++m) {
            const ufbx_material* material = mesh.materials.data[m];
            if (material == nullptr) continue;
            const ufbx_texture* lead = lead_texture(*material);
            if (lead == nullptr) continue;
            const usize set = uv_set_of(mesh, lead);
            for (const ufbx_texture* texture : drawn_textures(*material)) {
                if (texture == nullptr || texture == lead) continue;
                if (uv_set_of(mesh, texture) != set) return true;
                if (texture->has_uv_transform != lead->has_uv_transform) return true;
                if (lead->has_uv_transform && std::memcmp(&texture->uv_to_texture, &lead->uv_to_texture, sizeof(ufbx_matrix)) != 0) return true;
            }
        }
        return false;
    }

    // The file texture a texture shows (a layered or procedural one's first file).
    static const ufbx_texture* file_texture(const ufbx_texture* texture) {
        if (texture != nullptr && texture->type != UFBX_TEXTURE_FILE && texture->file_textures.count > 0) texture = texture->file_textures.data[0];
        return texture;
    }

    // The image a texture names as an index in m_images: a file in the FBX's folder, else the
    // image kept inside the FBX (read back by read_gltf_image with its texture file's index); -1
    // (warned of) if it is neither.
    i32 image(const ufbx_texture* texture, const std::string& material) {
        texture = file_texture(texture);
        if (texture == nullptr) return -1;
        std::string base;
        const std::string chosen = image_path(*texture, m_look, m_folder, m_stem, base);
        if (chosen.empty()) {
            // (An image inside the file: its texture file's own bytes.)
            const bool inside_file = texture->has_file && texture->file_index < m_scene.texture_files.count &&
                                     m_scene.texture_files.data[texture->file_index].content.size > 0;
            if (!inside_file) {
                warn("a map of \"" + material + "\" (" + (base.empty() ? std::string("unnamed") : base) +
                     ") is not a file in the FBX's folder nor kept inside it, and was left out");
                return -1;
            }
            const std::string key = "\n" + std::to_string(texture->file_index); // (never a path)
            if (const auto had = m_image_of.find(key); had != m_image_of.end()) return had->second;
            const i32 index = static_cast<i32>(m_images.size());
            // (A data URI marks it as kept in the file; its bytes are read only when drawn.)
            m_images.push_back("{\"uri\":\"data:application/octet-stream;base64,\"}");
            m_image_file.push_back(static_cast<i32>(texture->file_index));
            m_image_of.emplace(key, index);
            return index;
        }
        const auto had = m_image_of.find(chosen);
        if (had != m_image_of.end()) return had->second;
        std::string uri;
        for (const char c : chosen) {
            const unsigned char u = static_cast<unsigned char>(c);
            if ((u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || c == '-' || c == '.' || c == '_' || c == '~' || c == '/') {
                uri += c;
            } else {
                char buffer[4];
                std::snprintf(buffer, sizeof(buffer), "%%%02X", static_cast<unsigned>(u));
                uri += buffer;
            }
        }
        const i32 index = static_cast<i32>(m_images.size());
        m_images.push_back("{\"uri\":" + json_text(uri) + "}");
        m_image_file.push_back(-1);
        m_image_of.emplace(chosen, index);
        return index;
    }

    i32 material_index(const ufbx_material& material) {
        i32& index = m_material_of[material.typed_id];
        if (index >= 0) return index;
        const std::string name = text(material.name);
        const auto unit = [](ufbx_real v, double fallback) {
            const double d = static_cast<double>(v);
            return std::isfinite(d) ? std::clamp(d, 0.0, 1.0) : fallback;
        };
        const ufbx_texture* color_map = material.pbr.base_color.texture != nullptr ? material.pbr.base_color.texture : material.fbx.diffuse_color.texture;
        const ufbx_texture* normal_map = material.pbr.normal_map.texture != nullptr ? material.pbr.normal_map.texture : material.fbx.normal_map.texture;
        const ufbx_texture* opacity_map = material.pbr.opacity.texture != nullptr ? material.pbr.opacity.texture : material.fbx.transparency_color.texture;
        const i32 color_image = image(color_map, name);
        const i32 normal_image = image(normal_map, name);
        double rgb[3] = {1.0, 1.0, 1.0};
        if (color_image < 0 && material.pbr.base_color.has_value) {
            const double factor = material.pbr.base_factor.has_value ? unit(material.pbr.base_factor.value_real, 1.0) : 1.0;
            rgb[0] = unit(material.pbr.base_color.value_vec4.x, 1.0) * factor;
            rgb[1] = unit(material.pbr.base_color.value_vec4.y, 1.0) * factor;
            rgb[2] = unit(material.pbr.base_color.value_vec4.z, 1.0) * factor;
        }
        const double alpha = material.pbr.opacity.has_value && opacity_map == nullptr ? unit(material.pbr.opacity.value_real, 1.0) : 1.0;
        const double roughness = material.pbr.roughness.has_value ? unit(material.pbr.roughness.value_real, 0.6) : 0.6;
        const double metallic = material.pbr.metalness.has_value ? unit(material.pbr.metalness.value_real, 0.0) : 0.0;
        // Roughness and metalness maps, an image each, are handed on in the material's extras
        // (glTF has one packed image for both): only from a material that is physically based in
        // the file (a Phong one's would be its shininess, which runs the other way).
        std::vector<std::string> own;
        const auto own_map = [&](const char* key, i32 at) {
            if (at >= 0) own.push_back(std::string("\"") + key + "\":" + std::to_string(at));
        };
        const bool physical = material.shader_type != UFBX_SHADER_UNKNOWN && material.shader_type != UFBX_SHADER_FBX_LAMBERT &&
                              material.shader_type != UFBX_SHADER_FBX_PHONG;
        if (physical) {
            own_map("giant_roughness_image", image(material.pbr.roughness.texture, name));
            own_map("giant_metallic_image", image(material.pbr.metalness.texture, name));
        } else if (material.pbr.roughness.texture != nullptr || material.pbr.metalness.texture != nullptr ||
                   material.fbx.specular_exponent.texture != nullptr) {
            warn("a shininess map of \"" + name + "\" is not read (the material is not a physically based one in the file): "
                 "give a roughness map in the entity's or the part's maps");
        }
        std::string json = "{\"name\":" + json_text(name) + ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + number(rgb[0]) + "," +
                           number(rgb[1]) + "," + number(rgb[2]) + "," + number(alpha) + "],\"roughnessFactor\":" + number(roughness) +
                           ",\"metallicFactor\":" + number(metallic);
        if (color_image >= 0) json += ",\"baseColorTexture\":{\"index\":" + std::to_string(color_image) + "}";
        json += "}";
        if (normal_image >= 0) json += ",\"normalTexture\":{\"index\":" + std::to_string(normal_image) + "}";
        // Its ambient occlusion map.
        if (const i32 occlusion = image(material.pbr.ambient_occlusion.texture, name); occlusion >= 0) {
            json += ",\"occlusionTexture\":{\"index\":" + std::to_string(occlusion) + "}";
        }
        // The light it gives off: its emission colour times its factor (past 1 as glTF's
        // KHR_materials_emissive_strength), and its emission map.
        {
            const ufbx_material_map& colour = material.pbr.emission_color;
            const double factor = material.pbr.emission_factor.has_value ? static_cast<double>(material.pbr.emission_factor.value_real) : 1.0;
            const ufbx_texture* glow_map = colour.texture != nullptr ? colour.texture : material.pbr.emission_factor.texture;
            const i32 glow_image = image(glow_map, name);
            double glow[3] = {0.0, 0.0, 0.0};
            if (colour.has_value || glow_image >= 0) {
                const double f = std::isfinite(factor) ? std::clamp(factor, 0.0, 1000.0) : 1.0;
                // (With a map, the map is the colour, as the colour map is: exporters leave the
                // colour's own value at its default, black, under a map.)
                const bool painted = glow_image >= 0;
                glow[0] = (painted ? 1.0 : std::clamp(static_cast<double>(colour.value_vec4.x), 0.0, 1000.0)) * f;
                glow[1] = (painted ? 1.0 : std::clamp(static_cast<double>(colour.value_vec4.y), 0.0, 1000.0)) * f;
                glow[2] = (painted ? 1.0 : std::clamp(static_cast<double>(colour.value_vec4.z), 0.0, 1000.0)) * f;
                for (double& g : glow) g = std::isfinite(g) ? g : 0.0;
            }
            const double brightest = std::max({glow[0], glow[1], glow[2]});
            if (brightest > 0.0) {
                const double strength = std::max(brightest, 1.0);
                json += ",\"emissiveFactor\":[" + number(glow[0] / strength) + "," + number(glow[1] / strength) + "," + number(glow[2] / strength) + "]";
                if (strength > 1.0) json += ",\"extensions\":{\"KHR_materials_emissive_strength\":{\"emissiveStrength\":" + number(strength) + "}}";
                if (glow_image >= 0) json += ",\"emissiveTexture\":{\"index\":" + std::to_string(glow_image) + "}";
            }
        }
        if (opacity_map != nullptr || alpha < 1.0) {
            json += ",\"alphaMode\":\"BLEND\"";
            // (An opacity map that is the colour map's own file is that map's alpha.)
            if (opacity_map != nullptr && (color_map == nullptr || text(opacity_map->filename) != text(color_map->filename))) {
                own_map("giant_opacity_image", image(opacity_map, name));
            }
        }
        if (!own.empty()) json += ",\"extras\":{" + joined(own) + "}";
        index = static_cast<i32>(m_materials.size());
        m_materials.push_back(json + "}");
        return index;
    }

    std::string node(const ufbx_node& n) {
        std::string json = "{\"name\":" + json_text(text(n.name));
        if (n.children.count > 0) {
            std::vector<std::string> children;
            for (usize c = 0; c < n.children.count; ++c) children.push_back(std::to_string(n.children.data[c]->typed_id));
            json += ",\"children\":[" + joined(children) + "]";
        }
        const ufbx_transform& t = n.local_transform;
        const ufbx_quat q = ufbx_quat_normalize(t.rotation);
        json += ",\"translation\":[" + number(static_cast<double>(t.translation.x)) + "," + number(static_cast<double>(t.translation.y)) + "," +
                number(static_cast<double>(t.translation.z)) + "],\"rotation\":" + rotation(q) + ",\"scale\":[" +
                number(scale_of(t.scale.x)) + "," + number(scale_of(t.scale.y)) + "," + number(scale_of(t.scale.z)) + "]";
        if (n.mesh != nullptr && m_mesh_of[n.mesh->typed_id] >= 0) {
            json += ",\"mesh\":" + std::to_string(m_mesh_of[n.mesh->typed_id]);
            if (m_mesh_skinned[n.mesh->typed_id] != 0) json += ",\"skin\":0";
        }
        return json + "}";
    }
    static double scale_of(ufbx_real v) {
        const double d = static_cast<double>(v);
        return std::isfinite(d) ? d : 1.0;
    }
    static std::string rotation(const ufbx_quat& q) {
        const double x = static_cast<double>(q.x), y = static_cast<double>(q.y), z = static_cast<double>(q.z), w = static_cast<double>(q.w);
        const double l = std::sqrt(x * x + y * y + z * z + w * w);
        if (!(l > 0.0) || !std::isfinite(l)) return "[0,0,0,1]";
        return "[" + number(x / l) + "," + number(y / l) + "," + number(z / l) + "," + number(w / l) + "]";
    }

    // Each animation stack as a clip: the nodes' moves sampled (ufbx bakes its curves to keys to blend
    // in straight lines), those that hold still at their rest left out.
    bool animations(std::string& json) {
        std::vector<std::string> clips;
        for (usize s = 0; s < m_scene.anim_stacks.count; ++s) {
            const ufbx_anim_stack& stack = *m_scene.anim_stacks.data[s];
            ufbx_bake_opts opts{};
            opts.trim_start_time = true;
            opts.key_reduction_enabled = true;
            opts.temp_allocator.memory_limit = k_max_fbx_memory;
            opts.result_allocator.memory_limit = k_max_fbx_memory;
            ufbx_error error{};
            const std::unique_ptr<ufbx_baked_anim, BakeDeleter> bake(ufbx_bake_anim(&m_scene, stack.anim, &opts, &error));
            if (!bake) {
                warn("the animation \"" + text(stack.name) + "\" could not be read (" + text(error.description) + ")");
                continue;
            }
            std::vector<std::string> samplers, channels;
            const auto add = [&](u32 target, const char* path, const std::vector<float>& times, const std::vector<float>& values, usize components) {
                m_keys += times.size();
                if (m_keys > anim::k_max_keys) return; // (refused below)
                const u32 in = m_glb.floats(times, 1, "SCALAR", true);
                const u32 out = m_glb.floats(values, components, components == 4 ? "VEC4" : "VEC3");
                channels.push_back("{\"sampler\":" + std::to_string(samplers.size()) + ",\"target\":{\"node\":" + std::to_string(target) +
                                   ",\"path\":\"" + path + "\"}}");
                samplers.push_back("{\"input\":" + std::to_string(in) + ",\"output\":" + std::to_string(out) + ",\"interpolation\":\"LINEAR\"}");
            };
            std::vector<float> times, values;
            for (usize b = 0; b < bake->nodes.count; ++b) {
                const ufbx_baked_node& baked = bake->nodes.data[b];
                if (baked.typed_id >= m_scene.nodes.count || m_joint_of[baked.typed_id] < 0) continue; // (the skeleton only)
                const ufbx_transform& rest = m_scene.nodes.data[baked.typed_id]->local_transform;
                const auto vec3_keys = [&](const ufbx_baked_vec3_list& keys, bool constant, const ufbx_vec3& at_rest, const char* path) {
                    if (keys.count == 0) return;
                    if (constant) {
                        const ufbx_vec3& v = keys.data[0].value;
                        const double apart = std::abs(static_cast<double>(v.x - at_rest.x)) + std::abs(static_cast<double>(v.y - at_rest.y)) +
                                             std::abs(static_cast<double>(v.z - at_rest.z));
                        if (apart < 1e-6) return;
                    }
                    times.clear();
                    values.clear();
                    for (usize k = 0; k < keys.count; ++k) {
                        times.push_back(key_time(times, keys.data[k].time));
                        values.insert(values.end(), {to_float(keys.data[k].value.x), to_float(keys.data[k].value.y), to_float(keys.data[k].value.z)});
                    }
                    add(baked.typed_id, path, times, values, 3);
                };
                vec3_keys(baked.translation_keys, baked.constant_translation, rest.translation, "translation");
                vec3_keys(baked.scale_keys, baked.constant_scale, rest.scale, "scale");
                if (baked.rotation_keys.count > 0) {
                    const ufbx_quat first = ufbx_quat_normalize(baked.rotation_keys.data[0].value);
                    const ufbx_quat r = ufbx_quat_normalize(rest.rotation);
                    const double dot = std::abs(static_cast<double>(first.x * r.x + first.y * r.y + first.z * r.z + first.w * r.w));
                    if (!(baked.constant_rotation && dot > 1.0 - 1e-9)) {
                        times.clear();
                        values.clear();
                        double last[4] = {0, 0, 0, 1};
                        for (usize k = 0; k < baked.rotation_keys.count; ++k) {
                            const ufbx_quat q = ufbx_quat_normalize(baked.rotation_keys.data[k].value);
                            double now[4] = {static_cast<double>(q.x), static_cast<double>(q.y), static_cast<double>(q.z), static_cast<double>(q.w)};
                            if (!std::isfinite(now[0] + now[1] + now[2] + now[3])) std::copy(std::begin(last), std::end(last), std::begin(now));
                            // (The short way round from the key before.)
                            if (k > 0 && now[0] * last[0] + now[1] * last[1] + now[2] * last[2] + now[3] * last[3] < 0.0) {
                                for (double& v : now) v = -v;
                            }
                            std::copy(std::begin(now), std::end(now), std::begin(last));
                            times.push_back(key_time(times, baked.rotation_keys.data[k].time));
                            for (const double v : now) values.push_back(static_cast<float>(v));
                        }
                        add(baked.typed_id, "rotation", times, values, 4);
                    }
                }
            }
            // Blend shape weights' curves ("DeformPercent", in hundredths): kept apart, and put on the
            // clip once the glTF import has made it (it reads a mesh's weights as every target's at
            // every key, which a face of hundreds of shapes over a long clip would not fit).
            std::unordered_map<u32, const ufbx_baked_prop*> weights;
            for (usize e = 0; e < bake->elements.count; ++e) {
                const ufbx_baked_element& element = bake->elements.data[e];
                for (usize p = 0; p < element.props.count; ++p) {
                    if (text(element.props.data[p].name) == "DeformPercent") weights[element.element_id] = &element.props.data[p];
                }
            }
            bool morphed = false;
            if (!weights.empty()) {
                std::unordered_map<std::string, bool> seen; // (shapes of one name share a weight: the first curve that moves)
                for (usize m = 0; m < m_scene.meshes.count; ++m) {
                    const ufbx_mesh& mesh = *m_scene.meshes.data[m];
                    if (m_mesh_of[mesh.typed_id] < 0) continue;
                    usize index = 0; // among the mesh's shapes, as convert() counts them
                    const std::vector<std::string> names = mesh_shape_names(mesh);
                    for (usize d = 0; d < mesh.blend_deformers.count; ++d) {
                        const ufbx_blend_deformer& deformer = *mesh.blend_deformers.data[d];
                        for (usize c = 0; c < deformer.channels.count; ++c) {
                            const ufbx_blend_channel& channel = *deformer.channels.data[c];
                            if (channel.target_shape == nullptr) continue;
                            const usize at = index++;
                            const auto found = weights.find(channel.element_id);
                            if (found == weights.end()) continue;
                            const ufbx_baked_prop& prop = *found->second;
                            if (prop.keys.count == 0) continue;
                            if (prop.constant_value &&
                                std::abs(static_cast<double>(prop.keys.data[0].value.x) / 100.0 - static_cast<double>(channel.weight)) < 1e-6) {
                                continue;
                            }
                            FbxMorphCurve curve;
                            curve.clip = clips.size();
                            curve.name = at < names.size() ? names[at] : std::string();
                            if (curve.name.empty() || !seen.emplace(curve.name, true).second) continue;
                            for (usize k = 0; k < prop.keys.count; ++k) {
                                const double value = static_cast<double>(prop.keys.data[k].value.x) / 100.0;
                                if (!std::isfinite(value)) continue;
                                curve.times.push_back(key_time(curve.times, prop.keys.data[k].time));
                                curve.values.push_back(static_cast<float>(std::clamp(value, -8.0, 8.0)));
                            }
                            if (curve.times.empty()) continue;
                            m_keys += curve.times.size();
                            if (m_keys > anim::k_max_keys) break;
                            m_morph_curves.push_back(std::move(curve));
                            morphed = true;
                        }
                    }
                }
            }
            if (m_keys > anim::k_max_keys || m_glb.bin.size() > k_max_glb_bytes) {
                m_result.error = "the file's animations have more than 8 million keys";
                return false;
            }
            if (channels.empty() && !morphed) continue;
            std::string clip = "{\"name\":" + json_text(text(stack.name));
            if (!channels.empty()) clip += ",\"samplers\":[" + joined(samplers) + "],\"channels\":[" + joined(channels) + "]";
            clips.push_back(clip + "}");
        }
        if (!clips.empty()) json += ",\"animations\":[" + joined(clips) + "]";
        m_clips = clips.size();
        return true;
    }

    // A key's time after those in `times`: as a float, and past the last (a step is two keys a
    // millisecond apart, which far into a clip are one float: the later takes the next one up).
    static float key_time(const std::vector<float>& times, double seconds) {
        const float time = std::isfinite(seconds) ? static_cast<float>(std::clamp(seconds, 0.0, 1e6)) : 0.0f;
        if (times.empty() || time > times.back()) return time;
        return std::nextafter(times.back(), std::numeric_limits<float>::infinity());
    }

    // What a blend shape's morph target is called: its shape's name, else its channel's, else by
    // its place in the mesh (never empty: the clips' curves find their target by it).
    static std::string shape_name(const ufbx_blend_channel& channel, usize index) {
        std::string name = channel.target_shape != nullptr ? text(channel.target_shape->name) : std::string();
        if (name.empty()) name = text(channel.name);
        return name.empty() ? "shape " + std::to_string(index + 1) : name;
    }

    // Two shapes that move the same vertices by the same offsets. (Their own normals are not
    // read: the import makes a shape's normals from how it moves.)
    static bool same_shape(const ufbx_blend_shape& a, const ufbx_blend_shape& b) {
        if (&a == &b) return true;
        if (a.num_offsets != b.num_offsets) return false;
        for (usize i = 0; i < a.num_offsets; ++i) {
            const ufbx_vec3 &p = a.position_offsets.data[i], &q = b.position_offsets.data[i];
            if (a.offset_vertices.data[i] != b.offset_vertices.data[i] || p.x != q.x || p.y != q.y || p.z != q.z) return false;
        }
        return true;
    }

    // The names a mesh's shapes are kept by, one per channel with a shape in the order convert()
    // reads them: a name repeated in the mesh is "name (2)" (then 3, ...) when the shape moves
    // otherwise than every earlier one of that name, and "" (passed over: it adds nothing, as
    // Character Creator's hair shapes come twice) when it is an exact copy of one.
    std::vector<std::string> mesh_shape_names(const ufbx_mesh& mesh) {
        std::vector<std::string> names;
        std::unordered_map<std::string, std::vector<const ufbx_blend_shape*>> of_name;
        bool copies = false, renamed = false;
        for (usize d = 0; d < mesh.blend_deformers.count; ++d) {
            const ufbx_blend_deformer& deformer = *mesh.blend_deformers.data[d];
            for (usize c = 0; c < deformer.channels.count; ++c) {
                const ufbx_blend_channel& channel = *deformer.channels.data[c];
                if (channel.target_shape == nullptr) continue;
                std::string name = shape_name(channel, names.size());
                std::vector<const ufbx_blend_shape*>& had = of_name[name];
                if (std::any_of(had.begin(), had.end(), [&](const ufbx_blend_shape* s) { return same_shape(*s, *channel.target_shape); })) {
                    copies = true;
                    names.emplace_back();
                    continue;
                }
                had.push_back(channel.target_shape);
                if (had.size() > 1) {
                    renamed = true;
                    name += " (" + std::to_string(had.size()) + ")";
                }
                names.push_back(std::move(name));
            }
        }
        if (copies) warn("blend shapes repeating another of the same name in their mesh exactly were passed over (no change)");
        if (renamed) warn("blend shapes repeating a name in their mesh but moving otherwise were kept as \"name (2)\"");
        return names;
    }

public:
    std::vector<FbxMorphCurve> m_morph_curves;
    std::vector<i32> m_image_file; // per image written: its texture file's index when kept inside the FBX, else -1
    usize m_clips = 0; // animations written, in the clips' order

private:
    const ufbx_scene& m_scene;
    ImportResult& m_result;
    bool m_look;
    bool m_animations_only;
    std::filesystem::path m_folder;
    std::string m_stem; // the file's name without ".fbx", UTF-8
    Glb m_glb;
    std::vector<i32> m_joint_of;           // per node: its joint in the skin
    std::vector<const ufbx_node*> m_joints;
    std::vector<ufbx_matrix> m_bind;       // per joint: where it was bound, in the world
    std::vector<i32> m_mesh_of;            // per FBX mesh: its glTF mesh
    std::vector<u8> m_mesh_skinned;
    std::vector<i32> m_material_of;
    std::vector<std::string> m_meshes, m_materials, m_images;
    std::unordered_map<std::string, i32> m_image_of;
    u64 m_triangles = 0;
    u64 m_morph_values = 0;
    usize m_keys = 0; // of the clips, over the file
};

// The .glb of a JSON chunk and a buffer (both padded to four bytes).
std::vector<u8> glb_of(const std::string& json, const std::vector<u8>& bin) {
    std::vector<u8> out;
    out.reserve(28 + json.size() + bin.size());
    const auto put = [&out](usize v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
    };
    put(0x46546C67); // "glTF"
    put(2);
    put(12 + 8 + json.size() + (bin.empty() ? 0 : 8 + bin.size()));
    put(json.size());
    put(0x4E4F534A); // JSON
    out.insert(out.end(), json.begin(), json.end());
    if (!bin.empty()) {
        put(bin.size());
        put(0x004E4942); // BIN
        out.insert(out.end(), bin.begin(), bin.end());
    }
    return out;
}

// The blend shape weights' curves, as morph channels of the clips the glTF import made (one a
// stack written, in their order: `clips` of them), each on the morph target of its shape's name.
void add_morph_curves(const std::vector<FbxMorphCurve>& curves, usize clips, ImportResult& result) {
    SkinnedImport& skinned = *result.skinned;
    const auto warn = [&result](const std::string& text_) {
        if (std::find(result.warnings.begin(), result.warnings.end(), text_) == result.warnings.end()) result.warnings.push_back(text_);
    };
    if (skinned.clips.size() != clips) {
        warn("the animation of blend shape weights was left out (the file's clips could not be told apart)");
        return;
    }
    std::unordered_map<std::string, u32> morph_of;
    for (u32 m = 0; m < skinned.mesh.morphs.size(); ++m) morph_of.emplace(skinned.mesh.morphs[m].name, m);
    // (As the import cuts a target's name.)
    const auto cut = [](std::string name) {
        if (name.size() > k_max_morph_name_bytes) {
            usize bytes = k_max_morph_name_bytes;
            while (bytes > 0 && (static_cast<u8>(name[bytes]) & 0xC0) == 0x80) --bytes;
            name.resize(bytes);
        }
        return name;
    };
    std::vector<usize> had(skinned.clips.size());
    std::vector<float> lasted(skinned.clips.size());
    for (usize c = 0; c < had.size(); ++c) {
        had[c] = skinned.clips[c].channels.size();
        lasted[c] = skinned.clips[c].duration;
    }
    usize lost = 0;
    for (const FbxMorphCurve& curve : curves) {
        if (curve.clip >= skinned.clips.size() || curve.times.empty()) continue;
        // By its name, or as that name stands in the .glb's JSON (the glTF import keeps a name
        // with a quote or a backslash in it as written there).
        auto found = morph_of.find(cut(curve.name));
        if (found == morph_of.end()) {
            const std::string written = json_text(curve.name);
            found = morph_of.find(cut(written.substr(1, written.size() - 2)));
        }
        if (found == morph_of.end()) {
            ++lost;
            continue;
        }
        anim::Clip& clip = skinned.clips[curve.clip];
        anim::Channel channel;
        channel.joint = found->second;
        channel.path = anim::Path::morph;
        channel.interpolation = anim::Interpolation::linear;
        channel.times = curve.times;
        channel.values.reserve(curve.values.size());
        for (const float v : curve.values) channel.values.push_back(Vec4{v, 0.0f, 0.0f, 0.0f});
        clip.duration = std::max(clip.duration, curve.times.back());
        clip.channels.push_back(std::move(channel));
    }
    if (lost > 0) {
        warn(std::to_string(lost) + " blend shape weight curves move shapes the import did not keep (a character keeps " +
             std::to_string(k_max_morph_targets) + " morph targets): their animation was left out");
    }
    for (usize c = 0; c < skinned.clips.size(); ++c) {
        anim::Clip& clip = skinned.clips[c];
        if (clip.channels.size() == had[c] || anim::validate(clip, skinned.skeleton, skinned.mesh.morphs.size()).empty()) continue;
        clip.channels.resize(had[c]);
        clip.duration = lasted[c];
        warn("the animation of blend shape weights in \"" + clip.name + "\" could not be kept");
    }
}

// An FBX's images kept inside it are its texture files: each material's map of one is said by
// that file's index (read_gltf_image reads it back), not by its place among the .glb's images.
void point_at_texture_files(const std::vector<i32>& image_file, ImportResult& result) {
    for (ImportedMaterial& m : result.materials) {
        for (ImportedImage* image : {&m.base_color_image, &m.normal_image, &m.roughness_metal_image, &m.occlusion_image, &m.emissive_image,
                                     &m.roughness_image, &m.metallic_image, &m.opacity_image}) {
            if (image->embedded < 0) continue;
            const usize at = static_cast<usize>(image->embedded);
            image->embedded = at < image_file.size() ? image_file[at] : -1;
        }
    }
}

// `owned`: the vector `bytes` are in, when it is the import's to free as soon as ufbx has read it.
// `animations_only`: as import_fbx_animations.
ImportResult import(std::span<const u8> bytes, const std::string& path_utf8, bool from_file, std::vector<u8>* owned = nullptr,
                    bool animations_only = false) {
    ImportResult result;
    std::string json;
    std::vector<u8> bin;
    std::vector<FbxMorphCurve> curves;
    std::vector<i32> image_file;
    usize clips = 0;
    {
        ufbx_load_opts opts{};
        opts.target_axes = ufbx_axes_right_handed_y_up;
        opts.target_unit_meters = 1.0f;
        opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
        opts.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
        opts.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_COMPENSATE;
        opts.generate_missing_normals = true;
        opts.normalize_normals = true;
        opts.clean_skin_weights = true;
        opts.ignore_embedded = animations_only; // (images inside the file: their maps are read from it)
        opts.load_external_files = false; // (nothing the file names is opened by ufbx)
        opts.temp_allocator.memory_limit = k_max_fbx_memory;
        opts.result_allocator.memory_limit = k_max_fbx_memory;
        ufbx_error error{};
        const std::unique_ptr<ufbx_scene, SceneDeleter> scene(ufbx_load_memory(bytes.data(), bytes.size(), &opts, &error));
        if (owned != nullptr) std::vector<u8>().swap(*owned); // (the scene holds its own copy of what it read)
        if (!scene) {
            result.error = "not an FBX file the import can read (" + text(error.description) + ")";
            return result;
        }
        std::filesystem::path folder;
        std::string stem;
        if (from_file) {
            const std::filesystem::path file(std::u8string(path_utf8.begin(), path_utf8.end()));
            folder = file.parent_path().lexically_normal();
            const std::u8string name = file.stem().u8string();
            stem.assign(name.begin(), name.end());
        }
        Converter converter(*scene, result, from_file, folder, stem, animations_only);
        if (!converter.run()) {
            if (result.error.empty()) result.error = "the file could not be read";
            return result;
        }
        json = std::move(converter.m_json);
        bin = converter.take_bin();
        curves = std::move(converter.m_morph_curves);
        image_file = std::move(converter.m_image_file);
        clips = converter.m_clips;
    }
    // The scene is freed by here; the buffer once the .glb holds it; the .glb once it is read.
    std::vector<u8> glb = glb_of(json, bin);
    std::vector<u8>().swap(bin);
    std::string().swap(json);
    std::vector<std::string> warnings = std::move(result.warnings);
    result = import_gltf_bytes(glb, path_utf8, from_file, k_max_fbx_morph_values, animations_only);
    std::vector<u8>().swap(glb);
    result.warnings.insert(result.warnings.begin(), warnings.begin(), warnings.end());
    if (result.ok() && result.skinned && !curves.empty()) add_morph_curves(curves, clips, result);
    if (result.ok()) point_at_texture_files(image_file, result);
    return result;
}

} // namespace

bool is_fbx_path(const std::filesystem::path& path) {
    const std::u8string extension = path.extension().u8string(); // (never the system's code page: that can throw)
    return extension.size() == 4 && extension[0] == u8'.' && (extension[1] == u8'f' || extension[1] == u8'F') &&
           (extension[2] == u8'b' || extension[2] == u8'B') && (extension[3] == u8'x' || extension[3] == u8'X');
}

namespace {

ImportResult import_fbx_path(const std::filesystem::path& path, bool animations_only) {
    ImportResult result;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        result.error = "could not open the file";
        return result;
    }
    const std::streamoff length = file.tellg();
    if (length < 0 || static_cast<u64>(length) > k_max_import_file_bytes) {
        result.error = "the file could not be read, or is over 2 GiB";
        return result;
    }
    std::vector<u8> bytes(static_cast<usize>(length));
    file.seekg(0);
    if (length > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), length)) {
        result.error = "the file could not be read";
        return result;
    }
    std::error_code ec;
    std::filesystem::path full = std::filesystem::absolute(path, ec);
    if (ec) full = path;
    const std::u8string utf8 = full.u8string();
    return import(bytes, std::string(utf8.begin(), utf8.end()), true, &bytes, animations_only);
}

} // namespace

ImportResult import_fbx_file(const std::filesystem::path& path) { return import_fbx_path(path, false); }

ImportResult import_fbx_animations(const std::filesystem::path& path) { return import_fbx_path(path, true); }

namespace {

// The file read for its materials and textures alone (with the images kept inside it when
// `embedded`); null if it cannot be.
std::unique_ptr<ufbx_scene, SceneDeleter> load_materials(const std::filesystem::path& path, bool embedded) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return nullptr;
    const std::streamoff length = file.tellg();
    if (length <= 0 || static_cast<u64>(length) > k_max_import_file_bytes) return nullptr;
    std::vector<u8> bytes(static_cast<usize>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), length)) return nullptr;
    ufbx_load_opts opts{};
    opts.ignore_geometry = true;
    opts.ignore_animation = true;
    opts.ignore_embedded = !embedded;
    opts.load_external_files = false;
    opts.temp_allocator.memory_limit = k_max_fbx_memory;
    opts.result_allocator.memory_limit = k_max_fbx_memory;
    ufbx_error error{};
    return std::unique_ptr<ufbx_scene, SceneDeleter>(ufbx_load_memory(bytes.data(), bytes.size(), &opts, &error));
}

} // namespace

bool fbx_image_names(const std::filesystem::path& path, std::vector<std::string>& names) {
    names.clear();
    const std::unique_ptr<ufbx_scene, SceneDeleter> scene = load_materials(path, false);
    if (!scene) return false;
    std::error_code ec;
    std::filesystem::path full = std::filesystem::absolute(path, ec);
    if (ec) full = path;
    const std::filesystem::path folder = full.parent_path().lexically_normal();
    const std::u8string stem_u8 = full.stem().u8string();
    const std::string stem(stem_u8.begin(), stem_u8.end());
    for (usize t = 0; t < scene->textures.count; ++t) {
        const ufbx_texture& texture = *scene->textures.data[t];
        if (texture.type != UFBX_TEXTURE_FILE) continue;
        std::string base;
        std::string name = image_path(texture, true, folder, stem, base);
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) names.push_back(std::move(name));
    }
    return true;
}

namespace {

// The images kept inside the last .fbx read for one (the file by its path, size and time), so a
// cook's several maps and its workers share one reading of the file; let go once each has been
// read, or when another file is.
struct KeptImages {
    std::mutex lock;
    std::filesystem::path path;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type time{};
    std::vector<std::vector<u8>> images; // by texture file index (empty: none kept)
    std::vector<u8> read;                // per image: handed out
    usize unread = 0;
};

KeptImages& kept_images() {
    static KeptImages kept;
    return kept;
}

} // namespace

bool read_fbx_image(const std::filesystem::path& path, u32 index, std::vector<u8>& out, std::string& error) {
    out.clear();
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    const std::filesystem::file_time_type time = ec ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(path, ec);
    if (ec) {
        error = "the FBX could not be read again for an image kept inside it";
        return false;
    }
    KeptImages& kept = kept_images();
    const std::lock_guard<std::mutex> hold(kept.lock); // (a second reader of the file waits for the first's reading)
    if (kept.path != path || kept.size != size || kept.time != time || kept.images.empty()) {
        kept.images.clear();
        kept.read.clear();
        kept.unread = 0;
        kept.path.clear();
        const std::unique_ptr<ufbx_scene, SceneDeleter> scene = load_materials(path, true);
        if (!scene) {
            error = "the FBX could not be read again for an image kept inside it";
            return false;
        }
        kept.images.resize(scene->texture_files.count);
        kept.read.assign(scene->texture_files.count, 0);
        for (usize i = 0; i < scene->texture_files.count; ++i) {
            const ufbx_blob& content = scene->texture_files.data[i].content;
            if (content.size == 0) continue;
            const u8* data = static_cast<const u8*>(content.data);
            kept.images[i].assign(data, data + content.size);
            ++kept.unread;
        }
        kept.path = path;
        kept.size = size;
        kept.time = time;
    }
    if (index >= kept.images.size() || kept.images[index].empty()) {
        error = "the FBX keeps no image " + std::to_string(index) + " inside it";
        return false;
    }
    out = kept.images[index];
    if (kept.read[index] == 0) {
        kept.read[index] = 1;
        if (--kept.unread == 0) { // (every image read once: let them go)
            std::vector<std::vector<u8>>().swap(kept.images);
            kept.read.clear();
            kept.path.clear();
        }
    }
    return true;
}

ImportResult import_fbx_memory(std::span<const u8> data) { return import(data, std::string(), false); }

} // namespace giant::geometry
