"""OLD: the package's own shaders. NEW: voxel_gi.slang and resolve.slang as they lie here."""
SPECS = [("resolve.slang", "cs_bounce", "compute", "resolve_bounce_cs")]
VARIANTS = {"OLD": ([], "cave_light_probe.py"), "NEW": ([], "cave_light_probe.py"), "NEW_TUNNEL": ([], "tunnel_light_probe.py"), "NEW_PLACES": ([], "places.py")}
