// The asset browser's pictures beyond models and images (editor redesign,
// piece 5): sounds' waves, HDR, EXR and DDS files, an asset's own picture
// (set_asset_picture) and a world's snapshot.
#include "../src/asset_files.h"
#include "../src/asset_thumbnails.h"
#include "../src/editor_commands.h"

#include "giant_test.h"

#include "giant/audio/sounds.h"
#include "giant/core/png.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/texture/texture.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const char* what) {
    const fs::path dir = fs::temp_directory_path() / ("giant_asset_pictures_" + std::string(what) + "_" + std::to_string(std::random_device{}()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write(const fs::path& file, std::string_view bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void write(const fs::path& file, const std::vector<u8>& bytes) {
    write(file, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

// A `w` x `h` PNG of one colour.
std::string png_of(u32 w, u32 h, u8 r, u8 g, u8 b) {
    std::vector<u8> rgba;
    for (u32 i = 0; i < w * h; ++i) rgba.insert(rgba.end(), {r, g, b, 255});
    return encode_png_rgba(w, h, rgba);
}

const u8* texel(const Thumbnail& t, u32 x, u32 y) { return &t.rgba[(static_cast<usize>(y) * t.side + x) * 4]; }

// The rows of column x a wave picture lights.
u32 lit_rows(const Thumbnail& t, u32 x) {
    u32 n = 0;
    for (u32 y = 0; y < t.side; ++y) n += texel(t, x, y)[3] > 0 ? 1u : 0u;
    return n;
}

struct InFolder {
    fs::path was = fs::current_path();
    fs::path dir;
    AssetScanner scanner{default_asset_types()};
    AssetImporter importer;
    ai::CommandRegistry commands;
    EditorState state;
    explicit InFolder(const char* what) : dir(fresh_dir(what)) {
        fs::current_path(dir);
        state.assets = &scanner;
        state.importer = &importer;
        register_scene_commands(commands, state);
        register_asset_commands(commands, state);
        register_asset_file_commands(commands, state);
    }
    ~InFolder() {
        importer.finish();
        scanner.finish();
        fs::current_path(was);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // An asset as list_assets reports it (null: not listed).
    Json listed(const std::string& path) {
        if (!run("rescan_assets", {{"wait", true}}).ok) return nullptr;
        const ai::CommandResult r = run("list_assets", {{"limit", 5000}});
        for (const Json& a : r.value["assets"]) {
            if (a["path"] == path) return a;
        }
        return nullptr;
    }
    const AssetEntry* entry(const std::string& path) {
        for (const AssetEntry& e : scanner.index().entries) {
            if (e.path == path) return &e;
        }
        return nullptr;
    }
};

} // namespace

GIANT_TEST("asset pictures: a sound is drawn as its wave, loud parts tall, silence a flat line, junk as nothing") {
    std::vector<float> samples(48000);
    for (usize i = 0; i < samples.size(); ++i) {
        const float level = i < samples.size() / 2 ? 0.5f : 0.05f;
        samples[i] = level * std::sin(static_cast<float>(i) * 0.05f);
    }
    const Thumbnail t = draw_waveform(samples, 128);
    GIANT_CHECK(t.side == 128 && t.rgba.size() == 128u * 128u * 4u);
    // The loud half fills nine tenths of the height (its peak scaled there); the quiet half a tenth of that.
    GIANT_CHECK(lit_rows(t, 30) > 100 && lit_rows(t, 30) < 120);
    GIANT_CHECK(lit_rows(t, 100) >= 8 && lit_rows(t, 100) < 16);
    // Margins left and right; the loudness core brighter than the peaks round it.
    GIANT_CHECK(lit_rows(t, 0) == 0 && lit_rows(t, 127) == 0);
    GIANT_CHECK(texel(t, 30, 64)[3] > texel(t, 30, 12)[3]);
    // Silence, nothing, and samples not numbers: one flat line through the middle.
    std::vector<float> junk(1000, std::nanf(""));
    junk[10] = INFINITY;
    for (const std::vector<float>& flat : {std::vector<float>(5000, 0.0f), std::vector<float>{}, junk}) {
        const Thumbnail line = draw_waveform(flat, 128);
        GIANT_CHECK(lit_rows(line, 64) >= 1 && lit_rows(line, 64) <= 2 && texel(line, 64, 63)[3] + texel(line, 64, 64)[3] > 0);
    }
    GIANT_CHECK(draw_waveform(samples, 4).rgba.size() == 64); // (too small to draw: clear)
    // From a WAV file: the same picture as from its samples.
    const fs::path dir = fresh_dir("wave");
    const std::vector<u8> wav = audio::encode_wav(samples, 1);
    write(dir / "hum.wav", wav);
    std::string error;
    const std::optional<Thumbnail> from_file = sound_thumbnail(dir / "hum.wav", error);
    GIANT_CHECK(from_file && from_file->side == k_thumbnail_side && lit_rows(*from_file, 30) > 100);
    write(dir / "bad.wav", std::string("RIFF not a wave"));
    GIANT_CHECK(!sound_thumbnail(dir / "bad.wav", error) && !error.empty());
    GIANT_CHECK(!sound_thumbnail(dir / "missing.wav", error));
    fs::remove_all(dir);
}

GIANT_TEST("asset pictures: HDR files are tone mapped, DDS files read as their texels, on tiles") {
    const fs::path dir = fresh_dir("hdr");
    // 2 x 1 Radiance: dim grey and bright orange.
    std::string hdr = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
    hdr += std::string("\x80\x80\x80\x7f", 4) + std::string("\x80\x40\x10\x84", 4);
    write(dir / "sky.hdr", hdr);
    std::string error;
    const std::optional<Thumbnail> sky = hdr_thumbnail(dir / "sky.hdr", error);
    GIANT_CHECK(sky && sky->side == k_thumbnail_side);
    if (sky) {
        const u8* left = texel(*sky, 20, 64);
        const u8* right = texel(*sky, 100, 64);
        GIANT_CHECK(left[3] == 255 && right[3] == 255);
        GIANT_CHECK(left[0] == left[1] && left[1] == left[2] && right[0] > right[1] && right[1] > right[2] && right[0] > left[0]);
        GIANT_CHECK(texel(*sky, 64, 5)[3] == 0); // (2:1, shape kept: clear above)
    }
    write(dir / "junk.exr", std::string("\x76\x2f\x31\x01junk", 8));
    GIANT_CHECK(!hdr_thumbnail(dir / "junk.exr", error) && !error.empty());
    // A DDS (plain BGRA, 2 x 2: red, green, blue, white) is a texture's picture.
    std::vector<u8> dds(128, 0);
    const auto put = [&](usize at, u32 v) {
        for (u32 i = 0; i < 4; ++i) dds[at + i] = static_cast<u8>(v >> (i * 8));
    };
    std::memcpy(dds.data(), "DDS ", 4);
    put(4, 124);
    put(12, 2);
    put(16, 2);
    put(76, 32);
    put(80, 0x41);
    put(88, 32);
    put(92, 0x00ff0000);
    put(96, 0x0000ff00);
    put(100, 0x000000ff);
    put(104, 0xff000000);
    for (const u32 bgra : {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu}) {
        for (u32 i = 0; i < 4; ++i) dds.push_back(static_cast<u8>(bgra >> (i * 8)));
    }
    write(dir / "tiles.dds", dds);
    const std::optional<Thumbnail> tiles = texture_thumbnail(dir / "tiles.dds", error);
    GIANT_CHECK(tiles && texel(*tiles, 10, 10)[0] == 255 && texel(*tiles, 10, 10)[1] == 0 && texel(*tiles, 120, 10)[1] == 255 &&
                texel(*tiles, 10, 120)[2] == 255 && texel(*tiles, 120, 120)[0] == 255 && texel(*tiles, 120, 120)[2] == 255);
    // The asset list knows them: .dds a texture, .hdr and .exr HDR images.
    const AssetTypes types = default_asset_types();
    GIANT_CHECK(types.for_file("a.DDS") && types.all()[*types.for_file("a.DDS")].name == "texture");
    GIANT_CHECK(types.for_file("a.exr") && types.all()[*types.for_file("a.exr")].name == "hdr");
    GIANT_CHECK(types.for_file("a.hdr") && types.all()[*types.for_file("a.hdr")].name == "hdr");
    fs::remove_all(dir);
}

GIANT_TEST("asset pictures: a picture beside an asset, or in a world's folder, is its tile's and never an asset itself") {
    InFolder f("own");
    write(f.dir / "scripts" / "door.cs", std::string("class Door {}"));
    write(f.dir / "scripts" / "door.cs.picture.png", png_of(4, 4, 255, 0, 0));
    write(f.dir / "scripts" / "lonely.picture.png", png_of(4, 4, 0, 0, 255)); // (no asset of that name: a texture itself)
    write(f.dir / "worlds" / "valley" / "world.json", std::string("{}"));
    write(f.dir / "worlds" / "valley" / "snapshot.png", png_of(8, 4, 0, 255, 0));
    Json door = f.listed("scripts/door.cs");
    GIANT_CHECK(door.is_object() && door["picture"] == "own");
    GIANT_CHECK(f.listed("scripts/door.cs.picture.png").is_null() && f.listed("scripts/lonely.picture.png")["type"] == "texture");
    Json valley = f.listed("worlds/valley");
    GIANT_CHECK(valley.is_object() && valley["type"] == "world" && valley["picture"] == "snapshot");
    // A world's own picture wins over its snapshot.
    write(f.dir / "worlds" / "valley" / "picture.png", png_of(4, 4, 255, 255, 0));
    valley = f.listed("worlds/valley");
    GIANT_CHECK(valley.is_object() && valley["picture"] == "own");

    // Its tile shows that picture (a script has no maker of its own), made as an image is.
    Thumbnails thumbnails(nullptr, {});
    const fs::path root = f.scanner.index().root;
    const AssetEntry* e = f.entry("scripts/door.cs");
    GIANT_CHECK(e != nullptr && e->picture == AssetPicture::beside && asset_picture_file(root, *e) == root / "scripts" / "door.cs.picture.png");
    const AssetEntry* w = f.entry("worlds/valley");
    GIANT_CHECK(w != nullptr && w->picture == AssetPicture::own && asset_picture_file(root, *w) == root / "worlds" / "valley" / "picture.png");
    if (e != nullptr && w != nullptr) {
        (void)thumbnails.get(root, *e, "script");
        (void)thumbnails.get(root, *w, "world");
        thumbnails.finish();
        const Thumbnail* shown = thumbnails.picture(root, *e);
        GIANT_CHECK(shown != nullptr && texel(*shown, 64, 64)[0] == 255 && texel(*shown, 64, 64)[2] == 0);
        const Thumbnail* world_shown = thumbnails.picture(root, *w);
        GIANT_CHECK(world_shown != nullptr && texel(*world_shown, 64, 64)[1] == 255);
        // A new picture (another time) is another thumbnail; none at all is the asset's own again.
        AssetEntry newer = *e;
        newer.picture_modified += 5;
        GIANT_CHECK(Thumbnails::key(root, newer) != Thumbnails::key(root, *e));
        AssetEntry plain = *e;
        plain.picture = AssetPicture::none;
        plain.picture_modified = 0;
        GIANT_CHECK(Thumbnails::key(root, plain) != Thumbnails::key(root, *e));
        GIANT_CHECK(thumbnails.get(root, plain, "script").texture == 0 && thumbnails.picture(root, plain) == nullptr);
    }
}

GIANT_TEST("asset pictures: set_asset_picture from a file, cleared, undone, moved with a rename; a world's goes in its folder") {
    InFolder f("set");
    write(f.dir / "scripts" / "door.cs", std::string("class Door {}"));
    write(f.dir / "art" / "wide.png", png_of(64, 16, 10, 200, 30));
    write(f.dir / "worlds" / "valley" / "world.json", std::string("{}"));
    const fs::path picture = f.dir / "scripts" / "door.cs.picture.png";
    ai::CommandResult r = f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"from", "art/wide.png"}});
    GIANT_CHECK(r.ok && r.value["picture"] == "scripts/door.cs.picture.png" && fs::is_regular_file(picture));
    {
        // Fitted into 256 x 256, its shape kept (clear above and below).
        const std::optional<std::vector<u8>> bytes = read_binary_file(picture);
        texture::Image image;
        std::string error;
        GIANT_CHECK(bytes && texture::decode_image(*bytes, image, error) && image.width == k_asset_picture_side && image.height == k_asset_picture_side);
        if (image.width == k_asset_picture_side) {
            GIANT_CHECK(image.rgba[(128u * 256u + 128u) * 4 + 1] == 200 && image.rgba[(10u * 256u + 128u) * 4 + 3] == 0);
        }
    }
    GIANT_CHECK(f.listed("scripts/door.cs")["picture"] == "own");
    GIANT_CHECK(f.run("undo").ok && !fs::exists(picture) && !f.listed("scripts/door.cs").contains("picture"));
    GIANT_CHECK(f.run("redo").ok && fs::exists(picture));
    // Another picture over it, undone: the first one back.
    write(f.dir / "art" / "red.png", png_of(4, 4, 255, 0, 0));
    const std::optional<std::vector<u8>> first = read_binary_file(picture);
    GIANT_CHECK(f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"from", path_to_utf8(f.dir / "art" / "red.png")}}).ok);
    GIANT_CHECK(read_binary_file(picture) != first);
    GIANT_CHECK(f.run("undo").ok && read_binary_file(picture) == first);
    // Cleared, undone.
    GIANT_CHECK(f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"clear", true}}).ok && !fs::exists(picture));
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"clear", true}}).ok); // (none to take away)
    GIANT_CHECK(f.run("undo").ok && read_binary_file(picture) == first);
    // Renamed: its picture goes with it, and back with the undo.
    GIANT_CHECK(f.run("rename_asset", {{"path", "scripts/door.cs"}, {"to", "scripts/gate.cs"}}).ok);
    GIANT_CHECK(!fs::exists(picture) && fs::exists(f.dir / "scripts" / "gate.cs.picture.png"));
    GIANT_CHECK(f.listed("scripts/gate.cs")["picture"] == "own");
    GIANT_CHECK(f.run("undo").ok && fs::exists(picture) && !fs::exists(f.dir / "scripts" / "gate.cs.picture.png"));
    // A world's goes in its folder.
    r = f.run("set_asset_picture", {{"path", "worlds/valley"}, {"from", "art/red.png"}});
    GIANT_CHECK(r.ok && r.value["picture"] == "worlds/valley/picture.png" && fs::exists(f.dir / "worlds" / "valley" / "picture.png"));
    // Refused: no window here to take the view from; a plain folder; one of from, view and clear only; a
    // file that is no picture; not there; outside the working folder; the editor's own files.
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"view", true}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "art"}, {"from", "art/red.png"}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"from", "art/red.png"}, {"clear", true}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/door.cs"}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/door.cs"}, {"from", "scripts/door.cs"}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "scripts/none.cs"}, {"from", "art/red.png"}}).ok);
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "../out.cs"}, {"from", "art/red.png"}}).ok);
    write(f.dir / "giant_assets.json", std::string("{}"));
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "giant_assets.json"}, {"from", "art/red.png"}}).ok);
    // A change of case only takes its picture along; a picture left at the new name with no asset gives way.
    GIANT_CHECK(f.run("rename_asset", {{"path", "scripts/door.cs"}, {"to", "scripts/Door.cs"}}).ok);
    GIANT_CHECK(fs::exists(f.dir / "scripts" / "Door.cs.picture.png") && f.listed("scripts/Door.cs")["picture"] == "own");
    write(f.dir / "scripts" / "hatch.cs.picture.png", png_of(2, 2, 1, 2, 3)); // (stale: no hatch.cs)
    GIANT_CHECK(f.listed("scripts/hatch.cs.picture.png").is_object()); // (no asset of that name: listed as a picture)
    const std::optional<std::vector<u8>> mine = read_binary_file(f.dir / "scripts" / "Door.cs.picture.png");
    GIANT_CHECK(f.run("rename_asset", {{"path", "scripts/Door.cs"}, {"to", "scripts/hatch.cs"}}).ok);
    GIANT_CHECK(read_binary_file(f.dir / "scripts" / "hatch.cs.picture.png") == mine && !fs::exists(f.dir / "scripts" / "Door.cs.picture.png"));
    GIANT_CHECK(f.listed("scripts/hatch.cs")["picture"] == "own" && f.listed("scripts/hatch.cs.picture.png").is_null());
    // Named in another case than the file's: the picture is named after the file as it is.
    GIANT_CHECK(f.run("rescan_assets", {{"wait", true}}).ok);
    r = f.run("set_asset_picture", {{"path", "scripts/HATCH.cs"}, {"from", "art/red.png"}});
    GIANT_CHECK(r.ok && r.value["picture"] == "scripts/hatch.cs.picture.png");
    // The editor's own files, in any case.
    GIANT_CHECK(!f.run("set_asset_picture", {{"path", "Giant_Assets.json"}, {"from", "art/red.png"}}).ok);
    // Tiles or a list, and the tiles' size, are view state set by a command (the panel's buttons and Ctrl+wheel run it).
    r = f.run("show_assets", {{"tiles", false}, {"tile_size", 8.0}});
    GIANT_CHECK(r.ok && r.value["tiles"] == false && r.value["tile_size"] == 8.0 && !f.state.asset_view.tiles);
    GIANT_CHECK(!f.run("show_assets", {{"tile_size", 40.0}}).ok && !f.run("show_assets", {{"tile_size", 1.0}}).ok);
    GIANT_CHECK(f.state.asset_view.tile_size == 8.0f);
    // A world's snapshot: none without a window, nor over a picture of its own.
    GIANT_CHECK(!write_world_snapshot(f.state, f.dir / "worlds" / "valley").empty());
    fs::remove(f.dir / "worlds" / "valley" / "picture.png");
    GIANT_CHECK(write_world_snapshot(f.state, f.dir / "worlds" / "valley").find("no view") != std::string::npos);
    GIANT_CHECK(!fs::exists(f.dir / "worlds" / "valley" / "snapshot.png"));
}
