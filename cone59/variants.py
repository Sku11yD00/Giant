"""SPG: SPF with the sets along the surface and a second look for a slope's neighbours."""
SPECS = [['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
VARIANTS = {'SPG': ([], [['house', ['blotch2_probe.py', 'EXE', '--muted', '--background']], ['woodcost', ['wood_cost_probe.py', 'EXE', 'MAPLE']], ['sealed', ['tunnel_light_probe.py', 'EXE', '--muted']], ['smear', ['smear_probe.py', 'EXE', '--muted', '--background']]])}
