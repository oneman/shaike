#!/usr/bin/env python3
"""Sanity-check a Floorplan .map (and optional .wad) without a BSP compiler.

- every brush is a closed convex solid: each plane contributes a real face
- brushes don't overlap (the exporter tiles space, so overlap means a bug)
- every texture the map uses is in the wad
- no leaks: a flood fill from outside the map never reaches a point entity

usage: check_map.py level.map [floorplan.wad] [--step 8]
"""
import re, struct, sys, itertools
import numpy as np

def parse_map(text):
    ents, cur, brush = [], None, None
    for raw in text.splitlines():
        line = raw.split('//')[0].strip()
        if not line:
            continue
        if line == '{':
            if cur is None: cur = {'keys': {}, 'brushes': []}
            else: brush = []
        elif line == '}':
            if brush is not None: cur['brushes'].append(brush); brush = None
            else: ents.append(cur); cur = None
        elif line.startswith('"'):
            k, v = re.findall(r'"([^"]*)"', line)[:2]
            cur['keys'][k] = v
        elif line.startswith('('):
            pts = [tuple(float(x) for x in n.split()) for n in re.findall(r'\(([^)]*)\)', line)]
            tex = line.rsplit(')', 1)[1].split()[0]
            brush.append((pts, tex))
    return ents

def planes_of(brush):
    out = []
    for (p0, p1, p2), tex in brush:
        p0, p1, p2 = map(np.array, (p0, p1, p2))
        n = np.cross(p0 - p1, p2 - p1)  # Quake's convention: outward normal
        l = np.linalg.norm(n)
        if l < 1e-9: raise ValueError('degenerate plane')
        n /= l
        out.append((n, float(n @ p0), tex))
    return out

def brush_verts(planes):
    vs = []
    for a, b, c in itertools.combinations(range(len(planes)), 3):
        M = np.array([planes[a][0], planes[b][0], planes[c][0]])
        if abs(np.linalg.det(M)) < 1e-9: continue
        x = np.linalg.solve(M, np.array([planes[a][1], planes[b][1], planes[c][1]]))
        if all(n @ x <= d + 1e-3 for n, d, _ in planes): vs.append(x)
    return np.array(vs)

def wad_names(path):
    data = open(path, 'rb').read()
    magic, n, off = struct.unpack_from('<4sii', data)
    assert magic == b'WAD2', 'not a WAD2'
    names = set()
    for i in range(n):
        name = data[off + i * 32 + 16: off + i * 32 + 32].split(b'\0')[0].decode()
        names.add(name.lower())
    return names

def main():
    args = [a for a in sys.argv[1:]]
    step = 8.0
    if '--step' in args:
        i = args.index('--step'); step = float(args[i + 1]); del args[i:i + 2]
    if not args: print(__doc__); sys.exit(2)
    ents = parse_map(open(args[0]).read())
    world = ents[0]
    errors = []
    brushes = []
    for bi, br in enumerate(world['brushes']):
        try:
            pl = planes_of(br)
            vs = brush_verts(pl)
            if len(vs) < 4: raise ValueError('fewer than 4 corners')
            for k, (n, d, _) in enumerate(pl):
                on = np.abs(vs @ n - d) < 1e-2
                if len(np.unique(np.round(vs[on], 2), axis=0)) < 3: raise ValueError('plane %d adds no face' % k)
            brushes.append((pl, vs.min(0), vs.max(0)))
        except Exception as e:
            errors.append('brush %d: %s' % (bi, e))
    texs = {t.lower() for br in world['brushes'] for _, t in br}
    if len(args) > 1:
        have = wad_names(args[1])
        miss = sorted(texs - have)
        if miss: errors.append('textures missing from wad: ' + ', '.join(miss))
    lo = np.min([b[1] for b in brushes], 0) - 2 * step
    hi = np.max([b[2] for b in brushes], 0) + 2 * step
    dims = np.ceil((hi - lo) / step).astype(int)
    solid = np.zeros(dims, np.uint8)
    axes = [lo[k] + (np.arange(dims[k]) + .5) * step for k in range(3)]
    for pl, bmin, bmax in brushes:
        i0 = np.maximum(((bmin - lo) / step - .5).astype(int), 0); i1 = np.minimum(np.ceil((bmax - lo) / step + .5).astype(int), dims)
        X, Y, Z = np.meshgrid(axes[0][i0[0]:i1[0]], axes[1][i0[1]:i1[1]], axes[2][i0[2]:i1[2]], indexing='ij')
        P = np.stack([X, Y, Z], -1)
        strict = np.ones(X.shape, bool); touch = np.ones(X.shape, bool)
        for n, d, _ in pl:
            v = P @ n
            strict &= v < d - 1e-3; touch &= v < d + 1e-3  # sample points exactly on a shared face count as solid
        sub = solid[i0[0]:i1[0], i0[1]:i1[1], i0[2]:i1[2]]
        if np.any(sub[strict] & 1): errors.append('brushes overlap near %s' % ((bmin + bmax) / 2).round().tolist())
        sub[strict] |= 1; sub[touch & ~strict] |= 2
    # flood fill the air from the outside corner
    out = np.zeros(dims, bool); out[0, 0, 0] = True
    air = solid == 0
    frontier = out.copy()
    while frontier.any():
        g = np.zeros_like(frontier)
        g[1:] |= frontier[:-1]; g[:-1] |= frontier[1:]
        g[:, 1:] |= frontier[:, :-1]; g[:, :-1] |= frontier[:, 1:]
        g[:, :, 1:] |= frontier[:, :, :-1]; g[:, :, :-1] |= frontier[:, :, 1:]
        frontier = g & air & ~out
        out |= frontier
    npoint = 0
    for e in ents[1:]:
        if 'origin' not in e['keys']: continue
        npoint += 1
        o = np.array([float(v) for v in e['keys']['origin'].split()])
        idx = tuple(((o - lo) / step).astype(int))
        if solid[idx] & 1: errors.append('%s at %s is inside a brush' % (e['keys'].get('classname'), o.tolist()))
        elif out[idx]: errors.append('LEAK: %s at %s is reachable from outside' % (e['keys'].get('classname'), o.tolist()))
    inner_air = int((air & ~out).sum() * step ** 3)
    print('%d brushes, %d point entities, %d textures, %d cubic units of enclosed air' % (len(world['brushes']), npoint, len(texs), inner_air))
    for e in errors: print('error:', e)
    if errors: sys.exit(1)
    print('ok')

if __name__ == '__main__':
    main()
