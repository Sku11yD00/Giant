#include "giant/world/model.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

std::string model_problem(const Model& model) {
    if (model.name.empty()) return "a model needs a name";
    if (model.points.size() > k_max_model_points) return "at most " + std::to_string(k_max_model_points) + " points";
    if (model.faces.size() > k_max_model_faces) return "at most " + std::to_string(k_max_model_faces) + " faces";
    if (model.colours.empty() || model.colours.size() > k_max_model_colours) {
        return "1 to " + std::to_string(k_max_model_colours) + " colours";
    }
    for (const Vec3& c : model.colours) {
        for (const float v : {c.x, c.y, c.z}) {
            if (!std::isfinite(v) || v < 0.0f || v > 1.0f) return "colours are 0 to 1";
        }
    }
    for (usize i = 0; i < model.points.size(); ++i) {
        const Vec3& p = model.points[i];
        for (const float v : {p.x, p.y, p.z}) {
            if (!std::isfinite(v) || std::abs(v) > k_most_model_extent) {
                return "point " + std::to_string(i) + " is not within " + std::to_string(static_cast<int>(k_most_model_extent)) + " m";
            }
        }
    }
    std::vector<u32> seen;
    for (usize f = 0; f < model.faces.size(); ++f) {
        const ModelFace& face = model.faces[f];
        const std::string at = "face " + std::to_string(f) + ": ";
        if (face.corners.size() < 3 || face.corners.size() > k_max_face_corners) {
            return at + "3 to " + std::to_string(k_max_face_corners) + " corners";
        }
        if (face.colour >= model.colours.size()) return at + "no colour " + std::to_string(face.colour);
        seen.assign(face.corners.begin(), face.corners.end());
        std::sort(seen.begin(), seen.end());
        if (std::adjacent_find(seen.begin(), seen.end()) != seen.end()) return at + "a corner used twice";
        if (seen.back() >= model.points.size()) return at + "no point " + std::to_string(seen.back());
    }
    return {};
}

} // namespace giant::world
