"""Illustrative cable routing only. Run in Blender after proxy.py, same arguments as render.py.
Rear landmarks follow US AirSense 11 guide pp. 4-6. All coordinates above the
deck, plugs, curvature and lead lengths are artistic estimates, never fit inputs.
"""
from pathlib import Path
import sys, os
from math import pi, sin, cos, exp
sys.path.insert(0,str(Path(__file__).resolve().parent))
from render import bpy, Vector, mat, view, objs, s, out, parts

s.cycles.samples=int(os.environ.get('P4_SAMPLES','72'))
if os.environ.get('P4_DRAFT'):
    import render
    render.out=parts
    s.render.resolution_percentage=55

def surface(o,color,rounding=0):
    o.data.materials.append(mat(color,.4))
    if rounding:
        bevel=o.modifiers.new("Moulded edges","BEVEL")
        bevel.width=rounding
        bevel.segments=5
        bevel.harden_normals=True
    return o

def block(pos,dim,r,c):
    bpy.ops.mesh.primitive_cube_add(size=1,location=pos)
    o=bpy.context.object
    o.dimensions=dim
    bpy.ops.object.transform_apply(location=False,rotation=False,scale=True)
    return surface(o,c,r)

def sweep(name,points,radii,color,steps=40):
    # Parallel transport along a centreline, allowing oval moulded cuffs.
    pts=list(map(Vector,points))
    u=Vector((1,0,0))
    verts=[]
    faces=[]
    for i,p in enumerate(pts):
        t=(pts[min(i+1,len(pts)-1)]-pts[max(0,i-1)]).normalized()
        u=(u-u.dot(t)*t).normalized()
        v=t.cross(u)
        r=radii[i]
        a,b=r if isinstance(r,tuple) else (r,r)
        for j in range(steps):
            theta=2*pi*j/steps
            verts.append(tuple(p+a*cos(theta)*u+b*sin(theta)*v))
            if i:
                k=i*steps+j
                h=i*steps+(j+1)%steps
                faces.append((k-steps,h-steps,h,k))
    faces.extend([tuple(reversed(range(steps))),tuple(range(len(verts)-steps,len(verts)))])
    data=bpy.data.meshes.new(name)
    data.from_pydata(verts,[],faces)
    data.update()
    o=bpy.data.objects.new(name,data)
    bpy.context.collection.objects.link(o)
    for p in data.polygons:
        p.use_smooth=len(p.vertices)==4
    return surface(o,color)

def sleeve(x,z,profile,c):
    return sweep('Cuff',[(x,y,z) for y,r in profile],[r for y,r in profile],c,64)

def path(segments,subdiv=80):
    pts=[]
    for seg in segments:
        a,b,c,d=map(Vector,seg)
        for i in range(subdiv):
            t=i/subdiv
            pts.append(a*(1-t)**3+3*b*t*(1-t)**2+3*c*t*t*(1-t)+d*t**3)
    return pts+[d]

ink='232936'
rubber='252933'
light='e8e9ed'
rim='919eac'
orange='ee6424'
# Approximate rear shell, hatch and unmarked label recess. No patient/device IDs.
block((-26,69.37,49.7),(196,.35,.65),.15,'8a93a1')
block((34,69.61,36.7),(78,1.0,21),.46,'bec6cb')
block((34,70.06,36.7),(76,.36,19.6),.16,'ebedef')
block((-15,69.48,36.8),(16,.7,20),.32,'b8c0c8')
block((-15,69.88,36.8),(15,.4,19.2),.18,'e8e9eb')
block((-129.57,9,83),(1.2,37,29),.56,'798594')
block((-130.12,9,83),(.7,36,28),.32,'e3e7ed')
block((-130.54,9,88),(.21,24,3.8),.1,'939ca8')
# Air filter cover and louvres.
block((-82.5,69.62,36.0),(65,1.25,26.5),.61,'646e7b')
block((-82.5,70.14,36.2),(63.6,1.45,25.2),.7,'d6dce2')
block((-94,70.9,46.7),(22,1.1,3.2),.54,'abb4be')
for row in range(4):
    for col in range(8):
        x=-109.5+col*7.72
        z=27.3+row*4.18
        block((x,70.97,z),(6.63,.38,2.7),.18,'374353')
        block((x,71.23,z+1.16),(6.9,.93,1),.44,'f0f1f2')
# Rear outlet, soft cuff, release pads and continuous ribbed hose.
hose_start=set(bpy.data.objects)
hx,hz=-3,70
sleeve(hx,hz,[(68,20),(69.8,20),(70,19.7),(70.3,17)],'9aa5b1')
sleeve(hx,hz,[(70,17),(73,17),(73.3,16),(78,16)],'555f6b')
sleeve(hx,hz,[(73,15.5),(73.6,16),(76,16.7),(84,16.7),(89,16.4),
              (95,15.5),(100,14),(105,12.2),(108,12),(109,11.3)],'a9b4be')
sleeve(hx,hz,[(76,16.8),(77.1,16.8)],'828d9c')
sleeve(hx,hz,[(105.6,12.35),(107.2,12.35)],'788695')
block((hx,88,hz+15),(16,26,4.3),2.1,'dee1e6')
for dy in range(3):
    block((hx,92+dy*2,hz+17.2),(10,1,.6),.29,'b3bdc8')
for sign in [-1,1]:
    block((hx+sign*15.65,88,hz),(2.9,17,12),1.44,'8995a3')
    for y in [84,87,90]:
        block((hx+sign*17.08,y,hz),(.76,1.3,7),.37,'c3cbd0')
hose=path([[(hx,107,hz),(hx,163,hz),(49,181,77),(102,200,85)],
           [(102,200,85),(155,219,93),(252,224,116),(360,233,142)]],780)
dist=0
radii=[]
for i,p in enumerate(hose):
    if i: dist+=(hose[i-1]-p).length
    radii.append(9.1+1.42*exp(2.5*(cos(2*pi*dist/4.7)-1)))
sweep('Corrugated tubing',hose,radii,'8696a7',56)
# Machine-side socket and straight vertical plug, estimates only.
hose_parts=set(bpy.data.objects)-hose_start
px,pz=-34,36
sleeve(px,pz,[(68,(8,12)),(70,(8,12)),(70.7,(7.7,11.7))],'808793')
sleeve(px,pz,[(70.6,(7,11)),(72,(7,11))],'1e2530')
cable_start=set(bpy.data.objects)
def plug(x,z,y,vertical):
    def oval(w,h): return (h,w) if vertical else (w,h)
    sleeve(x,z,[(y,oval(9,5)),(y+1,oval(9.5,5.4)),(y+3,oval(9.55,5.5)),
                (y+14,oval(9.35,5.4)),(y+18,oval(8.6,5.2)),(y+22,oval(6.1,4.65)),
                (y+23,oval(4.8,4.2)),(y+24,3.95)],rubber)
    sleeve(x,z,[(y+2,oval(9.7,5.65)),(y+3,oval(9.7,5.65))],'454a54')
    sleeve(x,z,[(y+23,4),(y+24,4.1),(y+32,3.55),(y+32.4,3.45)],'343946')
    for n in range(4):
        r=4.18-n*.128
        sleeve(x,z,[(y+24.4+n*1.85,r),(y+25.2+n*1.85,r)],'202630')
plug(px,pz,72,True)
plug(-60.5,7.8,72,False)
# Plate strain relief at exact P4-D exit centre. Its T gauge is hidden for this view.
sleeve(-40,7.6,[(65.8,2.65),(74,2.65),(74.3,3.5),(76.2,3.5),(87,3.05),(87.5,2.8)],'343b46')
for y in [78,80,82,84]:
    sleeve(-40,7.6,[(y,3.55),(y+.86,3.55)],'1f2936')
# Semicircle in the plane of the two straight tails, assumed relaxed.
loop=[(-40,87,7.6),(-40,104,7.6)]
radius=(3**2+14.2**2)**.5
loop.extend((-37-3*cos(pi*i/100),111+radius*sin(pi*i/100),21.8-14.2*cos(pi*i/100)) for i in range(101))
loop.append((-34,104,36))
jumper=sweep('Illustrative power and CAN jumper',loop,[2.63]*len(loop),orange)
lead=path([[(-60.5,104,7.8),(-60.5,140,7.8),(-71,164,.65),(-115,178,.65)],
           [(-115,178,.65),(-159,192,.65),(-195,201,.65),(-335,234,.65)]])
sweep('Incoming supply',lead,[2.6]*len(lead),rubber)
# Separate the entire hose projection from all added electrical meshes.
# Include strain reliefs, both mated plugs and the full displayed cable runs.
dry_limit=float((parts/'dry-limit.txt').read_text())
def lateral(group):
    return [v.co.x for o in group for v in o.data.vertices]
hose_edge=min(lateral(hose_parts))
cable_edge=max(lateral(set(bpy.data.objects)-cable_start))
assert cable_edge < dry_limit < hose_edge, (cable_edge,dry_limit,hose_edge)
print(f'P4-D rear model X (mm): cable max {cable_edge:.2f}, boundary {dry_limit:.2f}, hose min {hose_edge:.2f}')
state={k:0 for k in objs if k not in ('pull','mouth')}
view('return-loop',(140,411,96),(-55,96,37),199,(1720,910),state)
view('straight-back',(0,460,95),(0,60,51),305,(1840,935),state)
jumper.data.materials[0]=mat('303744')
view('connected',(-208,480,174),(-6,21,48),352,(1920,1130),state)
