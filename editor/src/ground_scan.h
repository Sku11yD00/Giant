#pragma once

// A ground scan's folder (as scan libraries unpack a surface: one image a channel, named by it,
// and a small json beside them that says how large the scanned piece of ground was) read into
// what a terrain layer takes: its images, the metres one repeat covers and how high its relief
// stands. So a scan lies at its true size without the numbers being looked up by hand.

#include <string>
#include <string_view>
#include <vector>

#include "giant/world/material_maps.h"

namespace giant::editor {

struct GroundScan {
    world::MaterialMaps maps;   // base_color, normal, roughness, occlusion: what was found
    std::string relief_map;     // the height (displacement) image, "" if none the editor reads
    float tiling = 0.0f;        // metres a repeat covers, from the json; 0: not said
    float relief = 0.0f;        // metres from the height image's darkest to its brightest; 0: not said
    std::string described_by;   // the json the sizes came from, "" if none
    std::vector<std::string> notes; // what was left out and why, for whoever asked
};

// Reads `folder` (and the folders in it: some sets keep their images one down). Paths come back
// as the folder was given, with forward slashes. An error (no such folder, no colour image in it)
// comes back in `error`, and the scan empty.
GroundScan read_ground_scan(const std::string& folder, std::string& error);

// The part of read_ground_scan that needs no disk: which of `files` (paths) is which channel.
GroundScan sort_scan_files(const std::vector<std::string>& files);

// "2x2 m", "0.092 m", "9.2 cm", "92 mm", "2": a length in metres (of a pair, the first), 0 if `text` has none.
float scan_metres(std::string_view text);

// The sizes a scan's json gives: {metres a repeat covers, metres of height}, 0 where not said.
struct ScanSizes {
    float tiling = 0.0f;
    float relief = 0.0f;
};
ScanSizes scan_sizes(std::string_view json_text);

} // namespace giant::editor
