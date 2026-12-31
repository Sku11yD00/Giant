"""RAW of cone62 with next door held closer: 2 and 1.5 times this brick's own gathers."""
SPECS = [['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
VARIANTS = {'RAW20': ([], [['even', ['even_probe.py', 'EXE', '--muted', '--background']], ['dim', ['dim_probe.py', 'EXE', '--muted', '--background']]]), 'RAW15': ([], [['even', ['even_probe.py', 'EXE', '--muted', '--background']], ['dim', ['dim_probe.py', 'EXE', '--muted', '--background']]])}
