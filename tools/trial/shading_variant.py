"""Trial only, never merged: switches parts of the main shading shader off, to time what each costs a pixel.
python tools/trial/shading_variant.py <name>: starts from the committed shaders each time."""
import subprocess, sys
R = "engine/render/shaders/resolve.slang"
L = "engine/render/shaders/lights.slang"
FILM = [(R, "    lobes.film = wet_line;", "    lobes.film = false;"),
        (R, "    if (g_mirror || !(eye.tear > 0.0)) {\n        return false;", "    if (true) {\n        return false;")]
EDGE = [(L, "    uint rows[12];", "    if (true) {\n        return min(hard, 4.0 * seen);\n    }\n    uint rows[12];")]
PEOPLE = FILM + [
    (R, "    if ((flags & k_material_skin) == 0u || look < 1u || look > e.skin_look_count) {", "    if (true) {"),
    (R, "    if ((s.flags & k_material_eye) == 0u || look < 1u || look > e.eye_look_count || dot(n, view) <= 0.0) {", "    if (true) {"),
    (R, "    if ((s.flags & k_material_hair_cards) == 0u || look < 1u || look > e.hair_card_look_count) {", "    if (true) {")]
DAY = FILM + EDGE + [
    (R, "    const bool turns = (material_flags &", "    const bool turns = false && (material_flags &"),
    (R, "!leaf && !lobes.hair, s.flat_faced);", "!leaf && !lobes.hair, false);"),
    (R, "[branch] if (bed.x > 0.0 &&", "if (false &&"),
    (R, "    if (!s.laid || s.material >= e.road_count || s.laid_section.x <= 0.0) {\n        return s;", "    if (true) {\n        return s;")]
WHAT = {"plain": [], "film": FILM, "edge": EDGE, "people": PEOPLE, "day": DAY}
subprocess.check_call(["git", "checkout", "--", R, L])
for path, old, new in WHAT[sys.argv[1]]:
    text = open(path, encoding="utf-8", newline="").read().replace("\r\n", "\n")
    assert text.count(old) >= 1, (path, old)
    assert text.count(old) == 1 or "road_count" in old, (path, old, text.count(old))
    open(path, "w", encoding="utf-8", newline="\n").write(text.replace(old, new, 1))
print("variant", sys.argv[1])
