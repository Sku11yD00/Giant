"""The fix as it is in the engine's own files (copied here): the whole tunnel probe."""
SPECS = [("resolve.slang", "cs_bounce", "compute", "resolve_bounce_cs"), ("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
VARIANTS = {"SEALED": ([], "tunnel_light_probe.py"), "NEW": ([], "places.py"), "OLD": ([], "places.py")}
