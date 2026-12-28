"""Build and check default passive gauges. Needs OpenSCAD, trimesh, numpy, manifold3d.
Run with --build to regenerate STLs, --parts DIR also exports display meshes.
"""
from pathlib import Path
from itertools import combinations
import argparse
import subprocess
import tempfile

import numpy as np
import trimesh as tm

root = Path(__file__).resolve().parent
source = root / 'dock.scad'
files = root / 'mockup'
args = argparse.ArgumentParser(description=__doc__)
args.add_argument('--build', action='store_true')
args.add_argument('--parts', type=Path)
opts = args.parse_args()


def export(path, part, document=source, extra=(), rejected=False):
    result = subprocess.run(['openscad', '-o', path, '-D', f'part="{part}"',
                             *extra, document], capture_output=True, text=True)
    if rejected:
        assert 'ERROR: Assertion' in result.stderr and result.returncode, result.stderr
        return
    assert not result.returncode and 'WARNING' not in result.stderr, result.stderr
    mesh = tm.load_mesh(path)
    assert mesh.is_volume and mesh.volume > 0 and mesh.is_watertight, path
    return mesh


sizes = dict(hood=[74,48,29.6], deck=[68,42,6.2], clamp=[48,26,10.8], cover=[48,26,2.4],
             plate=[130,101,29.6])
pod = dict(shell='translate([0,0,seat]) hood()', baseplate='translate([0,0,pad_h]) deck()',
           feet='pads()', loops='straps()', gauge='board()', antenna='foil()', spacers='spacers()')
coupon = dict(jaw='clamp()', lid='translate([0,0,floor_t+channel_h]) cover()', tail='test_tail()',
              belts='for(x=[-12,12]) strap(x,coupon_w-1.6,floor_t+channel_h+cap_t,0,band_t)')


def assembly(group, size, destination):
    solids = {}
    for name, code in group.items():
        wrapper = destination / 'display.scad'
        wrapper.write_text(f'include <{source}>\n{code};\n')
        solids[name] = export(destination / f'{name}.stl', 'library', wrapper)
    wrapper.unlink()
    whole = tm.util.concatenate(list(solids.values()))
    print('Envelope', np.round(whole.extents, 3))
    assert np.allclose(whole.extents, size, atol=.002)
    overlaps = {}
    for a,b in combinations(solids, 2):
        intersect = tm.boolean.intersection([solids[a], solids[b]], engine='manifold')
        if abs(intersect.volume) > .001:
            overlaps[a,b] = float(intersect.volume)
    assert not overlaps, overlaps
    print(len(list(combinations(solids, 2))), 'pairs checked, none above 0.001 mm³')


with tempfile.TemporaryDirectory() as folder:
    temp = Path(folder)
    dest = opts.parts or temp
    dest.mkdir(exist_ok=True, parents=True)
    volumes = {}
    for name, size in sizes.items():
        path = files / (name + '.stl')
        mesh = export(path if opts.build else temp/path.name, name)
        if not opts.build:
            saved = tm.load_mesh(path)
            assert saved.is_volume and saved.body_count == mesh.body_count
            assert np.allclose(saved.bounds, mesh.bounds)
            assert len(saved.faces) == len(mesh.faces) and abs(saved.volume-mesh.volume)<.001
            for a,b in [(saved, mesh), (mesh, saved)]:
                assert abs(tm.boolean.difference([a,b],engine="manifold").volume)<.001, name
        assert np.allclose(mesh.extents, size, atol=.001) and abs(mesh.bounds[0,2]) < .001
        assert mesh.body_count == (4 if name == 'plate' else 1)
        if name != 'plate':
            volumes[name] = mesh.volume
        else:
            assert abs(mesh.volume - sum(volumes.values())) < .01
        print(f'{name:7s} {mesh.body_count} bodies, {mesh.volume:8.2f} mm³, {len(mesh.faces)} triangles')
    assembly(pod, [74,48.8,35.4], dest)
    assembly(dict(**pod, tab="tug_tab()"), [196,48.8,35.4], dest)
    assembly(coupon, [160,26.8,13.8], dest)
    export(temp/'unknown.stl', 'sled_study', rejected=True)
    export(temp/'near.stl', 'room', extra=['-D','trial_gap=99'], rejected=True)
    print('Unknown sled and sub-100 mm body gap both rejected')
