"""Original ambient road/water models. Standard-library-only, deterministic GLB export.

Authoring axes: X forward, Y left, Z up; metres. GLB: X forward, Y up, Z right.
No game files, renderer sources, external assets or traffic simulation are changed.
"""
import argparse
import hashlib
import json
import math
import struct
from pathlib import Path

TAU = math.tau
MATERIALS = {
    'paint': ([0.055, .24, .42, 1], .3, .27),
    'white': ([.83, .88, .91, 1], .05, .35),
    'trim': ([.024, .032, .044, 1], .1, .5),
    'glass': ([.025, .105, .16, 1], .15, .13),
    'rubber': ([.015, .019, .025, 1], 0, .87),
    'metal': ([.55, .62, .68, 1], 1, .25),
    'deck': ([.38, .21, .095, 1], 0, .8),
    'headlight': ([.95, .93, .72, 1], 0, .18),
    'taillight': ([.65, .018, .012, 1], 0, .23),
    'navigation_green': ([.015, .7, .08, 1], 0, .23),
    'sail': ([.88, .85, .72, 1], 0, .82),
    'cargo_red': ([.5, .075, .025, 1], .35, .65),
    'cargo_blue': ([.025, .14, .32, 1], .35, .65),
    'orange': ([.95, .19, .025, 1], .0, .5),
    'dark_metal': ([.085, .11, .13, 1], .8, .38),
    'leather': ([.13, .07, .035, 1], 0, .66),
    'plate': ([.83, .86, .80, 1], .05, .5),
}


def sub(a, b): return tuple(x-y for x, y in zip(a, b))
def add(a, b): return tuple(x+y for x, y in zip(a, b))
def mul(a, k): return tuple(x*k for x in a)
def cross(a, b): return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])
def length(a):
    # added one after the other: from Python 3.12 on sum() of floats carries the rounding along, and the models' last
    # digits (so the files' bytes) would depend on which Python made them
    t=0.0
    for x in a: t+=x*x
    return math.sqrt(t)
def unit(a): return mul(a, 1/length(a))
def gltf(a): return (a[0], a[2], -a[1])


def quad_point(q,u,v):
    return add(mul(add(mul(q[0],1-u),mul(q[1],u)),1-v),
               mul(add(mul(q[3],1-u),mul(q[2],u)),v))


def surface_point(q,u,v,offset=0):
    n=unit(cross(sub(q[1],q[0]),sub(q[3],q[0])))
    return add(quad_point(q,u,v),mul(n,offset))


def surface_patch(m,q,patches,base='paint'):
    """Partition ONE shell face, never place glazing over a second solid shell.

    Patches are disjoint (u0,u1,v0,v1,material) rectangles in surface coordinates.
    Shared boundaries use exactly the same bilinear coordinates at every LOD.
    """
    us=sorted({0.,1.,*(p[i] for p in patches for i in (0,1))})
    vs=sorted({0.,1.,*(p[i] for p in patches for i in (2,3))})
    for a,b in zip(us,us[1:]):
        for c,d in zip(vs,vs[1:]):
            hits=[p[4] for p in patches if p[0]<(a+b)/2<p[1] and p[2]<(c+d)/2<p[3]]
            assert len(hits)<=1,'overlapping surface patches'
            m.face([quad_point(q,a,c),quad_point(q,b,c),quad_point(q,b,d),quad_point(q,a,d)],hits[0] if hits else base)


def road_cabin(m,name,L,w,H,shoulder):
    """Single continuous outer shell; glazing replaces metal, with no buried panes."""
    if name=='van':
        rear,front,rr,fr=-L*.46,L*.46,-L*.43,L*.32
        roof=H*.97;wb=w*.84;wt=w*.77;base='white'
        windows=[(.73,.94,.20,.84,'glass')]
    else:
        rear,rr=(-L*.40,-L*.35) if name=='suv' else (-L*.32,-L*.22)
        front,fr=L*.20,L*.045;roof=H;wb=w*.89;wt=w*.74;base='paint'
        windows=[(.065,.47,.16,.87,'glass'),(.53,.935,.16,.87,'glass')]
    z=shoulder+.045
    a=(rear,-wb,z);b=(front,-wb,z);c=(fr,-wt,roof);d=(rr,-wt,roof)
    right=[a,b,c,d]
    left=[(p[0],-p[1],p[2]) for p in (b,a,d,c)]
    # Mirror UV windows for the opposite side rather than mirror the winding.
    surface_patch(m,right,windows,base)
    surface_patch(m,left,[(1-p[1],1-p[0],p[2],p[3],p[4]) for p in windows],base)
    front_q=[b,(front,wb,z),(fr,wt,roof),c]
    rear_q=[(rear,wb,z),a,d,(rr,wt,roof)]
    surface_patch(m,front_q,[(.09,.91,.12,.90,'glass')],base)
    surface_patch(m,rear_q,[] if name=='van' else [(.10,.90,.18,.88,'glass')],base)
    roof_q=[d,c,(fr,wt,roof),(rr,wt,roof)]
    surface_patch(m,roof_q,[(.25,.73,.17,.83,'glass')] if name=='sedan' and m.lod==0 else [],base)
    m.cabin_surface={'right':right,'left':left,'front':front_q,'rear':rear_q,'roof':roof_q}
    if m.lod<2:
        for q in (right,left):
            # Attachments use the same surface coordinates, not guessed world Y.
            u=.84 if (q is right) else .16
            mount=surface_point(q,u,.30,.01)
            s=-1 if q is right else 1
            tip=add(mount,(0,s*.22,0))
            m.rod(mount,tip,.022,'trim',6)
            m.box(add(tip,(-.10,-.045,-.04)),add(tip,(.055,.045,.10)),'trim')
        for u in (.30,.64):
            m.rod(surface_point(front_q,u,.20,.014),surface_point(front_q,u+.10,.66,.014),.009,'trim',6)
        if name=='van':
            for q in (right,left):
                for u in (.12,.66):
                    m.bead([surface_point(q,u,.04,.007),surface_point(q,u,.92,.007)],.005,'trim',sides=4)
                m.bead([surface_point(q,.12,.92,.007),surface_point(q,.66,.92,.007)],.005,'trim',sides=4)
                m.rod(surface_point(q,.57,.36,.019),surface_point(q,.62,.36,.019),.014,'metal',6)


class Model:
    def __init__(self, name, lod):
        self.name, self.lod = name, lod
        self.parts = {}  # (node, material): positions, normals, indices, dedup table
        self.pivots = {}

    def face(self, points, mat, node='body'):
        if len(points)>3:
            # Loft quads can be non-planar. Derive the normal per actual triangle,
            # while the dedup table still shares coplanar vertices.
            for i in range(1,len(points)-1):
                self.face([points[0],points[i],points[i+1]],mat,node)
            return
        n = cross(sub(points[1], points[0]), sub(points[2], points[0]))
        if length(n) < 1e-10:
            return
        n = unit(n)
        p, normals, indices, table = self.parts.setdefault((node, mat), ([], [], [], {}))
        ids = []
        for v in points:
            key = tuple(round(x, 7) for x in (*v, *n))
            if key not in table:
                table[key] = len(p)
                p.append(v)
                normals.append(n)
            ids.append(table[key])
        for i in range(1, len(ids)-1):
            indices.extend((ids[0], ids[i], ids[i+1]))

    def box(self, lo, hi, mat, node='body'):
        x,y,z = lo
        X,Y,Z = hi
        p = [(x,y,z),(X,y,z),(X,Y,z),(x,Y,z),(x,y,Z),(X,y,Z),(X,Y,Z),(x,Y,Z)]
        for f in [(0,3,2,1),(0,1,5,4),(1,2,6,5),(2,3,7,6),(3,0,4,7),(4,5,6,7)]:
            self.face([p[i] for i in f], mat, node)

    def rod(self, a, b, r, mat, sides=None, node='body'):
        sides = sides or (8,6,4)[self.lod]
        axis = unit(sub(b,a))
        u = unit(cross(axis, (0,0,1) if abs(axis[2]) < .9 else (0,1,0)))
        v = cross(axis,u)
        rings = [[add(c, mul(add(mul(u,math.cos(TAU*i/sides)),mul(v,math.sin(TAU*i/sides))),r))
                  for i in range(sides)] for c in (a,b)]
        self.face(list(reversed(rings[0])), mat, node)
        self.face(rings[1], mat, node)
        for i in range(sides):
            j=(i+1)%sides
            self.face([rings[0][i],rings[0][j],rings[1][j],rings[1][i]],mat,node)

    def loft(self, sections, mat):
        # Each section: x, half width, bottom, shoulder, roof, roof width fraction.
        rings=[]
        for x,w,b,s,t,k in sections:
            rings.append([(x,-w*.82,b),(x,w*.82,b),(x,w,s),
                          (x,w*k,t),(x,-w*k,t),(x,-w,s)])
        self.face(list(reversed(rings[0])),mat)
        self.face(rings[-1],mat)
        for a,b in zip(rings,rings[1:]):
            for i in range(6):
                j=(i+1)%6
                self.face([a[i],a[j],b[j],b[i]],mat)

    def panel(self, pts, mat):
        # Give the two sides actual separation: coincident reversed faces cause
        # self-shadowing and black surfaces in ray-traced preview/import paths.
        normal=unit(cross(sub(pts[1],pts[0]),sub(pts[2],pts[0])))
        front=[add(p,mul(normal,.0005)) for p in pts]
        back=[add(p,mul(normal,-.0005)) for p in pts]
        self.face(front,mat)
        self.face(list(reversed(back)),mat)
        for i in range(len(pts)):
            j=(i+1)%len(pts)
            self.face([front[i],back[i],back[j],front[j]],mat)


    def bead(self, points, radius, mat, node='body', sides=6):
        for a,b in zip(points,points[1:]):
            if length(sub(a,b))>1e-7:self.rod(a,b,radius,mat,sides,node)

    def torus(self, center, axis, major, minor, mat, node='body'):
        axis=unit(axis);u=unit(cross(axis,(0,0,1) if abs(axis[2])<.9 else (0,1,0)));v=cross(axis,u)
        n,k=(24,6) if self.lod==0 else (12,4)
        grid=[]
        for i in range(n):
            radial=add(mul(u,math.cos(TAU*i/n)),mul(v,math.sin(TAU*i/n)))
            grid.append([add(center,add(mul(radial,major+minor*math.cos(TAU*j/k)),mul(axis,minor*math.sin(TAU*j/k)))) for j in range(k)])
        for i in range(n):
            for j in range(k):
                self.face([grid[i][j],grid[(i+1)%n][j],grid[(i+1)%n][(j+1)%k],grid[i][(j+1)%k]],mat,node)


def wheel_arch_body(m, L, w, top, axles, r, mat='paint', start=None, end=None):
    """Actual cut-out side skirts: there is no painted panel behind the arch opening."""
    x0=-L/2 if start is None else start;x1=L/2 if end is None else end
    arc=r+.06
    xs={x0,x1,max(x0,-L*.42),min(x1,L*.40)}
    for x in axles:
        for k in range((17,9,5)[m.lod]):
            t=math.pi*k/((16,8,4)[m.lod])
            xx=x+arc*math.cos(t)
            if x0<xx<x1:xs.add(xx)
    xs=sorted(x for x in xs if x0<=x<=x1)
    def width(x):return w*(1-.15*max(0,(abs(x)/L-.4)/.1)**1.5)
    def lower(x):
        z=.28 if r<.45 else .40
        for a in axles:
            d=abs(x-a)
            if d<=arc+1e-7:z=max(z,r+math.sqrt(max(0,arc*arc-d*d)))
        return z
    for s in (-1,1):
        outer=[]
        for x in xs:
            outer.append((x,s*width(x),lower(x)))
        for i,(a,b) in enumerate(zip(outer,outer[1:])):
            ta=(a[0],a[1],top);tb=(b[0],b[1],top)
            face=[a,b,tb,ta]
            m.face(face if s==-1 else list(reversed(face)),mat)
            # Folded inner lip around the wheel opening gives thickness to the arch.
            ia=(a[0],a[1]-s*.085,a[2]);ib=(b[0],b[1]-s*.085,b[2])
            m.panel([a,ia,ib,b],'trim')
        if m.lod<2:
            for x in axles:
                pts=[(x+arc*math.cos(math.pi*k/16),s*(width(x)+.012),r+arc*math.sin(math.pi*k/16)) for k in range(17)]
                if all(x0<=p[0]<=x1 for p in pts):m.bead(pts,.018 if mat=='paint' else .025,'trim')
    # Shallow bevel from the vertical sides to the hood/shoulder.
    for a,b in zip(xs,xs[1:]):
        wa,wb=width(a),width(b)
        m.face([(a,-wa*.91,top+.045),(b,-wb*.91,top+.045),(b,wb*.91,top+.045),(a,wa*.91,top+.045)],mat)
        for s in (-1,1):
            pts=[(a,s*wa,top),(b,s*wb,top),(b,s*wb*.91,top+.045),(a,s*wa*.91,top+.045)]
            m.face(pts if s==-1 else list(reversed(pts)),mat)
    for x in (x0,x1):
        ww=width(x)
        pts=[(x,-ww,.28 if r<.45 else .40),(x,ww,.28 if r<.45 else .40),(x,ww,top),(x,-ww,top)]
        m.face(pts if x==x1 else list(reversed(pts)),mat)


def wheel(m, x, y, r, width, number):
    node = 'wheel_%02d' % number
    z = r
    m.pivots[node] = (x,y,z)
    sides=(32,12,8)[m.lod]
    if m.lod==0:
        # Rounded shoulders and a tread belt, rather than a flat cylindrical puck.
        profile=[(-.51,.74),(-.48,.88),(-.36,.97),(-.23,1),(.23,1),(.36,.97),(.48,.88),(.51,.74)]
        rings=[[(x+r*rr*math.cos(TAU*i/sides),y+yy*width,z+r*rr*math.sin(TAU*i/sides)) for i in range(sides)] for yy,rr in profile]
        for a,b in zip(rings,rings[1:]):
            for i in range(sides):m.face([a[i],b[i],b[(i+1)%sides],a[(i+1)%sides]],'rubber',node)
    else:m.rod((x,y-width/2,z),(x,y+width/2,z),r,'rubber',sides,node)
    for sy in (-1,1):
        yy=y+sy*(width/2+.007)
        if m.lod==0:
            m.torus((x,yy,z),(0,1,0),r*.66,r*.055,'metal',node)
            m.rod((x,yy-sy*.06,z),(x,yy-sy*.045,z),r*.54,'dark_metal',24,node)
            m.rod((x,yy-.035,z),(x,yy+.035,z),r*.16,'metal',12,node)
            for k in range(5):
                a=TAU*k/5
                m.rod((x+r*.13*math.cos(a),yy,z+r*.13*math.sin(a)),(x+r*.64*math.cos(a+.10),yy,z+r*.64*math.sin(a+.10)),r*.073,'metal',6,node)
                bx,bz=x+r*.23*math.cos(a),z+r*.23*math.sin(a)
                m.rod((bx,yy-.037,bz),(bx,yy+.037,bz),r*.032,'trim',6,node)
        else:m.rod((x,yy-.014,z),(x,yy+.014,z),r*.65,'metal',sides,node)


def car(name, lod):
    dims={'sedan':(4.4,1.8,1.45),'suv':(4.75,1.95,1.78),'van':(5.2,2,2.1),
          'bus':(12,2.55,3.1),'truck':(9.5,2.5,3.5)}
    L,W,H=dims[name]; m=Model(name,lod); w=W/2
    r=.33 if name=='sedan' else (.39 if name in ('suv','van') else .49)
    axles=[-L*.32,L*.32] if name!='truck' else [-L*.35,-L*.23,L*.34]
    m.box((-L*.43,-w*.72,.25),(L*.43,w*.72,.44),'trim')
    if name in ('sedan','suv'):
        shoulder=H*.53
        wheel_arch_body(m,L,w,shoulder,axles,r)
        road_cabin(m,name,L,w,H,shoulder)
    elif name=='van':
        wheel_arch_body(m,L,w,H*.47,axles,r)
        road_cabin(m,name,L,w,H,H*.47)
    elif name=='bus':
        wheel_arch_body(m,L,w,1.21,axles,r,'white')
        m.loft([(-L/2,w*.94,1.21,H*.88,H,.9),(-L*.46,w,1.21,H*.9,H,.94),
                (L*.46,w,1.21,H*.9,H,.94),(L/2,w*.95,1.21,H*.88,H*.96,.9)],'white')
        for s in (-1,1):
            m.box((-L*.47,s*w-.012,1.11),(L*.47,s*w+.012,1.30),'paint')
            for k in range(9):
                a=-L*.45+k*(L*.09)
                m.box((a,s*w-.019,1.45),(a+L*.077,s*w+.019,2.55),'glass')
            if lod<2:
                for x in (L*.36,-L*.13):
                    m.box((x-.37,s*w-.025,.48),(x+.37,s*w+.025,2.55),'trim')
                    for off in (-.18,.18):
                        m.box((x+off-.14,s*w-.03,1.05),(x+off+.14,s*w+.03,2.42),'glass')
        m.box((L*.5+.009,-w*.82,1.3),(L*.5+.02,w*.82,2.58),'glass')
        m.box((L*.5+.021,-w*.64,2.62),(L*.5+.03,w*.64,2.83),'trim')
        if lod<2: m.box((-1.8,-.8,H),(1.1,.8,H+.17),'white')
    else:
        cab_end=L*.14 if name=='truck' else -L*.30
        bottom=H*.47
        wheel_arch_body(m,L,w,bottom,axles,r,'paint',start=cab_end if name=='truck' else None)
        m.loft([(cab_end,w*.96,bottom,H*.56,H*.83,.89),(L*.36,w,bottom,H*.55,H*.82,.9),
                (L*.5,w*.9,bottom,H*.52,H*.66,.9)],'paint')
        if name=='truck':
            m.box((-L/2,-w,1.10),(cab_end-.16,w,H),'white')
            if lod==0:
                for x in (-L/2,cab_end-.16):
                    m.box((x-.015,-w-.014,1.10),(x+.015,w+.014,H),'metal')
                for s in (-1,1):
                    for z in (1.13,H-.15):m.box((-L/2,s*w-.014,z),(cab_end-.17,s*w+.014,z+.055),'metal')
        else:
            m.loft([(-L/2,w*.92,bottom,H*.9,H,.91),(cab_end,w*.96,bottom,H*.9,H,.93),
                    (L*.22,w,bottom,H*.7,H*.98,.92)],'white')
        for s in (-1,1):
            # These points follow the cab's tapered sides. A flat rectangle farther
            # inboard is swallowed by the solid cab when viewed from the outside.
            m.panel([(L*.17,s*w*.99,H*.59),(L*.345,s*w*.999,H*.59),
                     (L*.345,s*w*.937,H*.75),(L*.17,s*w*.935,H*.75)],'glass')
        m.panel([(L*.363,-w*.76,H*.825),(L*.487,-w*.71,H*.683),
                 (L*.487,w*.71,H*.683),(L*.363,w*.76,H*.825)],'glass')
    for i,x in enumerate(axles):
        for j,s in enumerate((-1,1)): wheel(m,x,s*w*.91,r,.22 if L<6 else .30,2*i+j)
    for s in (-1,1):
        lamp_z=min(.75,H*.33)
        m.box((L*.492,s*w*.70-.15,lamp_z),(L*.511,s*w*.70+.15,lamp_z+.12),'headlight')
        m.box((-L*.511,s*w*.75-.10,lamp_z),(-L*.493,s*w*.75+.10,lamp_z+.13),'taillight')
        if lod<2 and name not in ('sedan','suv','van'):
            mx=L*.15 if L<6 else L*.43
            m.rod((mx,s*w*.9,H*.65),(mx,s*w*1.10,H*.67),.026,'trim',6)
            m.box((mx-.13,s*w*1.12-.055,H*.64),(mx+.05,s*w*1.12+.055,H*.76),'trim')
        if lod<2 and name in ('sedan','suv'):
            for x in (-L*.17,L*.12):
                m.box((x-.085,s*w-.018,H*.51),(x+.085,s*w+.018,H*.51+.035),'metal')
    m.box((L*.501,-w*.36,.42),(L*.516,w*.36,.58),'trim')
    if lod==0:
        for z in (.45,.49,.53):m.box((L*.517,-w*.31,z),(L*.52,w*.31,z+.012),'metal')
    road_details(m,name,L,w,H,axles,r)
    return m


def road_details(m,name,L,w,H,axles,r):
    if m.lod==2:return
    # Bumpers, license plate recesses and projector lenses, at real scale.
    for s in (-1,1):
        x=s*(L*.50+.035)
        m.box((x-.055,-w*.77,.33),(x+.055,w*.77,.43),'trim')
        m.box((x-.063,-.18,.44),(x+.063,.18,.53),'plate')
    for sy in (-1,1):
        x=L*.514;z=min(.75,H*.33)+.057;y=sy*w*.70
        if m.lod==0:
            m.box((x-.015,y-.175,z-.085),(x+.004,y+.175,z+.085),'trim')
            for yy in (y-.078,y+.078):
                m.rod((x+.006,yy,z),(x+.024,yy,z),.047,'headlight',12)
            m.rod((x+.012,y-.13,z-.065),(x+.012,y+.13,z-.065),.009,'headlight',6)
    if name in ('sedan','suv'):
        shoulder=H*.53
        for s in (-1,1):
            # Door seams terminate above the wheel openings.
            y=s*(w+.008)
            for x in (-L*.20,.025,L*.19):
                m.bead([(x,y,.36),(x,y,shoulder-.03)],.005,'trim',sides=4)
            m.bead([(-L*.22,y,.37),(L*.19,y,.37)],.006,'trim',sides=4)
            m.bead([(L*.23,s*w*.64,shoulder+.052),(L*.43,s*w*.64,shoulder+.052)],.005,'trim',sides=4)
        # Wipers and glazing are constructed together by road_cabin.
        if name=='suv':
            for sy in (-w*.66,w*.66):
                for x in (-L*.33,-L*.02):m.rod((x,sy,H),(x,sy,H+.055),.017,'trim')
                m.rod((-L*.34,sy,H+.06),(L*.02,sy,H+.06),.023,'metal')
    elif name=='bus':
        for x in (-1.35,-.65,.05,.75):
            if m.lod==0:
                for y in (-.53,-.35,-.17,.01,.19,.37,.55):
                    m.box((x-.14,y-.02,H+.174),(x+.14,y+.02,H+.185),'trim')
        for sy in (-.55,.55):
            m.rod((L*.505,sy,1.45),(L*.515,sy+.23,2.20),.018,'trim')
        # Destination display pixels, marker lights and rear engine ventilation.
        for k in range(11):m.box((L*.532,-.58+k*.105,2.68),(L*.537,-.53+k*.105,2.75),'headlight')
        if m.lod==0:
            for z in (1.45,1.55,1.65,1.75,1.85):
                m.box((-L*.506,-w*.62,z),(-L*.501,w*.62,z+.023),'trim')
    elif name=='truck':
        for sy in (-.48,.48):m.rod((L*.479,sy,H*.70),(L*.392,sy+.14,H*.79),.013,'trim')
        if name=='truck':
            for s in (-1,1):
                for z in (.45,.68):m.box((L*.16,s*w-.13,z),(L*.27,s*w+.07,z+.065),'metal')
                m.rod((-L*.13,s*w*.72,.70),(L*.10,s*w*.72,.70),.19,'metal',12)
            # Cargo doors, hinges and locking bars at the rear.
            for y in (-w*.83,-.025,.025,w*.83):
                m.rod((-L*.504,y,1.20),(-L*.504,y,H-.10),.016,'metal')
            if m.lod==0:
                for s in (-1,1):
                    for z in (1.3,2.0,2.7):m.box((-L*.510,s*w*.88-.09,z),(-L*.497,s*w*.88+.09,z+.09),'dark_metal')
    if m.lod==0:
        # Flush fuel door and small side indicators.
        for s in (-1,1):
            y=s*(w+.016)
            m.box((L*.20,y-.016,H*.49),(L*.25,y+.016,H*.49+.045),'orange')
        m.box((-L*.24,-w-.018,H*.43),(-L*.19,-w-.009,H*.43+.09),'trim')


FERRY_CABINS=[(-11.,4.,3.05,0.,2.2),(-8.,3.,2.55,2.29,2.2),(-1.,2.8,1.8,4.58,1.55)]
BARGE_CABINS=[(-26.,-20.5,3.55,0.,5.1),(-25.,-21.4,2.8,5.19,1.8)]


def hull_sections(L,w,deck,lod):
    # Preserve the straight/taper transition at every LOD instead of letting a
    # coarse sample shave off deck space beneath a cabin or cargo corner.
    n=(28,12,5)[lod]
    ts=sorted({0.,.20,.65,1.,*(i/n for i in range(n+1))})
    return [(-L/2+L*t,w*(.75+.25*min(t*5,1))*(1 if t<.65 else max(.02,(1-(t-.65)/.35)**.65)),
             -w*2*.18,deck*.78,deck+max(0,t-.65)*deck*.22,.95) for t in ts]


def deck_at(sections,x):
    for a,b in zip(sections,sections[1:]):
        if a[0]-1e-8<=x<=b[0]+1e-8:
            t=(x-a[0])/(b[0]-a[0])
            return a[1]*(1-t)+b[1]*t,a[4]*(1-t)+b[4]*t
    raise ValueError('equipment beyond ship length')


def deck_box_fits(sections,lo,hi,margin=.10):
    # Include every section breakpoint, not just the center of a large object.
    xs=[lo[0],hi[0]]+[s[0] for s in sections if lo[0]<s[0]<hi[0]]
    return all(max(abs(lo[1]),abs(hi[1]))+margin<deck_at(sections,x)[0]*.90 for x in xs)


def container_layout(sections,deck):
    out=[]
    for k in range(6):
        x=-18.8+k*6.5
        h=2.45*(2 if k%3==0 else 1)
        for row,y in enumerate((-2.66,.22)):
            lo=(x,y,deck+.1);hi=(x+6.05,y+2.44,deck+.1+h)
            if not deck_box_fits(sections,lo,hi,.12):
                raise ValueError('cargo would cross the ship edge')
            out.append((lo,hi,'cargo_red' if (k+row)%2 else 'cargo_blue'))
    return out


def boat(name,lod):
    L,W,deck={'motorboat':(7,2.5,.75),'sailboat':(10,3.2,.85),
              'ferry':(30,8,2.),'barge':(60,11,2.4)}[name]
    m=Model(name,lod); w=W/2
    # Rounded section sequence makes the bow taper, not a rectangular solid.
    sections=hull_sections(L,w,deck,lod)
    m.deck_occupancy=[]
    hull_mat='paint' if name!='barge' else 'trim'
    if lod==2:m.loft(sections,hull_mat)
    else:
        # Rounded chine, keel and flared topsides; shared section positions avoid cracks.
        rings=[]
        for x,ww,b,_,z,_ in sections:
            rings.append([(x,0,b),(x,ww*.56,b*.90),(x,ww*.89,b*.20),
                          (x,ww,z*.5),(x,ww*.95,z),(x,-ww*.95,z),
                          (x,-ww,z*.5),(x,-ww*.89,b*.20),(x,-ww*.56,b*.90)])
        m.face(list(reversed(rings[0])),hull_mat);m.face(rings[-1],hull_mat)
        for a,b in zip(rings,rings[1:]):
            for j in range(len(a)):
                k=(j+1)%len(a)
                m.face([a[j],a[k],b[k],b[j]],hull_mat)
    # Deck follows the actual hull rim; separate material, with a thin coaming.
    for a,b in zip(sections,sections[1:]):
        m.face([(a[0],-a[1]*.9,a[4]+.012),(b[0],-b[1]*.9,b[4]+.012),
                (b[0],b[1]*.9,b[4]+.012),(a[0],a[1]*.9,a[4]+.012)],'deck')
    def cabin(x0,x1,half,z,h):
        m.deck_occupancy.append(((x0,-half,z),(x1,half,z+h)))
        # Window cells replace opaque walls; no window boxes inside the cabin.
        m.face([(x0,-half,z),(x0,half,z),(x1,half,z),(x1,-half,z)],'white')
        count=max(1,round((x1-x0)/1.3))
        patches=[((k+.15)/count,(k+.85)/count,.38,.8,'glass') for k in range(count)] if lod<2 else []
        surface_patch(m,[(x0,-half,z),(x1,-half,z),(x1,-half,z+h),(x0,-half,z+h)],patches,'white')
        surface_patch(m,[(x1,half,z),(x0,half,z),(x0,half,z+h),(x1,half,z+h)],patches,'white')
        surface_patch(m,[(x1,-half,z),(x1,half,z),(x1,half,z+h),(x1,-half,z+h)],[(.1,.9,.35,.81,'glass')] if lod<2 else [],'white')
        m.face([(x0,half,z),(x0,-half,z),(x0,-half,z+h),(x0,half,z+h)],'white')
        m.box((x0-.09,-half-.08,z+h),(x1+.10,half+.08,z+h+.09),'white')
    if name=='motorboat':
        cabin(-.5,1.3,.78,deck,.90)
        m.box((-2.7,-.83,deck+.1),(-1.7,.83,deck+.46),'white')
        if lod<2:
            m.box((-3.5,-.25,-.35),(-3.13,.25,deck+.55),'trim')
            for sy in (-.45,.45):m.box((-1.4,sy-.19,deck),(-.9,sy+.19,deck+.55),'white')
    elif name=='sailboat':
        cabin(-1.8,1.3,.94,deck,.62)
        m.rod((.65,0,deck),(.65,0,13.5),.07,'metal')
        m.rod((.65,0,1.6),(-3.3,0,1.6),.055,'metal')
        m.panel([(.57,.02,2),(.57,.02,13.0),(-3.3,.17,1.75)],'sail')
        m.panel([(.85,.03,12.4),(4.6,.03,1.4),(1.1,.3,1.8)],'sail')
        if lod==0:
            for a in [(-4,0,deck),(4.6,0,deck),(.65,-w*.9,deck),(.65,w*.9,deck)]:
                m.rod(a,(.65,0,12.6),.012,'metal',4)
    elif name=='ferry':
        for x0,x1,half,dz,h in FERRY_CABINS:cabin(x0,x1,half,deck+dz,h)
        m.box((-5.8,-.8,deck+4.58),(-3.8,.8,deck+7),'paint')
        m.box((-5.9,-.9,deck+6.9),(-3.7,.9,deck+7.18),'trim')
    else:
        for x0,x1,half,dz,h in BARGE_CABINS:cabin(x0,x1,half,deck+dz,h)
        m.cargo_layout=container_layout(sections,deck)
        for lo,hi,mat in m.cargo_layout:
            m.deck_occupancy.append((lo,hi))
            # The raised bow deck must not emerge through the front containers.
            zbase=max(deck_at(sections,x)[1] for x in (lo[0],hi[0]))+.04
            bottom=(lo[0],lo[1],zbase);top=(hi[0],hi[1],zbase+hi[2]-lo[2])
            m.box(bottom,top,mat)
            if lod<2:
                for x in (lo[0]+.10,hi[0]-.10):
                    for y in (lo[1]+.10,hi[1]-.10):
                        m.box((x-.07,y-.07,deck_at(sections,x)[1]+.014),(x+.07,y+.07,zbase+.01),'dark_metal')
            if lod==0:
                for x in (lo[0],hi[0]):
                    m.box((x-.035,lo[1],zbase),(x+.035,hi[1],top[2]),'metal')
                for j in range(1,13):
                    x=lo[0]+j*6.05/13
                    for y in (lo[1]-.022,hi[1]+.022):
                        m.box((x-.024,y-.015,zbase+.07),(x+.024,y+.015,top[2]-.07),mat)
                for y in (lo[1]+.6,hi[1]-.6):
                    m.rod((hi[0]+.055,y,zbase+.12),(hi[0]+.055,y,top[2]-.12),.026,'metal',6)
    if lod<2:
        # Guardrails follow bow profile. Low LOD omits subpixel details.
        rail_h=.45 if L<12 else 1.05
        for s in (-1,1):
            pts=[(q[0],s*q[1]*.94,q[4]+rail_h) for q in sections]
            for a,b in zip(pts,pts[1:]):m.rod(a,b,.018 if L<12 else .037,'metal',6)
            for q in sections[::2]:m.rod((q[0],s*q[1]*.94,q[4]),(q[0],s*q[1]*.94,q[4]+rail_h),.022,'metal',6)
            if lod==0:
                pts=[(q[0],s*q[1]*.94,q[4]+rail_h*.50) for q in sections]
                m.bead(pts,.011 if L<12 else .019,'metal',sides=4)
        if name!='sailboat':
            for s,mat in [(-1,'navigation_green'),(1,'taillight')]:
                m.box((L*.1,s*w*.85-.07,deck+.08),(L*.1+.12,s*w*.85+.07,deck+.2),mat)
    marine_details(m,name,L,w,deck,sections)
    return m


def marine_details(m,name,L,w,deck,sections):
    if m.lod==2:return
    small=L<12
    # Rub rail at the deck edge; a black rubber fender strip rather than a bare box.
    for s in (-1,1):
        pts=[(q[0],s*q[1]*.965,q[4]-.10) for q in sections]
        m.bead(pts,.033 if small else .09,'rubber')
    # Deck cleats / bollards at fore and aft quarters.
    for x in (-L*.46,L*.37):
        for s in (-1,1):
            width,z=deck_at(sections,x)
            y=s*width*.65
            h=.10 if small else .34;r=.025 if small else .075
            m.rod((x,y,z+.014),(x,y,z+h),r,'metal')
            m.rod((x-.11 if small else x-.30,y,z+h),(x+.11 if small else x+.30,y,z+h),r,'metal')
    if m.lod==0:
        # Fine deck seams follow the hull, not an oversized rectangular texture.
        step=.23 if small else .48
        for k in range(-int(w/step),int(w/step)+1):
            y=k*step
            for a,b in zip(sections,sections[1:]):
                if abs(y)<min(a[1],b[1])*.88:
                    spans=[(a[0],b[0])]
                    for lo,hi in m.deck_occupancy:
                        if lo[1]-.03<y<hi[1]+.03:
                            spans=[seg for l,r in spans for seg in ((l,min(r,lo[0]-.03)),(max(l,hi[0]+.03),r)) if seg[1]-seg[0]>.001]
                    for l,r in spans:
                        m.rod((l,y,deck_at(sections,l)[1]+.018),(r,y,deck_at(sections,r)[1]+.018),.005 if small else .013,'dark_metal',4)
    # Lifebuoys are open rings, with backing bracket, at visible cabin sides.
    x=-.25 if small else (-8 if name=='ferry' else -24)
    half=.80 if name=='motorboat' else (.95 if name=='sailboat' else (3.07 if name=='ferry' else 3.57))
    h=deck+(.48 if small else 1.25)
    for s in (-1,1):
        m.torus((x,s*(half+.07),h),(0,1,0),.15 if small else .36,.042 if small else .09,'orange')
    if name=='motorboat':
        # Aft swim platform, ladder, upholstery, helm and propeller housing.
        m.box((-L*.54,-.79,deck-.16),(-L*.46,.79,deck-.07),'deck')
        for y in (-.42,-.04):m.rod((-L*.53,y,deck-.11),(-L*.53,y,-.20),.018,'metal')
        for z in (.0,.22,.44):m.rod((-L*.53,-.42,z),(-L*.53,-.04,z),.018,'metal')
        m.box((-2.65,-.78,deck+.43),(-1.73,.78,deck+.51),'leather')
        m.box((-2.73,-.79,deck+.5),(-2.59,.79,deck+.79),'white')
        m.rod((-.66,-.34,deck+.50),(-.54,-.34,deck+.68),.025,'trim')
        m.torus((-.54,-.34,deck+.70),(1,0,.6),.14,.018,'trim')
        m.rod((.6,0,deck+.99),(.6,0,deck+1.6),.018,'metal')
    elif name=='sailboat':
        # Cockpit hatch, winches and a wheel aft. Sail panel seams are real narrow lines.
        m.box((-1.2,-.42,deck+.64),(-.45,.42,deck+.73),'trim')
        m.box((-1.15,-.37,deck+.73),(-.50,.37,deck+.75),'glass')
        for s in (-1,1):
            m.rod((-2.1,s*.83,deck),(-2.1,s*.83,deck+.17),.095,'metal',12)
        m.rod((-3,0,deck),(-3,0,deck+.73),.045,'metal')
        m.torus((-3,0,deck+.75),(1,0,0),.27,.023,'metal')
        if m.lod==0:
            for i in range(1,6):
                t=i/7
                left=(-3.3+3.87*t,.17*(1-t),1.75+(13-1.75)*t)
                right=(.57,.021,2+11*t)
                m.rod(left,right,.008,'deck',4)
            m.rod((.65,0,13.5),(.65,0,14.0),.016,'metal',6)
    elif name=='ferry':
        # Bridge roof radar, aerials, liferaft canisters and two deck access ladders.
        roof=deck+6.22
        m.rod((1.4,0,roof),(1.4,0,roof+1.15),.075,'metal')
        m.box((1.26,-1.25,roof+1.1),(1.54,1.25,roof+1.28),'white')
        for y in (-1.4,1.4):m.rod((1,y,roof),(1,y,roof+1.9),.025,'metal')
        for x in (-6,-4,-2):
            for y in (-1.95,1.95):
                m.rod((x-.48,y,deck+4.85),(x+.48,y,deck+4.85),.27,'white',12)
        for s in (-1,1):
            y=s*3.12
            for x in (-10.9,-10.4):m.rod((x,y,deck),(x,y,deck+2.3),.035,'metal')
            for j in range(8):m.rod((-10.9,y,deck+.25+j*.27),(-10.4,y,deck+.25+j*.27),.027,'metal')
        if m.lod==0:
            # Bench rows on open upper aft deck, visible past the shorter cabin.
            for x in (-10.6,-9.6):
                m.box((x-.22,-2.5,deck+2.6),(x+.22,2.5,deck+2.73),'deck')
                m.box((x-.25,-2.5,deck+2.73),(x-.19,2.5,deck+3.05),'deck')
                for y in (-2.,2.):m.box((x-.06,y-.06,deck+2.29),(x+.06,y+.06,deck+2.60),'metal')
    else:
        roof=deck+7.08
        m.rod((-24,0,roof),(-24,0,roof+2.0),.065,'metal')
        m.box((-24.15,-1.5,roof+1.9),(-23.85,1.5,roof+2.15),'white')
        # Cargo hardware is emitted from the exact same layout as the boxes above.
        if m.lod==0:
            for z in (deck+1.5,deck+1.65,deck+1.8):
                m.box((-26.025,-1.0,z),(-26.015,1.0,z+.04),'trim')


def export_glb(m,path):
    doc={'asset':{'version':'2.0','generator':'NIMBY ambient models 1.2'},'scene':0,
         'scenes':[{'nodes':[]}],'nodes':[],'meshes':[],'materials':[],
         'buffers':[],'bufferViews':[],'accessors':[]}
    binary=bytearray(); materials={}
    for name,(rgba,metal,rough) in MATERIALS.items():
        materials[name]=len(doc['materials'])
        mat={'name':name,'pbrMetallicRoughness':{'baseColorFactor':rgba,'metallicFactor':metal,'roughnessFactor':rough}}
        if name in ('headlight','taillight','navigation_green'):mat['emissiveFactor']=rgba[:3]
        if name=='sail':mat['doubleSided']=True
        doc['materials'].append(mat)
    def accessor(values,typ,component=5126):
        width={'SCALAR':1,'VEC3':3,'VEC4':4}[typ]
        while len(binary)%4:binary.append(0)
        off=len(binary)
        flat=[x for v in values for x in v] if width>1 else list(values)
        binary.extend(struct.pack('<'+('f' if component==5126 else 'I')*len(flat),*flat))
        bv=len(doc['bufferViews']);doc['bufferViews'].append({'buffer':0,'byteOffset':off,'byteLength':len(binary)-off})
        ac={'bufferView':bv,'componentType':component,'count':len(values),'type':typ}
        if component==5126:
            rows=values if width>1 else [(v,) for v in values]
            ac['min']=[min(v[k] for v in rows) for k in range(width)]
            ac['max']=[max(v[k] for v in rows) for k in range(width)]
        doc['accessors'].append(ac);return len(doc['accessors'])-1
    for node in dict.fromkeys(k[0] for k in m.parts):
        pivot=m.pivots.get(node,(0,0,0));primitives=[]
        for (part,mat),(p,n,idx,_) in m.parts.items():
            if part!=node:continue
            primitives.append({'attributes':{'POSITION':accessor([gltf(sub(v,pivot)) for v in p],'VEC3'),
                                               'NORMAL':accessor([gltf(v) for v in n],'VEC3')},
                               'indices':accessor(idx,'SCALAR',5125),'material':materials[mat]})
        ni=len(doc['nodes']);doc['scenes'][0]['nodes'].append(ni)
        doc['nodes'].append({'name':node,'mesh':len(doc['meshes']),'translation':gltf(pivot)})
        doc['meshes'].append({'name':node,'primitives':primitives})
    if m.pivots:
        times=accessor([0,.25,.5,.75,1],'SCALAR')
        # A preview revolution; runtime should drive angle by travelled distance/radius.
        rotations=accessor([(0,0,-math.sin(math.pi*t),math.cos(math.pi*t)) for t in [0,.25,.5,.75,1]],'VEC4')
        anim={'name':'wheel_spin_preview_1rps','samplers':[{'input':times,'output':rotations,'interpolation':'LINEAR'}],
              'channels':[{'sampler':0,'target':{'node':i,'path':'rotation'}} for i,n in enumerate(doc['nodes']) if n['name'].startswith('wheel_')]}
        doc['animations']=[anim]
    doc['buffers']=[{'byteLength':len(binary)}]
    js=json.dumps(doc,separators=(',',':')).encode();js+=b' '*((-len(js))%4)
    binary+=b'\0'*((-len(binary))%4)
    path.write_bytes(struct.pack('<III',0x46546C67,2,28+len(js)+len(binary))+struct.pack('<II',len(js),0x4E4F534A)+js+struct.pack('<II',len(binary),0x004E4942)+binary)


NAMES=['sedan','suv','van','bus','truck','motorboat','sailboat','ferry','barge']
def make(name,lod):return car(name,lod) if name in NAMES[:5] else boat(name,lod)


def validate(m):
    faces=0;bounds=[]
    for _,(p,n,idx,_) in m.parts.items():
        assert p and len(idx)%3==0 and len(p)==len(n)
        assert max(idx)<len(p)
        assert all(math.isfinite(x) for v in p+n for x in v)
        assert all(abs(length(v)-1)<1e-5 for v in n)
        for a,b,c in zip(idx[::3],idx[1::3],idx[2::3]):
            assert length(cross(sub(p[b],p[a]),sub(p[c],p[a])))>1e-10,(m.name,'degenerate')
        faces+=len(idx)//3;bounds+=p
    return {'triangles':faces,'vertices':sum(len(q[0]) for q in m.parts.values()),
            'bounds_authoring_m':[[min(p[k] for p in bounds) for k in range(3)],[max(p[k] for p in bounds) for k in range(3)]]}


def main():
    ap=argparse.ArgumentParser();ap.add_argument('--out',type=Path,default=Path(__file__).resolve().parents[1]/'assets'/'ambient_vehicles');args=ap.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    manifest={'schema':'nimby3d.ambient-assets.v1','asset_version':'1.2','installed':False,'units':'metres',
              'gltf_axes':'+X forward, +Y up, +Z right','authoring_axes':'+X forward, +Y left, +Z up',
              'runtime_bindings':{'road_kind':{'0':'sedan','1':'van','2':'bus','3':'truck'},
                                  'boat_kind':{'0':'motorboat','1':'sailboat','2':'ferry','3':'barge'}},
              'extra_variants':{'sedan':['suv']},'models':[]}
    for name in NAMES:
        entry={'id':name,'lods':[],'origin':'road contact' if name in NAMES[:5] else 'waterline',
               'wheel_animation':'distance / radius about authoring +Y; preview clip is not a speed controller' if name in NAMES[:5] else None}
        for lod in range(3):
            m=make(name,lod);stats=validate(m);file=f'{name}_lod{lod}.glb';p=args.out/file
            export_glb(m,p)
            entry['lods'].append({'file':file,'sha256':hashlib.sha256(p.read_bytes()).hexdigest(),**stats})
        assert entry['lods'][0]['triangles']>entry['lods'][1]['triangles']>entry['lods'][2]['triangles']
        manifest['models'].append(entry)
        print(name, [v['triangles'] for v in entry['lods']])
    (args.out/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
    print('Validated and exported 27 GLB files; not installed in the game.')


if __name__=='__main__':main()
