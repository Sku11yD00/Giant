"""See run_cone75.py."""
SPECS = [['resolve.slang', 'cs_bounce', 'compute', 'resolve_bounce_cs'], ['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
Q = ['EXE', '--muted', '--background']
H = ['hip', ['hip_probe.py'] + Q]
VARIANTS = {'OLD': ([], [H]), 'RIM': ([], [H]), 'RIM45': ([], [H])}
