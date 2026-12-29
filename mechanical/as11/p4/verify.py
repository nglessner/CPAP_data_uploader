"""Run after plate.py. Dimensions refer to default P4 solids, not patient equipment."""
import itertools, sys
from pathlib import Path
import numpy as np
import cadquery as cq
import trimesh as tm
from plate import HERE, P, feet, posts, Z, F, H, Y, PAD, tx, lip_inside, lip_outside, W, centre_x, wet_edge

src=Path(sys.argv[1])
solids={path.stem:tm.load_mesh(path) for path in src.glob('*.stl')}
issues=[]
for key,size in dict(deck=(W,148,H+P.lip_rise),cassette=(79.7,126.35,12.95),pull=(15,21.4,6)).items():
    path=HERE/'mockup'/key
    s=cq.importers.importStep(str(path)+'.step').val()
    m=tm.load_mesh(str(path)+'.stl')
    print(key, np.round(m.extents,3), 'mm,', len(m.faces),'faces,',round(m.volume/1000,2),'cm³ solid')
    assert s.isValid() and len(s.Solids())==1 and m.is_volume and m.is_watertight and m.body_count==1
    assert abs(s.Volume()/m.volume-1)<.001
    assert abs(m.bounds[0,2])<.001 and np.allclose(m.extents,size,atol=.005)
    if key=='deck': m.apply_translation([centre_x,0,0])
    if key=='pull': m.apply_translation([tx,Y-10,5.6])
    for a,b in [(m,solids[key]),(solids[key],m)]:
        assert abs(tm.boolean.difference([a,b],engine='manifold').volume)<.05
for k,m in solids.items():
    assert m.is_volume and m.is_watertight,k
pairs=list(itertools.combinations(solids,2))
for a,b in pairs:
    overlap=tm.boolean.intersection([solids[a],solids[b]],engine='manifold')
    if abs(overlap.volume)>.001: issues.append((a,b,round(overlap.volume,4)))
print(len(pairs),'pair tests | overlaps above 0.001 mm³', issues)
assert not issues
print('Pad plane to top',H+PAD,'mm | roof',P.roof,'mm | screw head ground gap',round(PAD+.12,2),'mm')
print('Pocket for parts',Z-F,'mm | horizontal socket reserve',round(Z-F-P.socket_thickness,2),'mm')
# Check assembly positions as well as the final display. Only rigid gauges.
assert abs(solids['body_box'].bounds[0,0]-lip_inside-P.lip_gap)<.001
print('Lip rise',P.lip_rise,'mm | nominal gap',P.lip_gap,'mm | tray span',W,'mm')
for k,m in solids.items():
    if k!='body_box':
        assert np.all(m.bounds[1,:2]<=[wet_edge+.001,Y+.001]),k
        assert np.all(m.bounds[0,:2]>=[lip_outside-.001,-Y-.001]),k

def test_move(names,fixed,vectors,yaw=0):
    a=tm.util.concatenate([solids[k] for k in names])
    b=tm.util.concatenate([solids[k] for k in fixed])
    if yaw: a.apply_transform(tm.transformations.rotation_matrix(np.deg2rad(yaw),[0,0,1],[-68.5,4,0]))
    for delta in vectors:
        result=a.copy().apply_translation(delta).intersection(b)
        assert abs(result.volume)<.001,(names,delta,result.volume,result.bounds)
    print('+'.join(names),len(vectors),'sampled positions clear')

test_move(['socket','nose','boot'],['cassette'],[(0,-i/2,0) for i in range(21)])
test_move(['pull'],['cassette'],[(0,-i/2,0) for i in range(25)])
mobile=sorted(k for k in solids if k not in ('body_box','deck','feet','screws'))
for key in mobile+['screws']:
    edge=solids[key].bounds[1,0]
    assert edge<=P.dry_limit,(key,edge)
print('Hose exclusion plane',P.dry_limit,'mm | wetmost point of cassette and gauges',max(solids[k].bounds[1,0] for k in mobile),'mm')
test_move(mobile,['deck'],[(x,y,-z) for x,y in [(0,0),*itertools.product([-.3,.3],repeat=2)] for z in [0,.5,1,2,4,6,8,10,12,14]])
print('No service gauge projects past rear. No real tail, connector or device tested.')
for angle in (-.5,.5):
    print('Centred insertion yaw',angle,'degrees')
    test_move(mobile,['deck'],[(0,0,-z) for z in [0,.5,1,2,4,6,8,10,12,14]],angle)

# Measure the actual lip mesh above the bearing surface, including its gap.
deck=solids['deck']
fence=deck.vertices[deck.vertices[:,2]>H+.001]
assert len(fence) and abs(fence[:,0].max()-lip_inside)<.001
assert abs(fence[:,2].max()-H-P.lip_rise)<.001
print('Wet trim',P.wet_trim,'mm | wet end to pad recess',round(wet_edge-max(x for x,y in feet)-P.pad_dia/2-.4,2),'mm')
