#!/usr/bin/env python3
"""Sanity-check a Blockout .map (and optional .wad) without a BSP compiler.

- every brush is a closed axis-aligned box (6 planes, min < max)
- every texture the map uses is in the wad
- no leaks: a flood fill from outside the map never reaches a point entity

usage: check_map.py level.map [blockout.wad]
"""
import re, struct, sys, bisect

def parse_map(text):
    ents, cur, brush = [], None, None
    for raw in text.splitlines():
        line = raw.split('//')[0].strip()
        if not line:
            continue
        if line == '{':
            if cur is None:
                cur = {'keys': {}, 'brushes': []}
            else:
                brush = []
        elif line == '}':
            if brush is not None:
                cur['brushes'].append(brush); brush = None
            else:
                ents.append(cur); cur = None
        elif line.startswith('"'):
            k, v = re.findall(r'"([^"]*)"', line)[:2]
            cur['keys'][k] = v
        elif line.startswith('('):
            nums = re.findall(r'\(([^)]*)\)', line)
            pts = [tuple(float(x) for x in n.split()) for n in nums]
            tex = line.rsplit(')', 1)[1].split()[0]
            brush.append((pts, tex))
    return ents

def brush_box(planes):
    if len(planes) != 6:
        raise ValueError('brush has %d planes' % len(planes))
    lo, hi = [None] * 3, [None] * 3
    for (p0, p1, p2), _ in planes:
        a = [p2[i] - p0[i] for i in range(3)]
        b = [p1[i] - p0[i] for i in range(3)]
        n = [a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]]
        axis = [i for i in range(3) if n[i] != 0]
        if len(axis) != 1:
            raise ValueError('plane is not axis aligned')
        k = axis[0]
        if n[k] < 0: lo[k] = p0[k]
        else: hi[k] = p0[k]
    if None in lo or None in hi or any(lo[i] >= hi[i] for i in range(3)):
        raise ValueError('not a closed box: %s %s' % (lo, hi))
    return lo, hi

def wad_names(path):
    data = open(path, 'rb').read()
    magic, n, off = struct.unpack_from('<4sii', data)
    assert magic == b'WAD2', 'not a WAD2'
    names = set()
    for i in range(n):
        pos, dsize, size, typ, comp, _, name = struct.unpack_from('<iiibbh16s', data, off + i * 32)
        name = name.split(b'\0')[0].decode()
        mname, w, h = struct.unpack_from('<16sII', data, pos)
        assert typ == 0x44 and w % 16 == 0 and h % 16 == 0, name
        names.add(name.lower())
    return names

def leak_check(boxes, points):
    cs = [sorted({c for lo, hi in boxes for c in (lo[k], hi[k])}) for k in range(3)]
    cs = [[c[0] - 64] + c + [c[-1] + 64] for c in cs]
    n = [len(c) - 1 for c in cs]
    solid = bytearray(n[0] * n[1] * n[2])
    idx = lambda x, y, z: x + n[0] * (y + n[1] * z)
    for lo, hi in boxes:
        r = [(cs[k].index(lo[k]), cs[k].index(hi[k])) for k in range(3)]
        for z in range(*r[2]):
            for y in range(*r[1]):
                for x in range(*r[0]):
                    solid[idx(x, y, z)] = 1
    seen = bytearray(len(solid)); stack = [(0, 0, 0)]; seen[0] = 1
    while stack:
        x, y, z = stack.pop()
        for dx, dy, dz in ((1,0,0),(-1,0,0),(0,1,0),(0,-1,0),(0,0,1),(0,0,-1)):
            X, Y, Z = x + dx, y + dy, z + dz
            if 0 <= X < n[0] and 0 <= Y < n[1] and 0 <= Z < n[2]:
                i = idx(X, Y, Z)
                if not seen[i] and not solid[i]:
                    seen[i] = 1; stack.append((X, Y, Z))
    leaks = []
    for name, p in points:
        c = [bisect.bisect_right(cs[k], p[k]) - 1 for k in range(3)]
        if seen[idx(*c)]:
            leaks.append(name)
        elif solid[idx(*c)]:
            leaks.append(name + ' (inside solid)')
    return leaks

def main():
    ents = parse_map(open(sys.argv[1]).read())
    world = ents[0]
    assert world['keys'].get('classname') == 'worldspawn', 'first entity must be worldspawn'
    boxes = [brush_box(b) for b in world['brushes']]
    texs = {t.lower() for b in world['brushes'] for _, t in b}
    points = [(e['keys']['classname'], [float(v) for v in e['keys']['origin'].split()]) for e in ents[1:] if 'origin' in e['keys']]
    print('%d brushes, %d entities, textures: %s' % (len(boxes), len(points), ', '.join(sorted(texs))))
    ok = True
    if len(sys.argv) > 2:
        missing = texs - wad_names(sys.argv[2])
        print('wad: ' + ('all textures present' if not missing else 'MISSING ' + ', '.join(missing)))
        ok &= not missing
    leaks = leak_check(boxes, points)
    print('leak check: ' + ('sealed' if not leaks else 'LEAKS at ' + ', '.join(leaks)))
    ok &= not leaks
    if not any(n == 'info_player_start' for n, _ in points):
        print('warning: no info_player_start'); ok = False
    sys.exit(0 if ok else 1)

if __name__ == '__main__':
    main()
