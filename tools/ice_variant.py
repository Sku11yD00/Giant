import sys
f='editor/src/road_meshes.cpp'; s=open(f,encoding='utf-8').read()
def r(a,b):
    global s
    assert s.count(a)==1,a; s=s.replace(a,b)
def slots(): r("void RoadMeshes::take_made() {\n    for (Slot& slot : m_slots) {","void RoadMeshes::take_made() {\n    for (usize n = 0; n < m_slots.size(); ++n) {\n        Slot& slot = m_slots[n];")
def strips(): r("        for (RoadStrip& one : strips_of(terrain, cell, run)) out.push_back(std::move(one));\n","        std::vector<RoadStrip> made = strips_of(terrain, cell, run);\n        for (RoadStrip& one : made) out.push_back(std::move(one));\n")
def ternary(): r("                    (edge_joined(between(*last, *here, mid), side) == was ? lo : hi) = mid;\n","                    if (edge_joined(between(*last, *here, mid), side) == was) lo = mid; else hi = mid;\n")
def pair(): r("for (const usize e : {usize{0}, usize{1}}) {","for (usize e = 0; e < 2; ++e) {")
def mix2():
    global s
    r("        const auto mix = [t](double u, double v) { return u + (v - u) * t; };\n","")
    import re
    r("Row o{mix(a.x, b.x), mix(a.z, b.z), mix(a.sx * a.half, b.sx * b.half), mix(a.sz * a.half, b.sz * b.half), 0.0, mix(a.along, b.along)};",
      "const double u = 1.0 - t;\n        Row o{a.x * u + b.x * t, a.z * u + b.z * t, a.sx * a.half * u + b.sx * b.half * t, a.sz * a.half * u + b.sz * b.half * t, 0.0, a.along * u + b.along * t};")
def rest():
    r("            const bool joined = edge_point ? joined_sides[c == 0 ? 0 : 1]\n                                           : road_end && on_another(row_at[c][0], row_at[c][1], r.along, 2.0 * r.half);\n",
      "            bool joined = false;\n            if (edge_point) joined = joined_sides[c == 0 ? 0 : 1]; else joined = road_end && on_another(row_at[c][0], row_at[c][1], r.along, 2.0 * r.half);\n")
def braces():
    r("if (!about.empty()) joined = {edge_joined(*here, -1.0), edge_joined(*here, 1.0)};","if (!about.empty()) {\n            joined[0] = edge_joined(*here, -1.0);\n            joined[1] = edge_joined(*here, 1.0);\n        }")
    r("                if (!add_row(cut, as, false, {edge_joined(cut, -1.0), edge_joined(cut, 1.0)})) close();","                std::array<bool, 2> sides{};\n                sides[0] = edge_joined(cut, -1.0);\n                sides[1] = edge_joined(cut, 1.0);\n                if (!add_row(cut, as, false, sides)) close();")
v={'base':[],'slots':[slots],'strips':[strips],'ternary':[ternary],'pair':[pair],'mix':[mix2],'rest':[rest],'braces':[braces],'all':[slots,strips,ternary,pair,mix2,rest,braces]}
for g in v[sys.argv[1]]: g()
open(f,'w',encoding='utf-8',newline='\n').write(s)
