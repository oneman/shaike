#!/usr/bin/env python3
"""Unpack Quake game data and convert it into formats normal tools can open.

    python3 quakex.py SOURCE [SOURCE ...] --out DIR

SOURCE can be a .pak, a .pk3/.kpf/.zip, or a folder (its loose files plus any
pak*.pak / *.pk3 / *.kpf inside it). Later sources override earlier ones, the
same way Quake lets pak1 override pak0.

Everything is written into one tree under DIR. Each original file is kept, and
anything convertible gets a usable version next to it:

    gfx/conback.lmp        -> gfx/conback.png
    gfx.wad                -> gfx.wad_images/*.png
    gfx/palette.lmp        -> gfx/palette.png (16x16 swatch)
    gfx/colormap.lmp       -> gfx/colormap.png (64 light levels x 256 colors)
    maps/e1m1.bsp          -> maps/e1m1/e1m1.obj + .mtl + textures/*.png + entities.txt
    progs/player.mdl       -> progs/player/<frame>.obj + .mtl + skin*.png + frames.txt
    progs/s_explod.spr     -> progs/s_explod/frame*.png
    progs.dat              -> progs.dat.txt (fields, globals, functions of the game code)
    end1.bin               -> end1.txt + end1.ans (DOS quit screen)
    sound/*.wav, music/*.ogg, demos, configs: already usable, copied as-is

Meshes are OBJ, Y-up, in Quake units (1 unit is about 1 inch). Images are
8-bit indexed PNGs using the game's palette, so palette indices survive.

Python 3.8+ standard library only.
"""

import argparse
import io
import os
import re
import struct
import sys
import zipfile
import zlib

# ---------------------------------------------------------------- virtual file system


class VFS:
    """Ordered collection of Quake files; later mounts override earlier ones."""

    def __init__(self):
        self.files = {}   # lower-case path -> (display path, bytes)
        self.origin = {}  # lower-case path -> source name

    def add(self, path, data, source):
        path = path.replace("\\", "/").lstrip("/")
        self.files[path.lower()] = (path, data)
        self.origin[path.lower()] = source

    def get(self, path):
        hit = self.files.get(path.lower())
        return hit[1] if hit else None

    def mount(self, src):
        if os.path.isdir(src):
            self._mount_dir(src)
        else:
            with open(src, "rb") as f:
                data = f.read()
            self.mount_blob(os.path.basename(src), data)

    def mount_blob(self, name, data):
        if data[:4] == b"PACK":
            for path, blob in read_pak(data):
                self.add(path, blob, name)
        elif data[:4] == b"PK\x03\x04":
            with zipfile.ZipFile(io.BytesIO(data)) as z:
                for info in z.infolist():
                    if not info.is_dir():
                        self.add(info.filename, z.read(info), name)
        else:
            raise ValueError(f"{name}: not a .pak or zip-style archive")

    def _mount_dir(self, root):
        archives, loose = [], []
        for dirpath, _, names in os.walk(root):
            for n in names:
                full = os.path.join(dirpath, n)
                rel = os.path.relpath(full, root).replace(os.sep, "/")
                if n.lower().endswith((".pak", ".pk3", ".kpf")):
                    archives.append(full)
                else:
                    loose.append((rel, full))
        for rel, full in loose:
            with open(full, "rb") as f:
                self.add(rel, f.read(), root)
        # pak0 < pak1 < ... < pak10, then pk3/kpf alphabetically
        def order(p):
            n = os.path.basename(p).lower()
            m = re.match(r"pak(\d+)\.pak$", n)
            return (0, int(m.group(1)), "") if m else (1, 0, n)
        for p in sorted(archives, key=order):
            self.mount(p)


def read_pak(data):
    magic, ofs, size = struct.unpack_from("<4sii", data)
    if magic != b"PACK" or size % 64 or ofs + size > len(data):
        raise ValueError("bad .pak header")
    for i in range(size // 64):
        name, fofs, flen = struct.unpack_from("<56sii", data, ofs + i * 64)
        name = name.split(b"\0")[0].decode("latin-1")
        if fofs < 0 or flen < 0 or fofs + flen > len(data):
            raise ValueError(f"bad .pak entry {name!r}")
        yield name, data[fofs:fofs + flen]


def safe_path(root, rel):
    parts = [p for p in rel.replace("\\", "/").split("/") if p not in ("", ".")]
    if not parts or ".." in parts or ":" in parts[0]:
        raise ValueError(f"refusing unsafe path {rel!r}")
    return os.path.join(root, *parts)


def write(root, rel, data):
    path = safe_path(root, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    mode = "w" if isinstance(data, str) else "wb"
    with open(path, mode, **({"encoding": "utf-8", "newline": "\n"} if mode == "w" else {})) as f:
        f.write(data)


# ---------------------------------------------------------------- images


def png(width, height, pixels, palette, transparent=None):
    """8-bit indexed PNG. `transparent` = palette index to make see-through."""
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))
    rows = b"".join(b"\0" + pixels[y * width:(y + 1) * width] for y in range(height))
    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
    out += chunk(b"PLTE", palette)
    if transparent is not None:
        out += chunk(b"tRNS", b"\xff" * transparent + b"\0")
    out += chunk(b"IDAT", zlib.compress(rows, 9))
    return out + chunk(b"IEND", b"")


def safe_name(name):
    name = name.replace("*", "star_")
    name = re.sub(r"[^A-Za-z0-9_+{}\-]", "_", name)
    return name or "unnamed"


# ---------------------------------------------------------------- 2D graphics


def conv_lmp(path, data, pal):
    base = path[:-4]
    low = os.path.basename(path).lower()
    if low == "palette.lmp" and len(data) >= 768:
        px = bytes((y // 8) * 16 + (x // 8) for y in range(128) for x in range(128))
        return {base + ".png": png(128, 128, px, data[:768])}
    if low == "colormap.lmp" and len(data) >= 64 * 256:
        return {base + ".png": png(256, 64, data[:64 * 256], pal)}
    if len(data) >= 8:
        w, h = struct.unpack_from("<ii", data)
        if 0 < w <= 4096 and 0 < h <= 4096 and len(data) == 8 + w * h:
            return {base + ".png": png(w, h, data[8:], pal, transparent=255)}
    return {}


def conv_wad(path, data, pal):
    magic, n, ofs = struct.unpack_from("<4sii", data)
    if magic not in (b"WAD2", b"WAD3"):
        return {}
    out, folder = {}, path + "_images/"
    for i in range(n):
        fpos, dsize, size, typ, comp, _, name = struct.unpack_from("<iiiBBH16s", data, ofs + i * 32)
        name = safe_name(name.split(b"\0")[0].decode("latin-1").lower())
        lump = data[fpos:fpos + size]
        if comp:
            continue
        if typ == 0x42 and len(lump) >= 8:            # qpic
            w, h = struct.unpack_from("<ii", lump)
            if len(lump) >= 8 + w * h:
                out[folder + name + ".png"] = png(w, h, lump[8:8 + w * h], pal, 255)
        elif typ == 0x44 and size == 128 * 128:       # conchars: raw 128x128 font
            out[folder + name + ".png"] = png(128, 128, lump, pal, 0)
        elif typ == 0x44:                             # miptex
            got = miptex_png(lump, pal)
            if got:
                out[folder + name + ".png"] = got[2]
        elif typ == 0x40 and size >= 768:
            out[folder + name + ".pal"] = lump[:768]
    return out


def miptex_png(blob, pal):
    """Returns (name, (w, h), png bytes) or None for a miptex with no pixels."""
    if len(blob) < 40:
        return None
    name, w, h, o0 = struct.unpack_from("<16sIII", blob)
    name = name.split(b"\0")[0].decode("latin-1")
    if not (0 < w <= 4096 and 0 < h <= 4096) or o0 == 0 or o0 + w * h > len(blob):
        return None
    trans = 255 if name.startswith("{") else None
    return name, (w, h), png(w, h, blob[o0:o0 + w * h], pal, trans)


def conv_spr(path, data, pal):
    if data[:4] != b"IDSP":
        return {}
    ver, typ, radius, maxw, maxh, nframes, beam, sync = struct.unpack_from("<iifiiifi", data, 4)
    if ver != 1:
        return {}
    pos, out, folder, k = 36, {}, path[:-4] + "/", 0

    def single(pos):
        ox, oy, w, h = struct.unpack_from("<iiii", data, pos)
        pos += 16
        return pos + w * h, png(w, h, data[pos:pos + w * h], pal, 255)

    for i in range(nframes):
        ftype = struct.unpack_from("<i", data, pos)[0]
        pos += 4
        if ftype == 0:
            pos, img = single(pos)
            out[f"{folder}frame{k:02d}.png"] = img
            k += 1
        else:
            cnt = struct.unpack_from("<i", data, pos)[0]
            pos += 4 + 4 * cnt
            for _ in range(cnt):
                pos, img = single(pos)
                out[f"{folder}frame{k:02d}.png"] = img
                k += 1
    return out


# ---------------------------------------------------------------- 3D


def yup(v):
    """Quake is Z-up; OBJ convention is Y-up. A rotation, so handedness is kept."""
    x, y, z = v
    return (x, z, -y)


def fmt(f):
    s = f"{f:.4f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


BSP_LUMPS = 15


def conv_bsp(path, data, pal):
    ver = data[:4]
    if ver == struct.pack("<i", 29):
        wide = False
    elif ver in (b"BSP2", b"2PSB"):
        wide = True
    else:
        return {}
    lumps = [struct.unpack_from("<ii", data, 4 + 8 * i) for i in range(BSP_LUMPS)]

    def lump(i):
        o, n = lumps[i]
        return data[o:o + n]

    name = os.path.basename(path)[:-4]
    folder = path[:-4] + "/"
    out = {}

    # entities: the map's things (monsters, lights, doors, spawn points) as text
    ents = lump(0).split(b"\0")[0].decode("latin-1")
    out[folder + "entities.txt"] = ents

    planes = [struct.unpack_from("<4f", lump(1), i) for i in range(0, len(lump(1)), 20)]
    verts = [struct.unpack_from("<3f", lump(3), i) for i in range(0, len(lump(3)), 12)]
    texinfo = [struct.unpack_from("<8fii", lump(6), i) for i in range(0, len(lump(6)), 40)]
    if wide:
        edges = [struct.unpack_from("<II", lump(12), i) for i in range(0, len(lump(12)), 8)]
        fsize, ffmt = 28, "<iiiii"
    else:
        edges = [struct.unpack_from("<HH", lump(12), i) for i in range(0, len(lump(12)), 4)]
        fsize, ffmt = 20, "<HHiHH"
    surfedges = struct.unpack(f"<{len(lump(13)) // 4}i", lump(13))
    faces = [struct.unpack_from(ffmt, lump(7), i) for i in range(0, len(lump(7)), fsize)]
    models = [struct.unpack_from("<9f4i3i", lump(14), i) for i in range(0, len(lump(14)), 64)]

    # textures
    tex = lump(2)
    texnames, texsize = [], []
    used = set()
    if len(tex) >= 4:
        count = struct.unpack_from("<i", tex)[0]
        offs = struct.unpack_from(f"<{count}i", tex, 4)
        for o in offs:
            if o < 0:
                texnames.append(None); texsize.append((64, 64)); continue
            raw = tex[o:]
            tname, w, h = struct.unpack_from("<16sII", raw)
            tname = tname.split(b"\0")[0].decode("latin-1")
            mat = safe_name(tname)
            while mat in used:
                mat += "_"
            used.add(mat)
            texnames.append(mat); texsize.append((w or 64, h or 64))
            got = miptex_png(raw, pal)
            if got:
                out[f"{folder}textures/{mat}.png"] = got[2]

    mtl = [f"# materials for {name}.obj"]
    for i, mat in enumerate(texnames):
        if mat is None:
            continue
        mtl += [f"newmtl {mat}", "Kd 1 1 1"]
        if f"{folder}textures/{mat}.png" in out:
            mtl.append(f"map_Kd textures/{mat}.png")
            if mat.startswith("{"):
                mtl.append(f"map_d textures/{mat}.png")
        mtl.append("")
    out[folder + name + ".mtl"] = "\n".join(mtl)

    obj = [f"# {path} converted by quakex.py (Y-up, Quake units)", f"mtllib {name}.mtl"]
    obj += ["v " + " ".join(fmt(c) for c in yup(v)) for v in verts]
    vt_lines, face_lines = [], []
    vt_count = 0
    for mi, m in enumerate(models):
        firstface, numfaces = m[14], m[15]
        face_lines.append("o world" if mi == 0 else f"o model_{mi}")
        by_mat = {}
        for fi in range(firstface, firstface + numfaces):
            planenum, side, firstedge, numedges, ti = faces[fi][:5]
            idx = []
            for se in surfedges[firstedge:firstedge + numedges]:
                idx.append(edges[se][0] if se >= 0 else edges[-se][1])
            if len(idx) < 3:
                continue
            # make the winding counter-clockwise when seen from the front, as OBJ expects
            nx, ny, nz, _ = planes[planenum]
            if side:
                nx, ny, nz = -nx, -ny, -nz
            p = [verts[i] for i in idx]
            newell = [0.0, 0.0, 0.0]
            for a, b in zip(p, p[1:] + p[:1]):
                newell[0] += (a[1] - b[1]) * (a[2] + b[2])
                newell[1] += (a[2] - b[2]) * (a[0] + b[0])
                newell[2] += (a[0] - b[0]) * (a[1] + b[1])
            if newell[0] * nx + newell[1] * ny + newell[2] * nz < 0:
                idx.reverse()
            s0, s1, s2, s3, t0, t1, t2, t3, miptex, _flags = texinfo[ti]
            w, h = texsize[miptex] if 0 <= miptex < len(texsize) else (64, 64)
            refs = []
            for i in idx:
                x, y, z = verts[i]
                u = (x * s0 + y * s1 + z * s2 + s3) / w
                v = (x * t0 + y * t1 + z * t2 + t3) / h
                vt_lines.append(f"vt {fmt(u)} {fmt(-v)}")
                vt_count += 1
                refs.append(f"{i + 1}/{vt_count}")
            mat = texnames[miptex] if 0 <= miptex < len(texnames) else None
            by_mat.setdefault(mat or "missing", []).append("f " + " ".join(refs))
        for mat, fl in by_mat.items():
            face_lines.append(f"usemtl {mat}")
            face_lines += fl
    out[folder + name + ".obj"] = "\n".join(obj + vt_lines + face_lines) + "\n"
    return out


def conv_mdl(path, data, pal, all_frames=False):
    if data[:4] != b"IDPO":
        return {}
    (ver, sx, sy, sz, tx, ty, tz, radius, ex, ey, ez, nskins, sw, sh,
     nverts, ntris, nframes, sync, flags, size) = struct.unpack_from("<i10f8if", data, 4)
    if ver != 6:
        return {}
    pos = 84
    folder = path[:-4] + "/"
    name = os.path.basename(path)[:-4]
    out, skins = {}, []
    for i in range(nskins):
        group = struct.unpack_from("<i", data, pos)[0]
        pos += 4
        if group == 0:
            out[f"{folder}skin{i}.png"] = png(sw, sh, data[pos:pos + sw * sh], pal)
            skins.append(f"skin{i}.png")
            pos += sw * sh
        else:
            cnt = struct.unpack_from("<i", data, pos)[0]
            pos += 4 + 4 * cnt
            for j in range(cnt):
                out[f"{folder}skin{i}_{j}.png"] = png(sw, sh, data[pos:pos + sw * sh], pal)
                skins.append(f"skin{i}_{j}.png")
                pos += sw * sh
    st = [struct.unpack_from("<iii", data, pos + 12 * i) for i in range(nverts)]
    pos += 12 * nverts
    tris = [struct.unpack_from("<4i", data, pos + 16 * i) for i in range(ntris)]
    pos += 16 * ntris

    frames = []  # (name, [(x,y,z)...])

    def simple(pos):
        fname = data[pos + 8:pos + 24].split(b"\0")[0].decode("latin-1")
        pos += 24
        raw = data[pos:pos + 4 * nverts]
        pts = [(raw[4 * k] * sx + tx, raw[4 * k + 1] * sy + ty, raw[4 * k + 2] * sz + tz) for k in range(nverts)]
        return pos + 4 * nverts, (fname, pts)

    for _ in range(nframes):
        ftype = struct.unpack_from("<i", data, pos)[0]
        pos += 4
        if ftype == 0:
            pos, fr = simple(pos)
            frames.append(fr)
        else:
            cnt = struct.unpack_from("<i", data, pos)[0]
            pos += 4 + 8 + 4 * cnt
            for _ in range(cnt):
                pos, fr = simple(pos)
                frames.append(fr)

    mtl = []
    for s in skins:
        mtl += [f"newmtl {s[:-4]}", "Kd 1 1 1", f"map_Kd {s}", ""]
    out[folder + name + ".mtl"] = "\n".join(mtl)
    out[folder + "frames.txt"] = "\n".join(f"{i:3d} {fr[0]}" for i, fr in enumerate(frames)) + "\n"

    # UVs: vertices on the skin seam use the right half of the skin for back-facing triangles
    vts = [f"vt {fmt((s + 0.5) / sw)} {fmt(1 - (t + 0.5) / sh)}" for _, s, t in st]
    vts += [f"vt {fmt((s + sw / 2 + 0.5) / sw)} {fmt(1 - (t + 0.5) / sh)}" for _, s, t in st]
    flines = []
    for front, a, b, c in tris:
        refs = []
        for v in (c, b, a):  # Quake winds clockwise; OBJ wants counter-clockwise
            uv = v + 1 + (nverts if (not front and st[v][0]) else 0)
            refs.append(f"{v + 1}/{uv}")
        flines.append("f " + " ".join(refs))

    seen = set()
    for i, (fname, pts) in enumerate(frames if all_frames else frames[:1]):
        fn = safe_name(fname) or f"frame{i}"
        while fn in seen:
            fn += "_"
        seen.add(fn)
        lines = [f"# {path} frame {i} '{fname}' (Y-up, Quake units)", f"mtllib {name}.mtl"]
        lines += ["v " + " ".join(fmt(c) for c in yup(p)) for p in pts]
        lines += vts
        if skins:
            lines.append(f"usemtl {skins[0][:-4]}")
        lines += flines
        out[f"{folder}{fn}.obj"] = "\n".join(lines) + "\n"
    return out


# ---------------------------------------------------------------- misc


def conv_endscreen(path, data, pal):
    """end1.bin/end2.bin: the 80x25 DOS text screen shown on quit."""
    if len(data) != 4000:
        return {}
    chars = data[0::2]
    attrs = data[1::2]
    text = "\n".join(chars[r * 80:(r + 1) * 80].decode("cp437").rstrip() for r in range(25)) + "\n"
    ansi_fg = [30, 34, 32, 36, 31, 35, 33, 37]
    rows = []
    for r in range(25):
        line, last = [], None
        for c in range(80):
            a = attrs[r * 80 + c]
            if a != last:
                fg, bg, bright = a & 7, (a >> 4) & 7, a & 8
                line.append(f"\x1b[0;{ansi_fg[fg]};{ansi_fg[bg] + 10}{';1' if bright else ''}m")
                last = a
            line.append(bytes([chars[r * 80 + c]]).decode("cp437"))
        rows.append("".join(line) + "\x1b[0m")
    base = path[:-4]
    return {base + ".txt": text, base + ".ans": "\n".join(rows) + "\n"}


QC_TYPES = ["void", "string", "float", "vector", "entity", "field", "function", "pointer"]


def conv_progs(path, data, pal):
    """progs.dat is the compiled QuakeC game code. Dump its symbol tables."""
    if len(data) < 60:
        return {}
    h = struct.unpack_from("<15i", data)
    version = h[0]
    if version != 6:
        return {}
    (ofs_st, n_st, ofs_gd, n_gd, ofs_fd, n_fd, ofs_fn, n_fn, ofs_str, n_str, ofs_gl, n_gl, ent_fields) = h[2:]
    strings = data[ofs_str:ofs_str + n_str]

    def s(i):
        return strings[i:strings.index(b"\0", i)].decode("latin-1") if 0 <= i < len(strings) else "?"

    def defs(ofs, n):
        for i in range(n):
            typ, o, nm = struct.unpack_from("<HHi", data, ofs + 8 * i)
            yield QC_TYPES[typ & 0x7FFF] if (typ & 0x7FFF) < len(QC_TYPES) else str(typ), o, s(nm)

    lines = [f"# {path}: QuakeC bytecode v{version}, {n_st} statements, {n_fn} functions,",
             f"# {ent_fields} words of per-entity fields. This is the game logic (monsters, weapons, rules).", "",
             "## Entity fields (the per-entity state the server keeps and partly sends to clients)"]
    lines += [f"  .{t:<8} {n}  (offset {o})" for t, o, n in defs(ofs_fd, n_fd) if n]
    lines += ["", "## Functions (name, source file, parameter count)"]
    for i in range(n_fn):
        first, parm, loc, prof, nm, fl, np = struct.unpack_from("<7i", data, ofs_fn + 36 * i)
        kind = f"builtin #{-first}" if first < 0 else f"statement {first}"
        lines.append(f"  {s(nm):<32} {s(fl):<16} params={np:<2} {kind}")
    lines += ["", "## Globals"]
    lines += [f"  {t:<8} {n}" for t, o, n in defs(ofs_gd, n_gd) if n and not n.startswith("IMMEDIATE")]
    return {path + ".txt": "\n".join(lines) + "\n"}


# ---------------------------------------------------------------- driver


CONVERTERS = {".lmp": conv_lmp, ".wad": conv_wad, ".spr": conv_spr, ".bsp": conv_bsp,
              ".mdl": conv_mdl, ".bin": conv_endscreen, ".dat": conv_progs}


def run(sources, out_dir, raw_only=False, all_frames=False, palette_file=None, quiet=False):
    vfs = VFS()
    for src in sources:
        vfs.mount(src)
    pal = None
    if palette_file:
        with open(palette_file, "rb") as f:
            pal = f.read()[:768]
    else:
        pal = (vfs.get("gfx/palette.lmp") or b"")[:768] or None
    stats = {"files": 0, "converted": 0, "failed": 0}
    for key in sorted(vfs.files):
        path, data = vfs.files[key]
        write(out_dir, path, data)
        stats["files"] += 1
        if raw_only:
            continue
        ext = os.path.splitext(key)[1]
        fn = CONVERTERS.get(ext)
        if not fn:
            continue
        if pal is None and ext in (".lmp", ".wad", ".spr", ".bsp", ".mdl"):
            print(f"skip {path}: no palette (gfx/palette.lmp not found; use --palette)", file=sys.stderr)
            continue
        try:
            made = fn(path, data, pal, all_frames) if fn is conv_mdl else fn(path, data, pal)
        except (struct.error, ValueError, IndexError, UnicodeDecodeError) as e:
            print(f"could not convert {path}: {e}", file=sys.stderr)
            stats["failed"] += 1
            continue
        for rel, blob in made.items():
            write(out_dir, rel, blob)
        if made:
            stats["converted"] += 1
            if not quiet:
                print(f"{path} -> {len(made)} file(s)")
    print(f"done: {stats['files']} files unpacked, {stats['converted']} converted, "
          f"{stats['failed']} failed, into {out_dir}")
    return stats


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("sources", nargs="+", help=".pak / .pk3 / .kpf / .zip files or folders, lowest priority first")
    p.add_argument("--out", required=True, help="output folder")
    p.add_argument("--list", action="store_true", help="only list the files, don't write anything")
    p.add_argument("--raw-only", action="store_true", help="unpack files without converting")
    p.add_argument("--all-frames", action="store_true", help="write every animation frame of models as OBJ")
    p.add_argument("--palette", help="palette.lmp to use if the sources don't contain gfx/palette.lmp")
    p.add_argument("-q", "--quiet", action="store_true")
    a = p.parse_args(argv)
    if a.list:
        vfs = VFS()
        for s in a.sources:
            vfs.mount(s)
        for key in sorted(vfs.files):
            path, data = vfs.files[key]
            print(f"{len(data):>10}  {path}  ({vfs.origin[key]})")
        return 0
    st = run(a.sources, a.out, a.raw_only, a.all_frames, a.palette, a.quiet)
    return 1 if st["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
