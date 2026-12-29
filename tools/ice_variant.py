import sys
f='editor/src/road_meshes.cpp'; s=open(f,encoding='utf-8').read()
def r(a,b):
    global s
    assert s.count(a)==1,(a,s.count(a)); s=s.replace(a,b)
def body(sig,new):
    """Replaces a function's (or lambda's) braces by `new`."""
    global s
    i=s.index(sig); i=s.index('{',i+len(sig)-1); d=0; j=i
    while True:
        d+=(s[j]=='{')-(s[j]=='}')
        j+=1
        if d==0: break
    s=s[:i]+new+s[j:]
def local():
    global s
    a=s.index("    struct Near {\n        u32 road = 0, at = 0;"); b=s.index("    };\n",a)+7; near=s[a:b]; s=s[:a]+s[b:]
    a=s.index("    struct Row {\n"); b=s.index("    };\n",a)+7; row=s[a:b]; s=s[:a]+s[b:]
    i=s.index("std::vector<RoadStrip> RoadMeshes::strips_of("); s=s[:i]+"namespace {\n"+near+row+"} // namespace\n\n"+s[i:]
v={
'base':lambda:None,
'no_strips_of':lambda:body("std::vector<RoadStrip> RoadMeshes::strips_of(","{ (void)terrain; (void)cell; (void)run; return {}; }"),
'no_take':lambda:body("void RoadMeshes::take_made() ","{}"),
'no_strips':lambda:body("std::vector<RoadStrip> RoadMeshes::strips(","{ (void)terrain; (void)cell; return {}; }"),
'no_cut':lambda:body("if (last && joined != last_joined) ","{}"),
'no_about':lambda:body("    std::vector<Near> about;\n    ","{}"),
'no_on':lambda:body("const auto on_another = [&](double x, double z, double along, double width) ","{ (void)x; (void)z; (void)along; (void)width; return false; }"),
'no_add':lambda:body("const auto add_row = [&](const Row& r, u32 i, bool road_end, std::array<bool, 2> joined_sides) ","{ (void)r; (void)i; (void)road_end; (void)joined_sides; return true; }"),
'no_between':lambda:body("const auto between = [](const Row& a, const Row& b, double t) ","{ (void)b; (void)t; return a; }"),
'no_clear':lambda:body("const auto clear_ground = [&]","{}") if "const auto clear_ground = [&]" in s else None,
'no_close':lambda:body("const auto close = [&] ","{}"),
'local':local,
}
v[sys.argv[1]]()
open(f,'w',encoding='utf-8',newline='\n').write(s)
