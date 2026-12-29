"""Make the US Letter transfer check for the default deck. Requires reportlab."""
from reportlab.pdfgen.canvas import Canvas
from reportlab.lib.units import mm
from reportlab.lib.colors import HexColor
from plate import HERE,W,D
c=Canvas(str(HERE/'mockup'/'foot-map.pdf'),pagesize=(792,612),invariant=1)
c.setTitle('P4  /  Foot and opening transfer map  /  1 to 1')
c.translate(396,306)
c.scale(mm,mm)
ink='#19334c'
def label(x,y,t,size=3.4,bold=False):
    c.setFillColor(HexColor(ink))
    c.setFont('Helvetica-Bold' if bold else 'Helvetica',size)
    c.drawCentredString(x,y,t)
c.setLineWidth(.12)
c.setStrokeColor(HexColor('#abc3cc'))
for x in range(-120,121,10): c.line(x,-70,x,70)
for y in range(-70,71,10): c.line(-120,y,120,y)
c.setStrokeColor(HexColor('#485e70'))
c.setLineWidth(.26)
c.line(-121,0,121,0)
c.line(0,-74,0,74)
c.roundRect(-W/2,-D/2,W,D,19)
c.setStrokeColor(HexColor('#008678'))
c.roundRect(-W/2+1.35,-D/2+1.35,W-2.7,D-2.7,17.65)
c.setDash(2,1)
c.setStrokeColor(HexColor('#c55219'))
c.rect(-129.7,-69.25,259.4,138.5)
c.setDash()
label(0,94,'P4    /    FOOT AND OPENING MAP                                      REAR   +Y                                      TUB SIDE   +X   >',4,True)
label(0,85,'Plan from above. Transfer measured outlines. Leave all openings clear. No factory foot positions assumed.')
label(0,79,'Dashed = published outer box     /     Navy = tray     /     Teal = limit of full-height surface     /     Grid = 10 mm')
label(0,-81,'FRONT      /      Print landscape US Letter, actual size. Reject scaling. Verify both axes against the grid.',3.5,True)
c.setStrokeColor(HexColor(ink))
c.line(-50,-90,50,-90)
for x in range(-50,51,10): c.line(x,-92,x,-88)
label(0,-97,'100 mm check',3)
c.showPage()
c.save()
