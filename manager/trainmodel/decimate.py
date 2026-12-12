"""Lighter meshes for the lower levels of detail of an imported model.

reduce() takes the meshes of a model's parts and collapses edges, the cheapest first, until a wanted number of
triangles is reached or nothing more can go without moving the surface further than allowed. The cost of a collapse is
the squared distance of the point it leaves from the planes of the original triangles around the point it removes
(Garland and Heckbert's quadric error measure), and a point is only ever moved onto a neighbour, so that every point of
the result is a point of the original with the original's normals. The order of work follows meshoptimizer's
simplifier (by Arseny Kapoulkine, MIT licence): rounds of collapses sorted by cost, a point moving once in a round.

What stays as it is:
  - open edges, the lines between two materials and folds as sharp as a knife: a point on one of them only moves along
    it, and where three of them meet it does not move at all;
  - the surface's sides: a collapse that would turn a triangle over, or by more than about 75 degrees, is left out,
    and so is one that would pinch the surface or close it onto itself (a closed body stays closed, without holes);
  - each part: nothing is merged between two parts, nor between two materials (their triangles stay their own);
  - a texture (`textured`: the materials that have one): every corner of every triangle keeps the place on the texture
    that its point had there, and the seams of the texture - the edges along which the two sides lie at different
    places on it - stay as the lines between two materials do;
  - what moves in the game (`keep`): of such a part the largest piece always stays;
  - what gives light (`lit`): a lamp is seen from afar however small it is, so it is never left out.
A piece of its own (a bolt, a handle, a crate: triangles joined to no others) keeps its shape or goes whole. It is
collapsed only as far as a quarter of its size (OWN). A piece that is no larger across than the surface may move is
left out before anything else: it cannot be seen where the level is shown. Larger ones, up to twice that, are left
out the smallest first and no more of them than the number of triangles asks for: as the collapses elsewhere move
the surface a quarter as far as the piece is large, and at the end, when nothing more can be collapsed.

A model too heavy for this (above `coarse_above` triangles, where it would take minutes) is first merged on a grid:
points that fall into one cell become one, except round a triangle that this would turn to face the other way. That
is quick, keeps closed bodies closed and each material's triangles its own, but it does not hold the lines the way
the collapses do (but for the seams of a texture: the points on them stay, and only points of one piece of the texture
become one). How far it moved a point comes off what the collapses after it may move the surface by.

Standard library only, and the same result under every Python: + - * / and sqrt, sums added one after the other,
ties decided by index, nothing that follows the order of a set.
"""
from __future__ import annotations

import math

LINE = 10.0             # what an open edge, a seam of two materials or a fold weighs against the surface's own planes
FOLD = -0.5             # two triangles whose normals differ by more than 120 degrees meet in a fold
TURN = 0.25             # the cosine of the furthest a collapse may turn a triangle
OWN = 4.0               # a piece of its own gives a quarter of its size (half its box's diagonal) at most
COARSE_ABOVE = 300000   # triangles: above this the grid comes first,
COARSE_TO = 150000      # and brings the model down to about this
UNFOLD = 6              # times the grid is laid again without the points round the triangles it turned over
ROUNDS = 100            # of collapses at most (a model takes 10 to 20)
NONE = 1e-20            # (a triangle of no area: the square of twice its area)


class _Work:
    """The meshes as one list of points and one of triangles: X, Y, Z and PART (which mesh) per point, ATT its
    normals and texture coordinates [(nx, ny, nz, u, v)] as the vertices at that place had them; A, B, C (points) and
    M (material) per triangle. Points at the same place in one part are one point.
    UV: None for a model without textures; else per triangle the places on the texture of its three corners
    ((u, v), (u, v), (u, v)), or None for a triangle of a material that has none."""
    __slots__ = ("X", "Y", "Z", "PART", "ATT", "A", "B", "C", "M", "UV")


def _weld(meshes, textured=()) -> _Work:
    w = _Work()
    X, Y, Z, PART, ATT = [], [], [], [], []
    A, B, C, M = [], [], [], []
    UV = [] if textured else None
    for part, mesh in enumerate(meshes):
        ids = {}
        for mat, prim in mesh.items():
            vs, ix = prim["vertices"], prim["indices"]
            painted = UV is not None and mat in textured
            loc = []
            for v in vs:
                key = v[:3]
                p = ids.get(key)
                if p is None:
                    p = ids[key] = len(X)
                    X.append(v[0])
                    Y.append(v[1])
                    Z.append(v[2])
                    PART.append(part)
                    ATT.append([v[3:8]])
                else:
                    at = v[3:8]
                    if at not in ATT[p]:
                        ATT[p].append(at)
                loc.append(p)
            for k in range(0, len(ix) - 2, 3):
                a, b, c = loc[ix[k]], loc[ix[k + 1]], loc[ix[k + 2]]
                if a == b or b == c or a == c:
                    continue
                ux, uy, uz = X[b] - X[a], Y[b] - Y[a], Z[b] - Z[a]
                vx, vy, vz = X[c] - X[a], Y[c] - Y[a], Z[c] - Z[a]
                nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
                if nx * nx + ny * ny + nz * nz <= NONE:
                    continue
                A.append(a)
                B.append(b)
                C.append(c)
                M.append(mat)
                if UV is not None:
                    UV.append((tuple(vs[ix[k]][6:8]), tuple(vs[ix[k + 1]][6:8]), tuple(vs[ix[k + 2]][6:8])) if painted else None)
    w.X, w.Y, w.Z, w.PART, w.ATT, w.A, w.B, w.C, w.M, w.UV = X, Y, Z, PART, ATT, A, B, C, M, UV
    return w


def _islands(w: _Work) -> tuple:
    """Of a model with textures: (the piece of its texture each point lies in, the one place it has there, the points
    that stay as they are). A piece: the triangles of one material joined by edges along which both sides lie at
    the same places on the texture. A point has a piece when all its triangles are of it and give it one place; a
    point of no textured triangle has none (None, None), and every other point - on a seam of the texture, or where
    a material with a texture meets one without - is among those that stay."""
    A, B, C, M, UV = w.A, w.B, w.C, w.M, w.UV
    NP, NT = len(w.X), len(A)
    lead = list(range(NT))
    edges = {}
    for t in range(NT):
        u = UV[t]
        if u is None:
            continue
        pts = (A[t], B[t], C[t])
        for i in range(3):
            j = (i + 1) % 3
            key = (pts[i], pts[j], M[t], u[i], u[j]) if pts[i] < pts[j] else (pts[j], pts[i], M[t], u[j], u[i])
            other = edges.get(key)
            if other is None:
                edges[key] = t
                continue
            a = t
            while lead[a] != a:
                lead[a] = a = lead[lead[a]]
            while lead[other] != other:
                lead[other] = other = lead[lead[other]]
            if a < other:
                lead[other] = a
            elif other < a:
                lead[a] = other
    piece = [None] * NP
    place = [None] * NP
    state = [0] * NP        # 1: of textured triangles only, of one piece, at one place; 3: of none so far; 2: neither
    for t in range(NT):
        u = UV[t]
        pts = (A[t], B[t], C[t])
        if u is None:
            for p in pts:
                if state[p] == 0:
                    state[p] = 3
                elif state[p] == 1:
                    state[p] = 2
            continue
        r = t
        while lead[r] != r:
            r = lead[r]
        for i in range(3):
            p = pts[i]
            if state[p] == 0:
                state[p], piece[p], place[p] = 1, r, u[i]
            elif state[p] == 3 or (state[p] == 1 and (piece[p] != r or place[p] != u[i])):
                state[p] = 2
    stay = set()
    for p in range(NP):
        if state[p] == 2:
            stay.add(p)
        if state[p] != 1:
            piece[p] = place[p] = None
    return piece, place, stay


def _on_grid(w: _Work, cell: float, alone, piece=None):
    """The triangles that are left when the points of one cell of a grid become one: (cell of each point, the number
    of cells, triangles [(a, b, c, material, the triangle it was, which of its corners a was)] of cells). Triangles
    with two corners in one cell are gone, and of several that have become the same triangle of the same material the
    first is left. The points in `alone` stay points of their own. piece: of a model with textures, the piece of its
    texture each point lies in (_islands): only points of one piece become one."""
    X, Y, Z, PART = w.X, w.Y, w.Z, w.PART
    floor = math.floor
    cells = {}
    of = []
    for p in range(len(X)):
        if p in alone:
            key = p
        elif piece is None or piece[p] is None:
            key = (PART[p], floor(X[p] / cell), floor(Y[p] / cell), floor(Z[p] / cell))
        else:
            key = (PART[p], floor(X[p] / cell), floor(Y[p] / cell), floor(Z[p] / cell), piece[p])
        c = cells.get(key)
        if c is None:
            c = cells[key] = len(cells)
        of.append(c)
    n = len(cells)
    seen = set()
    tris = []
    A, B, C, M = w.A, w.B, w.C, w.M
    for t in range(len(A)):
        a, b, c = of[A[t]], of[B[t]], of[C[t]]
        if a == b or b == c or a == c:
            continue
        first = 0
        if b < a and b < c:
            a, b, c = b, c, a
            first = 1
        elif c < a and c < b:
            a, b, c = c, a, b
            first = 2
        key = ((a * n + b) * n + c, M[t])
        if key in seen:
            continue
        seen.add(key)
        tris.append((a, b, c, M[t], t, first))
    return of, n, tris


def _coarsen(w: _Work, most: int, widest: float, keep, lit) -> tuple:
    """Merge the points on a grid just fine enough to leave at most `most` triangles, with cells no wider than
    `widest`: (the cell's size, the furthest a point was moved). Of the points of a cell the one nearest to their
    middle stays (a point of the model, with its normals). What gives light (`lit`) is not merged, nor a part of
    `keep` that would be gone altogether, nor the points round a triangle that would come to face the other way."""
    X, Y, Z, PART = w.X, w.Y, w.Z, w.PART
    A, B, C = w.A, w.B, w.C
    NP = len(X)
    alone = set()
    piece = place = None
    if w.UV is not None:
        # (a texture: the points on its seams stay, and a point becomes one only with points of its own piece of it)
        piece, place, alone = _islands(w)
    if lit:
        for t in range(len(A)):
            if w.M[t] in lit:
                alone.update((A[t], B[t], C[t]))
    area = 0.0
    for t in range(len(A)):
        a, b, c = A[t], B[t], C[t]
        ux, uy, uz = X[b] - X[a], Y[b] - Y[a], Z[b] - Z[a]
        vx, vy, vz = X[c] - X[a], Y[c] - Y[a], Z[c] - Z[a]
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        area += math.sqrt(nx * nx + ny * ny + nz * nz)
    # (a surface holds about one triangle to two cells of a grid of this fineness: half its area / cell^2)
    cell = min(widest, math.sqrt(0.225 * area / most))
    of, n, tris = _on_grid(w, cell, alone, piece)
    for _ in range(4):
        if len(tris) <= most or cell >= widest:
            break
        cell = min(widest, cell * 1.05 * math.sqrt(len(tris) / most))
        of, n, tris = _on_grid(w, cell, alone, piece)
    part = [0] * n
    for p in range(NP):
        part[of[p]] = PART[p]
    lost = (set(keep) & {PART[a] for a in A}) - {part[tri[0]] for tri in tris}
    if lost:
        alone.update(p for p in range(NP) if PART[p] in lost)
        of, n, tris = _on_grid(w, cell, alone, piece)
    laid = 0
    while True:
        # the point that stays for each cell
        sx, sy, sz, cnt = [0.0] * n, [0.0] * n, [0.0] * n, [0] * n
        for p in range(NP):
            c = of[p]
            sx[c] += X[p]
            sy[c] += Y[p]
            sz[c] += Z[p]
            cnt[c] += 1
        best = [-1] * n
        least = [0.0] * n
        for p in range(NP):
            c = of[p]
            dx, dy, dz = X[p] - sx[c] / cnt[c], Y[p] - sy[c] / cnt[c], Z[p] - sz[c] / cnt[c]
            d = dx * dx + dy * dy + dz * dz
            if best[c] < 0 or d < least[c]:
                best[c] = p
                least[c] = d
        # the triangles between these points: none of no area, and none that faces the other way than the one it was
        A2, B2, C2, M2 = [], [], [], []
        UV2 = [] if w.UV is not None else None
        over = set()
        for a, b, c, mat, t, first in tris:
            pa, pb, pc = best[a], best[b], best[c]
            ux, uy, uz = X[pb] - X[pa], Y[pb] - Y[pa], Z[pb] - Z[pa]
            vx, vy, vz = X[pc] - X[pa], Y[pc] - Y[pa], Z[pc] - Z[pa]
            nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
            if nx * nx + ny * ny + nz * nz <= NONE:
                continue
            pa, pb, pc = A[t], B[t], C[t]
            ux, uy, uz = X[pb] - X[pa], Y[pb] - Y[pa], Z[pb] - Z[pa]
            vx, vy, vz = X[pc] - X[pa], Y[pc] - Y[pa], Z[pc] - Z[pa]
            if nx * (uy * vz - uz * vy) + ny * (uz * vx - ux * vz) + nz * (ux * vy - uy * vx) <= 0:
                over.update((a, b, c))
            A2.append(a)
            B2.append(b)
            C2.append(c)
            M2.append(mat)
            if UV2 is not None:
                u = w.UV[t]
                if u is not None:
                    # Each corner's place on the texture: that of the point its cell keeps, where the cell is of one
                    # piece of the texture; its own as it was, where its point stayed a point of its own.
                    was = (pa, pb, pc)
                    u = tuple(u[(first + i) % 3] if place[best[cl]] is None or best[cl] == was[(first + i) % 3] else place[best[cl]] for i, cl in enumerate((a, b, c)))
                UV2.append(u)
        if not over or laid == UNFOLD:
            break
        # (the points of those cells stay points of their own: the collapses, which look at sides, have them later)
        laid += 1
        alone.update(p for p in range(NP) if of[p] in over)
        of, n, tris = _on_grid(w, cell, alone, piece)
    far = 0.0
    for p in range(NP):
        q = best[of[p]]
        dx, dy, dz = X[p] - X[q], Y[p] - Y[q], Z[p] - Z[q]
        d = dx * dx + dy * dy + dz * dz
        if d > far:
            far = d
    w.PART = [PART[p] for p in best]
    w.ATT = [w.ATT[p] for p in best]
    w.X, w.Y, w.Z, w.A, w.B, w.C, w.M = [X[p] for p in best], [Y[p] for p in best], [Z[p] for p in best], A2, B2, C2, M2
    if UV2 is not None:
        w.UV = UV2
    return cell, math.sqrt(far)


def _collapse(w: _Work, target: int, limit: float, small: float, keep, lit) -> tuple:
    """Collapse edges until at most `target` triangles are left or the next step would move the surface further than
    `limit` (metres), and leave out pieces no larger than `small` (half their box's diagonal). Triangles that are
    gone have A = -1. -> (the furthest the surface moved, squared; pieces left out whole)."""
    X, Y, Z, A, B, C, M, PART, UV = w.X, w.Y, w.Z, w.A, w.B, w.C, w.M, w.PART, w.UV
    NP, NT = len(X), len(A)
    sqrt = math.sqrt
    limit2 = limit * limit
    small2 = small * small
    PT = [[] for _ in range(NP)]            # the triangles at each point
    Q = [[0.0] * 11 for _ in range(NP)]     # its quadric: xx yy zz xy xz yz x y z 1, and the weight
    NX, NY, NZ = [0.0] * NT, [0.0] * NT, [0.0] * NT     # each triangle's unit normal
    OX, OY, OZ = [0.0] * NT, [0.0] * NT, [0.0] * NT     # and the one it came with
    up = list(range(NP))                    # pieces: points joined by triangles (union-find, the lowest point leads)
    for t in range(NT):
        a, b, c = A[t], B[t], C[t]
        PT[a].append(t)
        PT[b].append(t)
        PT[c].append(t)
        ax, ay, az = X[a], Y[a], Z[a]
        ux, uy, uz = X[b] - ax, Y[b] - ay, Z[b] - az
        vx, vy, vz = X[c] - ax, Y[c] - ay, Z[c] - az
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        ln = sqrt(nx * nx + ny * ny + nz * nz)
        nx, ny, nz = nx / ln, ny / ln, nz / ln
        NX[t], NY[t], NZ[t] = nx, ny, nz
        OX[t], OY[t], OZ[t] = nx, ny, nz
        d = -(nx * ax + ny * ay + nz * az)
        wt = sqrt(ln)
        wx, wy, wz, wd = wt * nx, wt * ny, wt * nz, wt * d
        k0, k1, k2, k3, k4, k5, k6, k7, k8, k9 = wx * nx, wy * ny, wz * nz, wx * ny, wx * nz, wy * nz, wx * d, wy * d, wz * d, wd * d
        for q in (Q[a], Q[b], Q[c]):
            q[0] += k0
            q[1] += k1
            q[2] += k2
            q[3] += k3
            q[4] += k4
            q[5] += k5
            q[6] += k6
            q[7] += k7
            q[8] += k8
            q[9] += k9
            q[10] += wt
        while up[a] != a:
            up[a] = a = up[up[a]]       # (a is now the point that leads a's piece)
        for p in (b, c):
            while up[p] != p:
                up[p] = p = up[up[p]]
            if p < a:
                up[a] = a = p
            elif a < p:
                up[p] = a
    for p in range(NP):
        r = p
        while up[r] != r:
            r = up[r]
        up[p] = r
    # each piece: how many triangles, and how large (half its box's diagonal, squared)
    count = {}
    box = {}
    for p in range(NP):
        if not PT[p]:
            continue
        r = up[p]
        bx = box.get(r)
        if bx is None:
            box[r] = [X[p], Y[p], Z[p], X[p], Y[p], Z[p]]
            count[r] = 0
        else:
            x, y, z = X[p], Y[p], Z[p]
            if x < bx[0]:
                bx[0] = x
            elif x > bx[3]:
                bx[3] = x
            if y < bx[1]:
                bx[1] = y
            elif y > bx[4]:
                bx[4] = y
            if z < bx[2]:
                bx[2] = z
            elif z > bx[5]:
                bx[5] = z
    for t in range(NT):
        count[up[A[t]]] += 1
    size = {r: ((bx[3] - bx[0]) * (bx[3] - bx[0]) + (bx[4] - bx[1]) * (bx[4] - bx[1]) + (bx[5] - bx[2]) * (bx[5] - bx[2])) / 4 for r, bx in box.items()}
    # what must stay: the largest piece of each part in `keep`, the largest piece of all, and every piece that gives light
    lit = set(lit)
    held = {up[A[t]] for t in range(NT) if M[t] in lit} if lit else set()
    most = {}
    keep = set(keep)
    for r in count:         # (in the order of the points: of two pieces as large, the first)
        for group in ((PART[r],) if PART[r] in keep else ()) + (-1,):
            if group not in most or count[r] > count[most[group]]:
                most[group] = r
    held.update(most.values())
    smallest = sorted((size[r], r) for r in count if r not in held)
    gone = set()            # pieces left out whole
    at = 0                  # (how far into `smallest` that has come)
    own2 = OWN * OWN
    room = [min(limit2, size[up[p]] / own2) if PT[p] else 0.0 for p in range(NP)]      # what moving each point away may cost
    live = list(range(NT))

    def leave_out(level, n, down_to):
        """Leave out whole the smallest pieces, none larger than `level` (its square) nor than `small`, and no more
        of them than it takes to come down to `down_to` triangles. -> triangles left."""
        nonlocal at
        some = False
        while at < len(smallest) and n > down_to and smallest[at][0] <= level and smallest[at][0] <= small2:
            r = smallest[at][1]
            at += 1
            if count[r] > 0:
                gone.add(r)
                n -= count[r]
                count[r] = 0
                some = True
        if some:
            for t in live:
                if A[t] >= 0 and up[A[t]] in gone:
                    A[t] = -1
        return n

    n = NT
    if n > target:
        n = leave_out(small2 / 4, n, 0)     # (no larger across than the surface may move: every one of them)
    worst = 0.0
    done = [0] * NP         # the round in which a point last moved or was moved onto
    turn = 0
    first = True
    while n > target and turn < ROUNDS:
        turn += 1
        live = [t for t in live if A[t] >= 0]
        # Every edge, by the way its triangles walk it: from its lower point to its higher (F), or back (R).
        F, R = {}, {}
        bad = set()         # points on an edge walked the same way twice: the surface is not one sheet there
        for t in live:
            a, b, c = A[t], B[t], C[t]
            if a < b:
                k = a * NP + b
                if k in F:
                    bad.add(a)
                    bad.add(b)
                else:
                    F[k] = t
            else:
                k = b * NP + a
                if k in R:
                    bad.add(a)
                    bad.add(b)
                else:
                    R[k] = t
            if b < c:
                k = b * NP + c
                if k in F:
                    bad.add(b)
                    bad.add(c)
                else:
                    F[k] = t
            else:
                k = c * NP + b
                if k in R:
                    bad.add(b)
                    bad.add(c)
                else:
                    R[k] = t
            if c < a:
                k = c * NP + a
                if k in F:
                    bad.add(c)
                    bad.add(a)
                else:
                    F[k] = t
            else:
                k = a * NP + c
                if k in R:
                    bad.add(c)
                    bad.add(a)
                else:
                    R[k] = t
        # The lines that stay: open edges, seams of two materials, folds, and the seams of a texture (an edge whose
        # two triangles have an end of it at different places on the texture). FE: how many leave each point; F1,
        # F2: where the first two lead.
        FE = [0] * NP
        F1 = [-1] * NP
        F2 = [-1] * NP
        edges = []
        lines = []
        for k, t in F.items():
            edges.append(k)
            r = R.get(k)
            if r is None or M[t] != M[r] or NX[t] * NX[r] + NY[t] * NY[r] + NZ[t] * NZ[r] < FOLD:
                lines.append((k, t))
            elif UV is not None and UV[t] is not None:
                a = k // NP
                b = k - a * NP
                ut, ur = UV[t], UV[r]
                if (ut[0 if A[t] == a else 1 if B[t] == a else 2] != ur[0 if A[r] == a else 1 if B[r] == a else 2] or
                        ut[0 if A[t] == b else 1 if B[t] == b else 2] != ur[0 if A[r] == b else 1 if B[r] == b else 2]):
                    lines.append((k, t))
        for k, t in R.items():
            if k not in F:
                edges.append(k)
                lines.append((k, t))
        for k, t in lines:
            a = k // NP
            b = k - a * NP
            if FE[a] == 0:
                F1[a] = b
            elif FE[a] == 1:
                F2[a] = b
            FE[a] += 1
            if FE[b] == 0:
                F1[b] = a
            elif FE[b] == 1:
                F2[b] = a
            FE[b] += 1
            if first:
                # A plane through the edge, square to its triangle, holds the line where it is.
                c = A[t] + B[t] + C[t] - a - b
                ax, ay, az = X[a], Y[a], Z[a]
                ex, ey, ez = X[b] - ax, Y[b] - ay, Z[b] - az
                ln = sqrt(ex * ex + ey * ey + ez * ez)
                ex, ey, ez = ex / ln, ey / ln, ez / ln
                vx, vy, vz = X[c] - ax, Y[c] - ay, Z[c] - az
                along = vx * ex + vy * ey + vz * ez
                nx, ny, nz = vx - ex * along, vy - ey * along, vz - ez * along
                d = sqrt(nx * nx + ny * ny + nz * nz)
                if d > 1e-12:
                    nx, ny, nz = nx / d, ny / d, nz / d
                    d = -(nx * ax + ny * ay + nz * az)
                    wt = ln * LINE
                    add = (wt * nx * nx, wt * ny * ny, wt * nz * nz, wt * nx * ny, wt * nx * nz, wt * ny * nz, wt * nx * d, wt * ny * d, wt * nz * d, wt * d * d, wt)
                    for p in (a, b):
                        q = Q[p]
                        for i in range(11):
                            q[i] += add[i]
        first = False
        # What each edge would cost, the cheaper way round. A point on no line may move onto any neighbour, a point
        # on one line (two of its edges) along it, any other point not at all.
        cands = []
        for k in edges:
            a = k // NP
            b = k - a * NP
            fa, fb = FE[a], FE[b]
            ab = (fa == 0 or (fa == 2 and (F1[a] == b or F2[a] == b))) and a not in bad
            ba = (fb == 0 or (fb == 2 and (F1[b] == a or F2[b] == a))) and b not in bad
            if not (ab or ba):
                continue
            ax, ay, az, bx, by, bz = X[a], Y[a], Z[a], X[b], Y[b], Z[b]
            if ab:
                q0, q1, q2, q3, q4, q5, q6, q7, q8, q9, qw = Q[a]
                e1 = abs(q0 * bx * bx + q1 * by * by + q2 * bz * bz + 2 * (q3 * bx * by + q4 * bx * bz + q5 * by * bz + q6 * bx + q7 * by + q8 * bz) + q9) / qw
            if ba:
                q0, q1, q2, q3, q4, q5, q6, q7, q8, q9, qw = Q[b]
                e2 = abs(q0 * ax * ax + q1 * ay * ay + q2 * az * az + 2 * (q3 * ax * ay + q4 * ax * az + q5 * ay * az + q6 * ax + q7 * ay + q8 * az) + q9) / qw
            # (of two as cheap the shorter edge first: that keeps the triangles even)
            if ab and (not ba or e1 <= e2):
                if e1 <= room[a]:
                    cands.append((e1 + 1e-6 * ((bx - ax) * (bx - ax) + (by - ay) * (by - ay) + (bz - az) * (bz - az)), a, b, e1))
            elif e2 <= room[b]:
                cands.append((e2 + 1e-6 * ((bx - ax) * (bx - ax) + (by - ay) * (by - ay) + (bz - az) * (bz - az)), b, a, e2))
        cands.sort()
        # A round does the cheap part of what is needed: the rest is priced anew in the next one.
        need = (n - target + 1) // 2
        goal = max(1.5 * cands[need][3], 1e-10) if need < len(cands) else math.inf
        was = n
        for _key, a, b, err in cands:
            if n <= target:
                break
            if err > goal and err > worst and (was - n) * 6 > was - target:
                break
            if done[a] == turn or done[b] == turn:
                continue
            ta = [t for t in PT[a] if A[t] >= 0]
            tb = [t for t in PT[b] if A[t] >= 0]
            dying, stay, third = [], [], []
            na = set()
            for t in ta:
                p, q, r = A[t], B[t], C[t]
                if p == b or q == b or r == b:
                    dying.append(t)
                    third.append(p + q + r - a - b)
                else:
                    stay.append(t)
                na.add(p)
                na.add(q)
                na.add(r)
            nb = set()
            for t in tb:
                nb.add(A[t])
                nb.add(B[t])
                nb.add(C[t])
            # The points next to both ends must be the ones across the triangles that go, and no others: else the
            # surface would be pinched there, or closed onto itself.
            na.discard(a)
            na.discard(b)
            if not dying or len(na & nb) != len(set(third)):
                continue
            if count[up[a]] < len(dying) + 2 and up[a] in held:
                continue        # (of a piece that must stay, two triangles at least)
            if len(stay) == 1 and len(dying) == 2:
                # (a point with three triangles: the one that stays must not come to lie on one that is there)
                c, d = third
                if any(t not in dying and c in (A[t], B[t], C[t]) and d in (A[t], B[t], C[t]) for t in tb):
                    continue
            moves = None
            if UV is not None:
                # A texture: where a lay on it and where b lies, by the triangles that go (they have both). A
                # triangle that stays gets b's place for a's; if nothing says which that is, a stays where it is.
                moves = {}
                for t in dying:
                    u = UV[t]
                    if u is not None:
                        had = (M[t], u[0 if A[t] == a else 1 if B[t] == a else 2])
                        to = u[0 if A[t] == b else 1 if B[t] == b else 2]
                        if moves.setdefault(had, to) != to:
                            moves = False       # (the end of a seam: b lies at two places, a at one)
                            break
                if moves is False or any(UV[t] is not None and (M[t], UV[t][0 if A[t] == a else 1 if B[t] == a else 2]) not in moves for t in stay):
                    continue
            bx, by, bz = X[b], Y[b], Z[b]
            new = []
            for t in stay:
                p, q, r = A[t], B[t], C[t]
                if p == a:
                    x0, y0, z0, x1, y1, z1, x2, y2, z2 = bx, by, bz, X[q], Y[q], Z[q], X[r], Y[r], Z[r]
                elif q == a:
                    x0, y0, z0, x1, y1, z1, x2, y2, z2 = X[p], Y[p], Z[p], bx, by, bz, X[r], Y[r], Z[r]
                else:
                    x0, y0, z0, x1, y1, z1, x2, y2, z2 = X[p], Y[p], Z[p], X[q], Y[q], Z[q], bx, by, bz
                ux, uy, uz = x1 - x0, y1 - y0, z1 - z0
                vx, vy, vz = x2 - x0, y2 - y0, z2 - z0
                nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
                ln = sqrt(nx * nx + ny * ny + nz * nz)
                # (not turned far in this step, nor, step after step, away from the side it first faced)
                if ln * ln <= NONE or nx * NX[t] + ny * NY[t] + nz * NZ[t] <= TURN * ln or nx * OX[t] + ny * OY[t] + nz * OZ[t] <= TURN * ln:
                    break
                new.append((nx / ln, ny / ln, nz / ln))
            else:
                for t in dying:
                    A[t] = -1
                    count[up[a]] -= 1
                n -= len(dying)
                for t, nrm in zip(stay, new):
                    if A[t] == a:
                        A[t] = b
                        i = 0
                    elif B[t] == a:
                        B[t] = b
                        i = 1
                    else:
                        C[t] = b
                        i = 2
                    NX[t], NY[t], NZ[t] = nrm
                    if moves:
                        u = UV[t]
                        if u is not None:
                            UV[t] = u[:i] + (moves[(M[t], u[i])],) + u[i + 1:]
                PT[b] = [t for t in tb if A[t] >= 0] + stay
                PT[a] = []
                Q[b] = [x + y for x, y in zip(Q[a], Q[b])]
                done[a] = done[b] = turn
                if err > worst:
                    worst = err
        little = (was - n) * 1000 < was - target
        n = leave_out(worst * own2, n, target)
        if little:
            break           # nothing more can go, or so little that rounds of it would take long
    # Nothing more can be collapsed: the smallest pieces go, up to the size the surface may move by.
    leave_out(small2, n, target)
    return worst, len(gone)


def _meshes(w: _Work, like) -> list:
    """The triangles that are left as meshes again, in the order and with the materials of `like`. A corner gets, of
    the normals its point had, the one nearest to its triangle's; the triangle's own where none is near. Of a
    material with a texture it has the place on the texture that was kept for it (two corners at one point with one
    normal and two places are two vertices)."""
    X, Y, Z, A, B, C, M, PART, ATT, UV = w.X, w.Y, w.Z, w.A, w.B, w.C, w.M, w.PART, w.ATT, w.UV
    out = [{mat: {"vertices": [], "indices": []} for mat in mesh} for mesh in like]
    index = [{mat: {} for mat in mesh} for mesh in like]
    for t in range(len(A)):
        a = A[t]
        if a < 0:
            continue
        b, c = B[t], C[t]
        part, mat = PART[a], M[t]
        prim, ids = out[part][mat], index[part][mat]
        ux, uy, uz = X[b] - X[a], Y[b] - Y[a], Z[b] - Z[a]
        vx, vy, vz = X[c] - X[a], Y[c] - Y[a], Z[c] - Z[a]
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        ln = math.sqrt(nx * nx + ny * ny + nz * nz)
        nx, ny, nz = nx / ln, ny / ln, nz / ln
        own = UV[t] if UV is not None else None
        corner = -1
        for p in (a, b, c):
            corner += 1
            atts = ATT[p]
            k, near = 0, -2.0
            for i, at in enumerate(atts):
                d = at[0] * nx + at[1] * ny + at[2] * nz
                if d > near:
                    k, near = i, d
            if near < 0.5:
                # (no normal of this point is the surface's here any more: the flat one, a vertex of its own)
                at = atts[k]
                prim["indices"].append(len(prim["vertices"]))
                if own is None:
                    prim["vertices"].append((X[p], Y[p], Z[p], nx, ny, nz, at[3], at[4]))
                else:
                    prim["vertices"].append((X[p], Y[p], Z[p], nx, ny, nz, own[corner][0], own[corner][1]))
                continue
            key = (p, k) if own is None else (p, k, own[corner])
            v = ids.get(key)
            if v is None:
                v = ids[key] = len(prim["vertices"])
                at = atts[k]
                if own is None:
                    prim["vertices"].append((X[p], Y[p], Z[p], at[0], at[1], at[2], at[3], at[4]))
                else:
                    prim["vertices"].append((X[p], Y[p], Z[p], at[0], at[1], at[2], own[corner][0], own[corner][1]))
            prim["indices"].append(v)
    return [{mat: prim for mat, prim in mesh.items() if prim["indices"]} for mesh in out]


def reduce(meshes, target: int, limit: float, keep=(), lit=(), moved: float = 0.0, coarse_above: int = COARSE_ABOVE, textured=()) -> tuple:
    """meshes: one {material: {"vertices": [(x, y, z, nx, ny, nz, u, v)], "indices": [...]}} per part, each in its
    part's own coordinates. target: the number of triangles to come down to; limit: how far (metres) the surface may
    move for that; keep: the meshes (by index) of which something must stay whatever their size; lit: the materials
    whose pieces are never left out; moved: how far the surface of these meshes has moved already, if they were made
    from others (the collapses then have what is left of `limit`; a piece is left out by its own size). textured:
    the materials that are drawn with a texture: their texture coordinates are kept as they are, corner by corner,
    and the texture's seams stay (without any, the result is what it is for a model without textures).
    -> (meshes of the same shape, {"before", "after": triangles, "moved": the furthest the surface of what is left has
        moved (m, with `moved`), "coarse": the grid's cell if the model went through it first (else 0), "left_out":
        pieces left out whole})."""
    w = _weld(meshes, frozenset(textured))
    info = {"before": len(w.A), "coarse": 0.0}
    room = max(limit - moved, 0.0)
    if room > 0 and coarse_above and len(w.A) > coarse_above and len(w.A) > target:
        # (cells half as wide as the surface may still move: a point then moves by less than that, corner to corner
        # of a cell, and what it did move by is no longer the collapses' to use)
        info["coarse"], far = _coarsen(w, max(target, min(COARSE_TO, coarse_above)), room / 2, keep, set(lit))
        moved += far
        room = max(room - far, 0.0)
    worst, gone = _collapse(w, target, room, limit, keep, lit)
    out = _meshes(w, meshes)
    after = 0
    for mesh in out:
        for prim in mesh.values():
            after += len(prim["indices"]) // 3
    info.update(after=after, moved=moved + math.sqrt(worst), left_out=gone)
    return out, info
