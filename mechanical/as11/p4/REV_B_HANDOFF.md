# P4-D mechanical baseline for Rev B

Use [plate.py](plate.py), the [underside](views/underside.jpg), the
[rear routing view](views/straight-back.jpg) and the
[P4-D study](../../../docs/superpowers/specs/2026-12-28-as11-p4d-dry-side.html)
as the starting point. Earlier studies and review records explain the
alternatives. P4-D captures the intended shape and workflow. All printed
geometry represents **passive fit gauges**. No physical fit, electrical
interface or use with a therapy device has been validated.

## Preserve

- One low deck with an integral shallow locating lip at the dry end.
  Keep the machine level on its own feet. No clamp or separate locator.
  Trim only the reservoir end if needed, after mapping the feet.
- Keep the entire electrical assembly dry of the hose, including leads,
  connectors and antenna. The wet side stays plastic. Use the measured
  hose sweep and drip path to set the boundary. The current −26 mm plane
  is provisional, with +X toward the reservoir.
- From the hose toward the dry end, place the short strain-relieved machine
  lead, horizontal supply inlet, programming USB and microSD along the rear.
  Keep the two power leads from crossing. Try an internal antenna first.
- No extra nightly setup or second supply. Keep data locally through Wi-Fi
  outages. Check actual stock, especially buttons, before selecting new
  parts. Track new purchases separately from the complete BOM.

## Recheck before committing to a board outline

The nominal deck is 250 × 148 × 16 mm with 18 mm lift including pads.
There is 11.6 mm of local internal height. Use the [cassette solid](mockup/cassette.step)
for the irregular outline and account for walls, bosses, harness bends and
assembly access. The board and foil blocks are illustrative.

If the layout needs more room, explore a rounded extension between the
dry-side pads, roughly 12 × 76 mm in the preliminary study. It is **not**
in the saved solids. Recheck pad pockets, grip recess, structure and insertion
before using it. Do not grow toward the hose.

Verify the real parts against the cable measurements. A two-conductor
donor lead cannot be assumed to carry CAN. Keep power headroom, faults,
RF separation and adjacent equipment guidance as independent open gates.
An integrated radio does not meet the cited 100 mm separation guidance.
No live hookup, fabrication release or therapy use is authorized by this study.
