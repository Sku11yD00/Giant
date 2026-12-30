"""REF45: the old shader with 45 cones a voxel (the truth to compare with). SPE and OLDB: lamp off, carried lamp, giant past windows."""
SPECS = [['voxel_light.slang', 'cs_clear', 'compute', 'light_clear_cs'], ['voxel_light.slang', 'cs_light', 'compute', 'light_voxels_cs']]
VARIANTS = {'REF45': ([], [['house', ['blotch2_probe.py', 'EXE', '--muted', '--background']]]), 'SPE': ([], [['smear', ['smear_probe.py', 'EXE', '--muted', '--background']]]), 'OLDB': ([], [['smear', ['smear_probe.py', 'EXE', '--muted', '--background']]])}
