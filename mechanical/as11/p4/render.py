"""blender -b -t 14 -P render.py -- /absolute/path/to/parts"""
from pathlib import Path
import os, sys, bpy
from mathutils import Vector
parts=Path(sys.argv[-1])
out=Path(__file__).resolve().parent/'views'
out.mkdir(exist_ok=True)
bpy.ops.wm.read_factory_settings(use_empty=True)
s=bpy.context.scene
s.render.engine='CYCLES'
s.cycles.samples=int(os.environ.get('P4_SAMPLES','64'))
s.cycles.use_denoising=True
s.render.resolution_percentage=100
if os.environ.get('P4_DRAFT'):
    out=parts
    s.render.resolution_percentage=55
s.view_settings.view_transform='AgX'
s.view_settings.look='AgX - Medium High Contrast'
s.world=bpy.data.worlds.new('Studio')
s.world.use_nodes=True
s.world.node_tree.nodes.get("Background").inputs["Color"].default_value=(.58,.66,.78,1)
s.world.node_tree.nodes.get("Background").inputs["Strength"].default_value=.68
def mat(c,rough=.4,metal=0):
    m=bpy.data.materials.new(c)
    m.use_nodes=True
    bs=m.node_tree.nodes.get("Principled BSDF").inputs
    bs['Base Color'].default_value=tuple((int(c[i:i+2],16)/255)**2.2 for i in (0,2,4))+(1,)
    bs['Roughness'].default_value=rough
    bs['Metallic'].default_value=metal
    return m
def aim(o,pt): o.rotation_euler=(Vector(pt)-o.location).to_track_quat('-Z','Y').to_euler()
def light(pos,power,size):
    bpy.ops.object.light_add(type='AREA',location=pos)
    o=bpy.context.object
    o.data.energy=power
    o.data.shape='DISK'
    o.data.size=size
    aim(o,(0,0,16))
    return o
light((-265,-195,323),1160000,240)
light((190,105,275),1050000,225)
light((-60,330,95),505000,180)
grazing=light((20,50,-205),1320000,240)
bpy.ops.object.camera_add()
cam=bpy.context.object
s.camera=cam
cam.data.type='ORTHO'
cam.data.clip_end=2200
bpy.ops.mesh.primitive_plane_add(size=3000,location=(0,0,-2.025))
floor=bpy.context.object
floor.data.materials.append(mat('d2dade'))
colors=dict(deck='243b50',cassette='177e82',feet='232832',pull='fd7032',screws='afb4b7',
            blank='26544f',io_blank='26544f',chip='313b43',coil='929e9d',wire_zone='e5be82',foil='eda93c',
            socket='202b38',boot='343d47',nose='abb5bd',card='222634',usb='d1d6d5')
proxy=dict(shell='e5e6e7',plinth='313a44',join='99a4b3',tub='acbdcc',band='d8e1ea',gasket='677f91',
           nosecap='d0dbe2',tab='edefef',face='232832',glass='151a23',display='1c2735',
           button='343b44',ring='bcc6ce',switch='ced7db',keywell='1d2128')
objs={}
def finish(k,o,c,b):
    objs[k]=o
    o.data.materials.append(mat(c,.16 if k in ['display','glass','tub','nose','usb'] else .39,.64 if k in ['usb','nose','screws','foil'] else 0))
    if b:
        edge=o.modifiers.new('Edge','BEVEL')
        edge.width=b
        edge.segments=3
        edge.harden_normals=True
for n,c in {**colors,**proxy}.items():
    bpy.ops.wm.stl_import(filepath=str((parts/'proxy' if n in proxy else parts)/(n+'.stl')))
    finish(n,bpy.context.object,c,0 if n in proxy else .14)
    if n in ["tub","shell","face","join"]:
        bpy.ops.object.shade_smooth_by_angle(angle=.36)
# Simple shaded insets show gauge faces. No electrical contacts modelled.
for n,xyz,dims,c,b in [('mouth',(-60.5,71.86,7.8),(13.9,.18,4.8),'121d29',.08),
                       ('usbwell',(-80,67.27,8),(8.5,.12,2.5),'141c22',.05),
                       ('tongue',(-80,67.35,8),(5.9,.1,.6),'76838b',.03)]:
    bpy.ops.mesh.primitive_cube_add(size=1,location=xyz)
    o=bpy.context.object
    o.dimensions=dims
    bpy.ops.object.transform_apply(location=False,rotation=False,scale=True)
    finish(n,o,c,b)
base={n:o.location.z for n,o in objs.items()}
def view(name,pos,target,scale,dims,state,ground=-2.02):
    floor.hide_render=ground is None
    grazing.hide_render=ground is not None
    floor.location.z=ground or 0
    for n,o in objs.items():
        o.hide_render=n not in state
        o.location.z=base[n]+state.get(n,0)
    cam.location=pos
    aim(cam,target)
    cam.data.ortho_scale=scale
    s.render.resolution_x,s.render.resolution_y=dims
    s.render.filepath=str(parts/(name+'.png'))
    bpy.ops.render.render(write_still=True)
    s.render.image_settings.file_format="JPEG"
    s.render.image_settings.quality=94
    bpy.data.images["Render Result"].save_render(str(out/(name+".jpg")))
    s.render.image_settings.file_format="PNG"
closed={k:0 for k in objs if k not in proxy}
openbay={k:0 for k in closed if k not in ['deck','feet','screws']}
if __name__=='__main__':
    view('plate',(190,410,215),(-8,0,8),344,(1680,985),closed)
    view('scale',(-243,-435,207),(-4,0,52),353,(1680,1080),{k:0 for k in objs})
    view('cassette',(82,-200,207),(-68.5,4,5),182,(1400,1050),openbay,-.05)
    view('rear',(-55,330,39),(-68.5,66,8),126,(1680,530),closed)
    view('underside',(105,405,-363),(0,0,8),314,(1580,902),closed,None)
    view('exploded',(-155,406,226),(0,1,67),324,(1480,1250),
         dict({k:30 for k in openbay},cassette=0,deck=105,feet=78,screws=-21),-24)
    view('locator',(-330,340,240),(-93,0,10),173,(1460,862),closed)
