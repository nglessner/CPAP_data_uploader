"""P4-D • passive travel tray. Millimetres. Run with Python 3.12 and CadQuery 2.8.
Origin is below the nominal machine centre at the deck underside, +Y rear, +X reservoir, +Z up.
Three print meshes are inert gauges. All other solids are visualization only.
"""
from pathlib import Path
from dataclasses import dataclass

import cadquery as cq
from cadquery import exporters

HERE = Path(__file__).resolve().parent
@dataclass(frozen=True)
class Study:
    full_span: float = 250
    wet_trim: float = 0      # shorten only the +X end, in millimetres
    depth: float = 148
    body: float = 16
    roof: float = 2.4
    floor: float = 2
    pad: float = 2.5
    recess: float = .5
    pad_dia: float = 18
    play: float = .65
    socket_thickness: float = 10   # Neil's max body measurement, excluding unknown boot
    socket_width: float = 18.9
    socket_length: float = 21.7
    boot_length: float = 9.3
    boot_diameter_trial: float = 8
    shell_projection: float = 8.5
    lip_rise: float = 5.5       # trial above deck, lower skirt location unknown
    lip_run: float = 100
    lip_gap: float = 1.5        # to the centred nominal rectangular box only
    lip_wall: float = 3
    dry_limit: float = -26    # provisional plane dry of the hose cuff in the proxy
    measured_hose_shadow: tuple|None = None
    dry_skirt_outline: tuple|None = None
    # None of these inputs can be inferred from the published machine box.
    foot_polygons: tuple|None = None
    underside_openings: tuple|None = None
    inlet_pose: tuple|None = None
    hose_filter_sweeps: tuple|None = None
    loaded_bag_cell: tuple|None = None
    actual_tail_bend: float|None = None
    actual_foil_outline: tuple|None = None

P=Study()
W,D,H=P.full_span-P.wet_trim,P.depth,P.body
Y=D/2
Z=H-P.roof
F=P.floor
G=P.play
PAD=P.pad-P.recess
assert 0<=P.wet_trim<=5 and 245<=W<=250 and 146<=D<=152 and H>=15.6 and Z-F>=P.socket_thickness+.6
assert G>=.25 and F>=2 and P.roof>=2
# Standard coordinates refer to the passive fixture, never to AS11 feet.
posts=[(x,y) for x in (-102,-35) for y in (-52,-26,33)]
front=Y-10 # inner plane of service fascia
cx=-60.5
tx=-40
lip_inside=-259.4/2-P.lip_gap
lip_outside=lip_inside-P.lip_wall
# The dry reference, pad holes, bay and service apertures do not move with trim.
wet_edge=lip_outside+W
centre_x=lip_outside+W/2
feet=[(x,t*(Y-20)) for x in (-120,96) for t in [-1,1]]
assert 1.5<=P.lip_rise<=6 and 50<=P.lip_run<=104 and P.lip_gap>0
assert wet_edge-96 >= P.pad_dia/2+.4+3.3+1
# Rear apertures, viewed from the back. A new board layout is assumed.
openings=[(-98,15.8,4.0,7.6,1.0),(-80,14,7.4,8,2.0),
          (cx,16.4,7.0,7.8,1.05),(tx,10,5.8,7.6,1.2)]

def box(x,y,z,w,d,h,r=0):
    s=cq.Workplane('XY').box(w,d,h,centered=(True,True,False))
    if r: s=s.edges('|Z').fillet(r)
    return s.translate((x,y,z))

def cyl(x,y,z,r,h):
    return cq.Workplane('XY').circle(r).extrude(h).translate((x,y,z))

def port(x,y,z,w,d,h,r):
    return cq.Workplane('XY').box(w,d,h).edges('|Y').fillet(r).translate((x,y,z))

def bay(g,z,h):
    # Single opening extends through rear. The cassette drops straight down.
    return box(-68.5,(Y-69)/2,z,81-2*g,Y+51-2*g,h,6-g).union(
        box(-68.5,Y-9,z,81-3*g,22,h))

def deck():
    a=box(centre_x,0,0,W,D,H,19).edges('<Z').chamfer(3.3).edges('>Z').chamfer(1.35)
    # Integral, rounded, open-ended dry lip. Print right side up.
    rail=cq.Workplane('XY').box(P.lip_wall,P.lip_run,P.lip_rise+2,
            centered=(True,True,False)).edges('|X and >Z').fillet(P.lip_rise*.9)
    rail=rail.edges('|Z').fillet(1.15).translate((lip_inside-P.lip_wall/2,0,H-2))
    a=a.union(rail)
    a=a.cut(bay(0,-1,Z+1))
    for x,y in posts:
        a=a.union(cyl(x,y,F,5.6,Z-F+.1))
    for x,y in feet:
        a=a.cut(cyl(x,y,-1,P.pad_dia/2+.4,1+P.recess))
    # Support the underside during printing. Stiffeners remain
    # clear of dummy components during straight insertion of the cassette.
    for yy in (-26,30):
        a=a.union(box(-68.5,yy,5.5,82,2.6,Z-5.4).cut(box(-66,yy,4,45,4,6.5)))
    a=a.union(box(-68.5,1,11.8,2.6,58,Z-11.7))
    # Downturned brow and capillary break ahead of the recessed fascia.
    a=a.union(box(-68.5,Y-1.2,Z-1.45,82,2.4,1.55))
    for xx in [-89,-49,-30]:
        a=a.union(box(xx,Y-2.9,Z-3.5,3,5.8,3.6))
    # Roof stops behind socket and T-head leave a clear insertion axis
    # with the cassette out. The boot exits BETWEEN the split stops.
    for side in [-1,1]:
        a=a.union(box(cx+side*7.4,front-P.socket_length-2*G-1.3,4,4,2.6,Z-3.9))
    a=a.union(box(tx,front-15.3,4,13,2.8,Z-3.9))
    # Wet zone stays plastic only. Broad open flutes underneath, tops unbroken.
    # Blind ends stop well outside the dry bay. No undercut in print direction.
    for y in [-32,-16,0,16,32]:
        a=a.cut(box(58,y,-1,148,14,12.6,6.9))
    # Dry finger recess. Leave the wet edge simple so the cutback
    # never moves a lip, fixing or pad. Reproduce the bevel at the new end.
    a=a.cut(box(lip_outside,0,-1,17,67,6.6,8.4))
    for x,y in posts:
        a=a.cut(cyl(x,y,F-.1,1.1,8.9))
    return a.clean()

def cassette():
    a=bay(G,0,F).cut(box(0,front+10,-1,300,14,F+2))
    a=a.edges('>Z').chamfer(.4)
    # Rear wall with through gauges. Two tiny rails either side guide the loose T-tab.
    a=a.union(box(-68.5,front+1.5,F-.5,81-3*G,3,Z-G-F+.5))
    for x,w,h,z,r in openings:
        a=a.cut(port(x,front+1.5,z,w,9,h,r))
    for x,y in posts:
        a=a.cut(cyl(x,y,-1,1.65,5)).cut(cq.Solid.makeCone(3.3,1.65,1.65,cq.Vector(x,y,0)))
    # Stand-off gauges for an inert 60 x 45 blank and a low header substitute.
    for x in (-92,-45):
        for y in (-13,20):
            a=a.union(cyl(x,y,F-.2,2.6,3.2))
    # Separate rear I/O blank. Its support positions are illustrative.
    for x in (-101,-78):
        a=a.union(cyl(x,54,F-.2,2.6,3.2))
    # Locating fence for a removable adhesive film stand-in.
    fence=box(-68.5,-39,F-.2,67,21,1.45,4).cut(box(-68.5,-39,F-.5,63.4,17.4,3,2.7))
    for x,y in posts:
        fence=fence.cut(cyl(x,y,1,6.8,4))
    a=a.union(fence)
    # Inlet shelf and pull shelf. Slide blanks along +Y before closing.
    a=a.union(box(cx,front-11,F-.2,P.socket_width,22,1))
    a=a.union(box(tx,front-6.6,F-.2,15.8,13.2,3.8))
    for side in [-1,1]:
        a=a.union(box(cx+side*(P.socket_width/2+G+1.1),front-11,F-.2,2.2,22,8.2))

        a=a.union(box(tx+side*6,front-3.8,F-.2,4,7.8,10.2))
    # Stub retaining lips against lateral movement at the T-head.
    for side in [-1,1]:
        a=a.union(box(tx+side*9.3,front-7,F-.2,2,14,10.2))
    return a.clean()

def dummy():
    # Flush T-gauge slides through the back from inside. No plug or conductors.
    return box(tx,front-10.4,5.6,15,4,6,1.5).union(
        box(tx,front-.5,5.6,7,19,4,2.8)).clean()

def flat_foot_set():
    return cq.Compound.makeCompound([cyl(x,y,-PAD,P.pad_dia/2,P.pad).val() for x,y in feet])

def solid(s):
    return s.val() if isinstance(s,cq.Workplane) else s

def parts():
    return {'deck':deck(),'cassette':cassette(),'pull':dummy()}

def proxies():
    # Static envelopes only. Clearances do not validate a PCB, cable, retention or seal.
    sy=front-G
    yield 'feet',flat_foot_set()
    yield 'blank',box(-68.5,3.5,5,60,45,1.6,2)
    yield 'io_blank',box(-90,55.6,5,32,16,1.6,1.5)
    yield 'chip',box(-73,4,6.6,18,19.2,3.3,1)
    yield 'coil',box(-54,9,6.6,6,6,4.5,.8)
    yield 'wire_zone',box(-91,3,6.6,6,25,5,1)
    yield 'foil',box(-68.5,-39,F,62,16,.8,2)
    yield 'socket',box(cx,sy-P.socket_length/2,7.8-P.socket_thickness/2,
                       P.socket_width,P.socket_length,P.socket_thickness,1.2)
    yield 'boot',cq.Workplane('XZ').center(cx,7.8).circle(P.boot_diameter_trial/2).extrude(P.boot_length).translate((0,sy-P.socket_length,0))
    yield 'nose',port(cx,sy+P.shell_projection/2,7.8,15.2,P.shell_projection,5.8,1.1)
    yield 'card',port(-98,front+1.5,7.6,13.2,3.5,1.55,.45)
    yield 'usb',port(-80,front+1.5,8,9.6,3.5,3.3,1.5)
    yield 'screws',cq.Compound.makeCompound([cq.Solid.makeCone(2.9,1.3,1.6,cq.Vector(x,y,.12)) for x,y in posts])
    yield 'body_box',box(0,0,H,259.4,138.5,94.5)

def save(obj,path):
    exporters.export(solid(obj),str(path),tolerance=.03,angularTolerance=.11)

def build(dst):
    dst.mkdir(exist_ok=True,parents=True)
    (dst/'dry-limit.txt').write_text(str(P.dry_limit))
    meshes=HERE/'mockup'
    meshes.mkdir(exist_ok=True)
    objects=parts()
    for name,obj in {**objects,**dict(proxies())}.items():
        assert solid(obj).isValid(),name
        save(obj,dst/(name+'.stl'))
    for name,obj in objects.items():
        if name=='deck': obj=obj.translate((-centre_x,0,0))
        if name=='pull': obj=obj.translate((-tx,-front,-5.6))
        save(obj,meshes/(name+'.stl'))
        save(obj,meshes/(name+'.step'))

if __name__=='__main__':
    import sys
    build(Path(sys.argv[1]))
