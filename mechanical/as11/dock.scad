// AirSense 11 travel study • P3 • mm. Inert fit gauges only.
// No sockets, machine supports, cable to the pod, or usable electronics.
// A part name selects a bed-oriented print. Other scenes are for inspection.
part = "assembly"; // [assembly,exploded,tug,room,room_tug,plate,hood,deck,clamp,cover,cord_test,sled_study]
$fn=64;
eps=.02;

// Published W,D,H with HumidAir 11. This box has NO local surface data.
as11=[259.4,138.5,94.5];
rf_min=100;                 // also applies to cables. No cable routes inferred.
trial_gap=140;              // nearest shell to body only, not a pass
bag_free_xyz=undef;         // measured padded space with cable coil and zipper shut
foot_contact_polygons=undef;// planar [x,y] outlines, front left origin, never guessed
underside_keepouts=undef;
port_grip_sweep=undef;
hose_filter_sd_tub_sweeps=undef;
cable_routes_xyz=undef;
payload_actual_xyz=undef;

// Independent shell and dry deck. Test dimensions, not a hardware prescription.
L=74; W=48; R=9; H=27; wall=2.6; roof=2.4; bevel=4;
pad_stock=4; pad_recess=.4; pad_h=pad_stock-pad_recess;
pad_d=9.5; pad_x=28; pad_y=15;
base=4.2; seat=pad_h+base;
band_x=19; band_w=6; band_t=1.2; groove=.8; groove_play=.5;
locator_gap=.4; inset=wall+locator_gap; skirt=2.6; lip=2; riser=2;
crown_cut=.6; tail_fit=.4; tail_slot=2.4;
board_dummy=[26,26,18]; aerial_dummy=[41,1,21];
aerial_y=16;
assert(wall-groove>=1.6 && bevel<R && H>roof+riser && base>skirt && base-tail_slot>=1.6);
assert(band_x+band_w/2+groove_play < pad_x-pad_d/2 && pad_h>band_t);
assert(L/2-wall-lip>board_dummy.x/2 && W/2-wall-lip>aerial_y+aerial_dummy.y/2);
assert(max(aerial_dummy.z,board_dummy.z)+riser<=H-roof);
assert(trial_gap>=rf_min);

// Dummy strain coupon, separate from the pod. Never close around a real lead.
dummy_od=4; bore_play=.4; flange_d=10; flange_len=5;
coupon_l=48; coupon_w=26; floor_t=3; channel_h=6; cap_t=2.4;
throat=dummy_od+2*bore_play;
assert(flange_d>throat+3 && dummy_od<channel_h && flange_d+2*bore_play<coupon_w-6);
module rr(l,w,r) {
    hull() for(x=[-1,1],y=[-1,1]) translate([x*(l/2-r),y*(w/2-r)]) circle(r);
}
module blank(l,w,r,h) { linear_extrude(h) rr(l,w,r); }
module block(v) { translate([-v.x/2,-v.y/2,0]) cube(v); }
// Seat cuts from the side continue over the bevel and crown.
module seats(z,h) {
    for(x=[-band_x,band_x],s=[-1,1])
      translate([x,s*(W/2-groove+2),z-eps]) block([band_w+2*groove_play,4,h+2*eps]);
}
module hood() {
    b=bevel+wall*sqrt(2)-wall-roof;
    assert(b>0 && R>wall+b && roof-crown_cut>=1.6);
    difference(){
        hull(){
            translate([0,0,-skirt]) blank(L,W,R,H-bevel+skirt);
            translate([0,0,H-eps]) blank(L-2*bevel,W-2*bevel,R-bevel,eps);
        }
        // Down-facing skirt and a 45 degree internal stop for the deck.
        translate([0,0,-skirt-eps]) blank(L-2*wall,W-2*wall,R-wall,skirt+eps);
        hull(){
            translate([0,0,-eps]) blank(L-2*(wall+lip),W-2*(wall+lip),R-wall-lip,eps);
            translate([0,0,lip]) blank(L-2*wall,W-2*wall,R-wall,eps);
        }
        hull(){
            translate([0,0,lip]) blank(L-2*wall,W-2*wall,R-wall,H-roof-b-lip);
            translate([0,0,H-roof-eps]) blank(L-2*(wall+b),W-2*(wall+b),R-wall-b,eps);
        }
        seats(-skirt,H+skirt);
        for(x=[-band_x,band_x]) translate([x,0,0]) rotate([90,0,90])
          linear_extrude(band_w+2*groove_play,center=true)
            polygon([[-W/2,H-bevel-groove],[-W/2+bevel+groove-crown_cut,H-crown_cut],
                     [W/2-bevel-groove+crown_cut,H-crown_cut],[W/2,H-bevel-groove],
                     [W/2,H+1],[-W/2,H+1]]);
        // Local relief over the flat surrogate, remains below the deck face.
        translate([L/2-wall/2,0,-skirt-eps]) block([wall+1,6,1.2+eps]);
        // Tactile orientation dimple on the antenna side.
        translate([0,W/2,H/2]) sphere(r=1.3);
    }
}
module pad_sites(){
    for(x=[-pad_x,pad_x],y=[-pad_y,pad_y]) translate([x,y,0]) children();
}
module socket2d(extra=0){
    // Blind underside slot for a FLAT, flexible, nonconductive surrogate only.
    translate([band_x,0]) offset(r=1+extra) square([flange_len-2,flange_d-2],center=true);
    translate([band_x,-dummy_od/2-extra]) square([L/2,dummy_od+2*extra]);
}
module deck(){
    difference(){
        // Lead-in to skirt, nominal 0.4 play per side.
        hull(){
            blank(L-2*inset,W-2*inset,R-inset,base-.6);
            translate([0,0,base-eps]) blank(L-2*inset-1.2,W-2*inset-1.2,R-inset-.6,eps);
        }
        pad_sites() translate([0,0,-eps]) cylinder(d=pad_d+.5,h=pad_recess+eps);
        translate([0,0,-eps]) linear_extrude(tail_slot+eps) socket2d(tail_fit);
        // Six low through-drains, clear of pads, payload ribs, bands and pull tab.
        for(x=[-14,0,14],y=[-17,17])
            translate([x,y,-eps]) cylinder(d=3,h=base+2*eps);
    }
    for(x=[-9,9]) translate([x,-2,base-eps]) block([3,22,riser+eps]);
}
module tug_tab(){
    translate([0,0,pad_h+.2]) linear_extrude(2) union(){
        socket2d();
        translate([band_x,-dummy_od/2]) square([140,dummy_od]);
    }
}
module pads(){
    pad_sites() cylinder(d=pad_d,h=pad_stock);
}
// Ideal taut band path in YZ, no stretch or compression model.
module strap(x,w,h,b,t) {
    p=[[-w/2,0],[w/2,0],[w/2,h-b],[w/2-b,h],[-w/2+b,h],[-w/2,h-b]];
    translate([x,0,0]) rotate([90,0,90]) linear_extrude(band_w,center=true)
        difference(){offset(r=t) polygon(p);polygon(p);}
}
module straps(){
    u=W/2-groove; v=W/2-inset; z=base-skirt; h=H+base-crown_cut; b=bevel-crown_cut;
    path=[[-v,0],[v,0],[u,z],[u,h-b],[u-b,h],[-u+b,h],[-u,h-b],[-u,z]];
    for(x=[-band_x,band_x]) translate([x,0,pad_h]) rotate([90,0,90])
      linear_extrude(band_w,center=true) difference(){offset(r=band_t) polygon(path);polygon(path);}
}
module board(){translate([0,-2,seat+riser]) block(board_dummy);}
module foil(){translate([0,aerial_y,seat+riser]) block(aerial_dummy);}
// Inert packing fixture only. Adhesive-faced spacers bond the upright
// witness to a secured dummy. Dimensions include bond lines.
module spacers(){
    y0=board_dummy.y/2-2;
    y1=aerial_y-aerial_dummy.y/2;
    assert(y1>y0);
    for(x=[-8,8]) translate([x,(y0+y1)/2,seat+riser+4]) block([6,y1-y0,10]);
}
module pod(lift=0){
    color("#283f51") pads();
    color("#14887f") translate([0,0,pad_h]) deck();
    color("#eecc90") translate([0,0,lift*.43]) spacers();
    color("#f0ab51") translate([0,0,lift*.43]) board();
    color("#e9754e") translate([0,0,lift*.43]) foil();
    color("#41637c", lift?1:.62) translate([0,0,seat+lift]) hood();
    color("#25bfad") translate([0,0,lift*1.92]) straps();
}
module belt_seats(){
    for(x=[-12,12],s=[-1,1]) translate([x,s*(coupon_w/2+1.2),-eps])
        block([band_w+1,4,floor_t+channel_h+cap_t+2*eps]);
}
module pin_sites(){
    for(s=[-1,1]) translate([s*6,s*8,0]) children();
}
module clamp(){
    difference(){
        blank(coupon_l,coupon_w,4,floor_t+channel_h);
        translate([0,0,floor_t]) linear_extrude(channel_h+eps) union(){
            square([coupon_l+1,throat],center=true);
            // Rounded shoulders capture the broad tab. Flared mouths guide a soft mock tail.
            offset(r=.8) square([flange_len+2*bore_play-1.6,flange_d+2*bore_play-1.6],center=true);
            for(s=[-1,1]) hull(){
                translate([s*(coupon_l/2-6),0]) square([.2,throat],center=true);
                translate([s*(coupon_l/2+1),0]) square([.2,throat+6],center=true);
            }
        }
        belt_seats();
        // Drain windows outboard of tab, leave 2.7 mm axial bearing land.
        for(s=[-1,1]) translate([s*7,0,-eps]) block([2.8,7,floor_t+channel_h+2*eps]);
    }
    pin_sites() translate([0,0,floor_t+channel_h-eps]) cylinder(d1=3.6,d2=3,h=1.8+eps);
}
module cover(){
    difference(){
        blank(coupon_l,coupon_w,4,cap_t);
        pin_sites() translate([0,0,-eps]) cylinder(d=4.4,h=cap_t+2*eps);
        belt_seats();
    }
}
module test_tail(){
    translate([0,0,floor_t+channel_h/2]) {
        rotate([0,90,0]) cylinder(d=dummy_od,h=160,center=true);
        translate([0,0,-channel_h/2]) blank(flange_len,flange_d,1,channel_h-.4);
    }
}
module cord_test(){
    color("#16877c") clamp();
    color("#f09455") test_tail();
    color("#41637c",.55) translate([0,0,floor_t+channel_h]) cover();
    for(x=[-12,12]) color("#24b9ab") strap(x,coupon_w-1.6,floor_t+channel_h+cap_t,0,band_t);
}
module room(test_only=false){
    color("lightgray",.42) cube(as11);
    %translate([0,0,0]) linear_extrude(as11.z+rf_min) offset(r=rf_min) square([as11.x,as11.y]);
    // Point the optional tug surrogate AWAY. It does not connect to anything.
    translate([-trial_gap-L/2,as11.y/2,0]) rotate([0,0,180]) {
        pod(); if(test_only) color("orange") tug_tab();
    }
    echo("BODY ONLY. Check every cable, PSU, moving part, tabletop edge and wet zone independently.");
}
// Rejected comparison. No assumed foot count or positions. Banded by measured
// extents of front/rear contact groups, with an open center and no raised edge.
front_band_y=undef; rear_band_y=undef; // [min,max] relative to front
span_x=undef;                          // [min,max] including edge reserve
module sled_study(){
    assert(!is_undef(foot_contact_polygons) && !is_undef(underside_keepouts)
      && !is_undef(front_band_y) && !is_undef(rear_band_y) && !is_undef(span_x),
      "No sled export without measured contact bands and underside survey");
    assert(front_band_y[1]<rear_band_y[0]);
    x0=span_x[0]; dx=span_x[1]-x0;
    for(b=[front_band_y,rear_band_y]) translate([x0,b[0],0]) cube([dx,b[1]-b[0],3]);
    translate([x0+dx/2-8,front_band_y[0],0]) cube([16,rear_band_y[1]-front_band_y[0],3]);
    echo("Study only. Manually check full support and keepouts. No retention or radio.");
}
module print_hood(){translate([0,0,H]) rotate([180,0,0]) hood();}
if(part=="assembly") pod();
else if(part=="tug"){ pod(); color("orange") tug_tab(); }
else if(part=="exploded") pod(45);
else if(part=="hood") print_hood();
else if(part=="deck") deck();
else if(part=="clamp") clamp();
else if(part=="cover") cover();
else if(part=="cord_test") cord_test();
else if(part=="room") room();
else if(part=="room_tug") room(true);
else if(part=="sled_study") sled_study();
else if(part=="plate"){
    translate([0,-W/2-4,0]) print_hood();
    translate([0,W/2+4,0]) deck();
    translate([L/2+coupon_l/2+8,-18,0]) clamp();
    translate([L/2+coupon_l/2+8,18,0]) cover();
}
else if(part!="library") assert(false,"Unknown scene");
