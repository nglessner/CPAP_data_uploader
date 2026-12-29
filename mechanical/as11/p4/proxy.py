"""Original styling proxy only. Nothing in this file defines a fit surface."""
from plate import cq, box, port, cyl, save
from pathlib import Path
import sys
out=Path(sys.argv[1])/'proxy'
out.mkdir(exist_ok=True)
def add(name,s):
    save(s,out/(name+'.stl'))

def profile(a,b,inset=0,bottom=20,top=109,r=4):
    # extrude a rounded trapezoid across X
    shape=[(-69.25+inset+.26*(bottom-20),bottom),(69.25-inset,bottom),
           (69.25-inset,top),(-69.25+inset+.26*(top-20),top)]
    obj=cq.Workplane('YZ').polyline(shape).close().extrude(b-a).translate((a,0,0))
    return obj.edges('|X and >Z').fillet(25).edges('|X and <Z').fillet(8).edges('not |X').fillet(r)
add('plinth',box(-18,0,16,202,112,8,18).edges('<Z').fillet(2))
add('shell',profile(-129.7,77))
add('tub',profile(76,129.7,2,23,106,5))
add('join',profile(75,78,1,24,108,1))
add('band',box(102,1.2,51,54.7,133.7,5.5,6).edges('not |Z').fillet(1))
add('gasket',box(102,1.2,49.6,54.3,133.3,1.5,6))
add('nosecap',box(124,1,47,11.3,77,13,4).edges('not |Z').fillet(1.5))
add('tab',box(94,6,103,36,52,4,6).edges('>Z').fillet(1.5))
# Dark control surface wraps around the same shoulder as the reference silhouette.
wrap=profile(-128.8,32,-.47,20.1,109.47,5)
clip=box(-49,-39,37,158,202,100).edges('|Y and <Z').fillet(19)
add('face',wrap.intersect(clip))
def tilted(w,h,d,y,r):
    return port(-50,y,68,w,d,h,r).rotate((0,y,68),(1,y,68),-14.574)
add('glass',tilted(85,48,2.5,-57.16,6))
add('display',tilted(73,37,.5,-58.50,3))
add('keywell',box(-49,11,109,84,29,1,12))
add('button',cyl(-49,11,109.9,11,0.6))
add('ring',cyl(-49,11,110.47,8.7,.04).cut(cyl(-49,11,110.44,8.2,.1)))
add('switch',box(-49,11,110.49,4.7,4.7,.03,.5))
