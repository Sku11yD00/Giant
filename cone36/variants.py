"""Blotchy bounce light in a house of thin walls: is it too few cones, or light through the walls?"""
SPECS = [("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
MANY = ("voxel_gi.slang", "static const uint k_cones = 5;", "static const uint k_cones = 20;")
OPAQUE = ("voxel_gi.slang", "const float stopped = min(through, max(most_stopped(met.a, depth) - a, 0.0));", "const float stopped = 1.0 - a;")
P = "blotch2_probe.py"
VARIANTS = {"OLD": ([], P), "MANY": ([MANY], P), "OPAQUE": ([OPAQUE], P), "BOTH": ([MANY, OPAQUE], P)}
