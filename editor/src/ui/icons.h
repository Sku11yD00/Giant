// Icons for the editor's buttons, tabs and lists: glyphs of Lucide's icon font
// (lucide-static 1.96.0, ISC; third_party/README.md), merged into each of the
// editor's fonts (imgui_layer.cpp), so an icon is text: "ICON  Label" in any
// widget, at the size and colour of the text round it. One line per icon:
// another icon is its name and code point from lucide-static's
// font/codepoints.json (tests/test_theme.cpp checks each is in the font).
#pragma once

#include "giant/core/types.h"

#include <array>
#include <string_view>

namespace giant::editor::icons {

inline constexpr const char mouse_pointer_2[] = "\xee\x87\x83"; // mouse-pointer-2, U+E1C3
inline constexpr const char move[] = "\xee\x84\xa1"; // move, U+E121
inline constexpr const char rotate_cw[] = "\xee\x85\x89"; // rotate-cw, U+E149
inline constexpr const char scale_3d[] = "\xee\x8b\xab"; // scale-3d, U+E2EB
inline constexpr const char play[] = "\xee\x84\xbc"; // play, U+E13C
inline constexpr const char square[] = "\xee\x85\xa7"; // square, U+E167
inline constexpr const char pause[] = "\xee\x84\xae"; // pause, U+E12E
inline constexpr const char step_forward[] = "\xee\x8f\xaa"; // step-forward, U+E3EA
inline constexpr const char undo_2[] = "\xee\x8a\xa1"; // undo-2, U+E2A1
inline constexpr const char redo_2[] = "\xee\x8a\xa0"; // redo-2, U+E2A0
inline constexpr const char save[] = "\xee\x85\x8d"; // save, U+E14D
inline constexpr const char plus[] = "\xee\x84\xbd"; // plus, U+E13D
inline constexpr const char search[] = "\xee\x85\x91"; // search, U+E151
inline constexpr const char volume_2[] = "\xee\x86\xab"; // volume-2, U+E1AB
inline constexpr const char volume_x[] = "\xee\x86\xac"; // volume-x, U+E1AC
inline constexpr const char layers[] = "\xee\x94\xa9"; // layers, U+E529
inline constexpr const char sun[] = "\xee\x85\xb8"; // sun, U+E178
inline constexpr const char mountain[] = "\xee\x88\xb1"; // mountain, U+E231
inline constexpr const char trees[] = "\xee\x8b\xb5"; // trees, U+E2F5
inline constexpr const char droplet[] = "\xee\x82\xb4"; // droplet, U+E0B4
inline constexpr const char sparkles[] = "\xee\x90\x92"; // sparkles, U+E412
inline constexpr const char users[] = "\xee\x86\xa4"; // users, U+E1A4
inline constexpr const char folder[] = "\xee\x83\x97"; // folder, U+E0D7
inline constexpr const char folder_open[] = "\xee\x89\x87"; // folder-open, U+E247
inline constexpr const char message_square[] = "\xee\x84\x97"; // message-square, U+E117
inline constexpr const char terminal[] = "\xee\x86\x81"; // terminal, U+E181
inline constexpr const char user[] = "\xee\x86\x9f"; // user, U+E19F
inline constexpr const char box[] = "\xee\x81\xa1"; // box, U+E061
inline constexpr const char camera[] = "\xee\x81\xa4"; // camera, U+E064
inline constexpr const char eye[] = "\xee\x82\xba"; // eye, U+E0BA
inline constexpr const char eye_off[] = "\xee\x82\xbb"; // eye-off, U+E0BB
inline constexpr const char lock[] = "\xee\x84\x8b"; // lock, U+E10B
inline constexpr const char lock_open[] = "\xee\x84\x8c"; // lock-open, U+E10C
inline constexpr const char chevron_down[] = "\xee\x81\xad"; // chevron-down, U+E06D
inline constexpr const char chevron_right[] = "\xee\x81\xaf"; // chevron-right, U+E06F
inline constexpr const char ellipsis[] = "\xee\x82\xb6"; // ellipsis, U+E0B6
inline constexpr const char magnet[] = "\xee\x8a\xb5"; // magnet, U+E2B5
inline constexpr const char grid_3x3[] = "\xee\x83\xa9"; // grid-3x3, U+E0E9
inline constexpr const char star[] = "\xee\x85\xb6"; // star, U+E176
inline constexpr const char image[] = "\xee\x83\xb6"; // image, U+E0F6
inline constexpr const char music[] = "\xee\x84\xa2"; // music, U+E122
inline constexpr const char globe[] = "\xee\x83\xa8"; // globe, U+E0E8
inline constexpr const char file_code[] = "\xee\x83\x83"; // file-code, U+E0C3
inline constexpr const char file_json[] = "\xee\x8d\xab"; // file-json, U+E36B
inline constexpr const char file[] = "\xee\x83\x80"; // file, U+E0C0
inline constexpr const char settings[] = "\xee\x85\x94"; // settings, U+E154
inline constexpr const char layout_panel_left[] = "\xee\x91\xb0"; // layout-panel-left, U+E470
inline constexpr const char rotate_ccw[] = "\xee\x85\x88"; // rotate-ccw, U+E148
inline constexpr const char x[] = "\xee\x86\xb2"; // x, U+E1B2
inline constexpr const char check[] = "\xee\x81\xac"; // check, U+E06C
inline constexpr const char info[] = "\xee\x83\xb9"; // info, U+E0F9
inline constexpr const char triangle_alert[] = "\xee\x86\x93"; // triangle-alert, U+E193
inline constexpr const char circle_alert[] = "\xee\x81\xb7"; // circle-alert, U+E077
inline constexpr const char lightbulb[] = "\xee\x87\x82"; // lightbulb, U+E1C2
inline constexpr const char wind[] = "\xee\x86\xb0"; // wind, U+E1B0
inline constexpr const char cloud[] = "\xee\x82\x88"; // cloud, U+E088
inline constexpr const char atom[] = "\xee\x8f\x97"; // atom, U+E3D7
inline constexpr const char gauge[] = "\xee\x86\xbf"; // gauge, U+E1BF
inline constexpr const char history[] = "\xee\x87\xb5"; // history, U+E1F5
inline constexpr const char list[] = "\xee\x84\x86"; // list, U+E106
inline constexpr const char bug[] = "\xee\x88\x8c"; // bug, U+E20C
inline constexpr const char film[] = "\xee\x83\x90"; // film, U+E0D0
inline constexpr const char waypoints[] = "\xee\x95\x82"; // waypoints, U+E542
inline constexpr const char map[] = "\xee\x84\x90"; // map, U+E110
inline constexpr const char sliders_horizontal[] = "\xee\x8a\x9a"; // sliders-horizontal, U+E29A
inline constexpr const char clapperboard[] = "\xee\x8a\x9b"; // clapperboard, U+E29B
inline constexpr const char activity[] = "\xee\x80\xb8"; // activity, U+E038
inline constexpr const char house[] = "\xee\x83\xb5"; // house, U+E0F5
inline constexpr const char keyboard[] = "\xee\x8a\x84"; // keyboard, U+E284
inline constexpr const char circle_help[] = "\xee\x82\x82"; // circle-help, U+E082
inline constexpr const char maximize_2[] = "\xee\x84\x93"; // maximize-2, U+E113
inline constexpr const char monitor[] = "\xee\x84\x9d"; // monitor, U+E11D
inline constexpr const char palette[] = "\xee\x87\x9d"; // palette, U+E1DD
inline constexpr const char zap[] = "\xee\x86\xb4"; // zap, U+E1B4
inline constexpr const char hammer[] = "\xee\x83\xac"; // hammer, U+E0EC
inline constexpr const char flame[] = "\xee\x83\x92"; // flame, U+E0D2
inline constexpr const char audio_waveform[] = "\xee\x95\x9b"; // audio-waveform, U+E55B
inline constexpr const char copy[] = "\xee\x82\x9e"; // copy, U+E09E
inline constexpr const char trash_2[] = "\xee\x86\x8e"; // trash-2, U+E18E
inline constexpr const char pencil[] = "\xee\x87\xb9"; // pencil, U+E1F9
inline constexpr const char focus[] = "\xee\x8a\x9e"; // focus, U+E29E
inline constexpr const char crosshair[] = "\xee\x82\xac"; // crosshair, U+E0AC
inline constexpr const char hand[] = "\xee\x87\x97"; // hand, U+E1D7
inline constexpr const char footprints[] = "\xee\x8e\xb9"; // footprints, U+E3B9
inline constexpr const char tree_pine[] = "\xee\x8b\xb4"; // tree-pine, U+E2F4
inline constexpr const char waves[] = "\xee\x8a\x83"; // waves, U+E283
inline constexpr const char snowflake[] = "\xee\x85\xa5"; // snowflake, U+E165
inline constexpr const char bot[] = "\xee\x86\xbb"; // bot, U+E1BB
inline constexpr const char cuboid[] = "\xee\x94\xa4"; // cuboid, U+E524
inline constexpr const char package[] = "\xee\x84\xa9"; // package, U+E129
inline constexpr const char bone[] = "\xee\x8d\x98"; // bone, U+E358
inline constexpr const char shirt[] = "\xee\x87\x8a"; // shirt, U+E1CA
inline constexpr const char lamp[] = "\xee\x8b\x98"; // lamp, U+E2D8
inline constexpr const char route[] = "\xee\x94\xbe"; // route, U+E53E
inline constexpr const char circle[] = "\xee\x81\xb6"; // circle, U+E076
inline constexpr const char component[] = "\xee\x8a\xad"; // component, U+E2AD
inline constexpr const char spline[] = "\xee\x8e\x8b"; // spline, U+E38B
inline constexpr const char flask_conical[] = "\xee\x83\x95"; // flask-conical, U+E0D5
inline constexpr const char gamepad_2[] = "\xee\x83\x9f"; // gamepad-2, U+E0DF

// Every icon above with its code point (for the test, and for listing).
struct Entry {
    std::string_view name;
    u32 code;
};
inline constexpr std::array<Entry, 99> all{{
    {"mouse-pointer-2", 0xE1C3},
    {"move", 0xE121},
    {"rotate-cw", 0xE149},
    {"scale-3d", 0xE2EB},
    {"play", 0xE13C},
    {"square", 0xE167},
    {"pause", 0xE12E},
    {"step-forward", 0xE3EA},
    {"undo-2", 0xE2A1},
    {"redo-2", 0xE2A0},
    {"save", 0xE14D},
    {"plus", 0xE13D},
    {"search", 0xE151},
    {"volume-2", 0xE1AB},
    {"volume-x", 0xE1AC},
    {"layers", 0xE529},
    {"sun", 0xE178},
    {"mountain", 0xE231},
    {"trees", 0xE2F5},
    {"droplet", 0xE0B4},
    {"sparkles", 0xE412},
    {"users", 0xE1A4},
    {"folder", 0xE0D7},
    {"folder-open", 0xE247},
    {"message-square", 0xE117},
    {"terminal", 0xE181},
    {"user", 0xE19F},
    {"box", 0xE061},
    {"camera", 0xE064},
    {"eye", 0xE0BA},
    {"eye-off", 0xE0BB},
    {"lock", 0xE10B},
    {"lock-open", 0xE10C},
    {"chevron-down", 0xE06D},
    {"chevron-right", 0xE06F},
    {"ellipsis", 0xE0B6},
    {"magnet", 0xE2B5},
    {"grid-3x3", 0xE0E9},
    {"star", 0xE176},
    {"image", 0xE0F6},
    {"music", 0xE122},
    {"globe", 0xE0E8},
    {"file-code", 0xE0C3},
    {"file-json", 0xE36B},
    {"file", 0xE0C0},
    {"settings", 0xE154},
    {"layout-panel-left", 0xE470},
    {"rotate-ccw", 0xE148},
    {"x", 0xE1B2},
    {"check", 0xE06C},
    {"info", 0xE0F9},
    {"triangle-alert", 0xE193},
    {"circle-alert", 0xE077},
    {"lightbulb", 0xE1C2},
    {"wind", 0xE1B0},
    {"cloud", 0xE088},
    {"atom", 0xE3D7},
    {"gauge", 0xE1BF},
    {"history", 0xE1F5},
    {"list", 0xE106},
    {"bug", 0xE20C},
    {"film", 0xE0D0},
    {"waypoints", 0xE542},
    {"map", 0xE110},
    {"sliders-horizontal", 0xE29A},
    {"clapperboard", 0xE29B},
    {"activity", 0xE038},
    {"house", 0xE0F5},
    {"keyboard", 0xE284},
    {"circle-help", 0xE082},
    {"maximize-2", 0xE113},
    {"monitor", 0xE11D},
    {"palette", 0xE1DD},
    {"zap", 0xE1B4},
    {"flame", 0xE0D2},
    {"hammer", 0xE0EC},
    {"audio-waveform", 0xE55B},
    {"copy", 0xE09E},
    {"trash-2", 0xE18E},
    {"pencil", 0xE1F9},
    {"focus", 0xE29E},
    {"crosshair", 0xE0AC},
    {"hand", 0xE1D7},
    {"footprints", 0xE3B9},
    {"tree-pine", 0xE2F4},
    {"waves", 0xE283},
    {"snowflake", 0xE165},
    {"bot", 0xE1BB},
    {"cuboid", 0xE524},
    {"package", 0xE129},
    {"bone", 0xE358},
    {"shirt", 0xE1CA},
    {"lamp", 0xE2D8},
    {"route", 0xE53E},
    {"circle", 0xE076},
    {"component", 0xE2AD},
    {"spline", 0xE38B},
    {"flask-conical", 0xE0D5},
    {"gamepad-2", 0xE0DF},
}};
// The lowest and highest code points the font is asked for (its glyphs are loaded as drawn).
inline constexpr u32 first_code = 0xE038;
inline constexpr u32 last_code = 0xE8F5;

} // namespace giant::editor::icons
