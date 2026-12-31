"""See run_cone66.py."""
SPECS = [['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
Q = ['EXE', '--muted', '--background']
P, E, D, W = ['patch', ['patch_probe.py'] + Q], ['even', ['even_probe.py'] + Q], ['dim', ['dim_probe.py'] + Q], ['woodcost', ['wood_cost_probe.py', 'EXE', 'MAPLE']]
VARIANTS = {'OLDB': ([], [P]), 'LAST': ([], [P]), 'REF': ([], [P]), 'LATA': ([], [P, E, D, W]), 'LATB': ([], [P, E])}
