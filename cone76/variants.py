"""See run_cone76.py."""
SPECS = [['resolve.slang', 'cs_bounce', 'compute', 'resolve_bounce_cs'], ['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
Q = ['EXE', '--muted', '--background']
P, E, D, W = ['patch', ['patch_probe.py'] + Q], ['even', ['even_probe.py'] + Q], ['dim', ['dim_probe.py'] + Q], ['woodcost', ['wood_cost_probe.py', 'EXE', 'MAPLE']]
S = ['smear', ['smear_probe.py'] + Q]
VARIANTS = {'ST': ([], [E, D, W, P]), 'RF': ([], [D])}
