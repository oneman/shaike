#!/usr/bin/env python3
"""Read Steam depot cache chunk stores (.csm index + .csd data) and rebuild files.

Steam writes these pairs when you back up a game ("Backup and restore") and on
retail discs: <depot>_depotcache_<N>.csm / .csd, usually next to a sku.sis.

  .csm  "SCFS" index. 20-byte header, then one 36-byte record per chunk.
  .csd  The chunk bodies back to back, each compressed (VZip/LZMA, VZstd, or
        PKZip) and, if the store is flagged encrypted, AES-256 encrypted with
        the depot key.

A chunk store is only a bag of chunks keyed by SHA-1. Which chunks make up
which file, at which offset, and the file names, live in the depot *manifest*
(Steam/depotcache/<depot>_<manifestid>.manifest on a machine that has the game
installed). Without it you can still decompress and verify every chunk, but
not rebuild named files.

Usage:
  depotcache.py info     2311_depotcache_1.csm
  depotcache.py list     2311_depotcache_1.csm [--csv]
  depotcache.py dump     2311_depotcache_1.csm --out chunks/ [--key HEX]
  depotcache.py concat   2311_depotcache_1.csm --out stream.bin [--key HEX]
  depotcache.py manifest 2311_123456789.manifest [--key HEX]
  depotcache.py extract  2311_depotcache_*.csm --manifest M --out game/ [--key HEX]

Standard library only, except: `cryptography` for encrypted stores or
encrypted manifest file names, and `zstandard` (or Python 3.14+) for VZstd.
"""

import argparse
import base64
import glob
import hashlib
import io
import lzma
import os
import struct
import sys
import zipfile
import zlib

CSM_MAGIC = b"SCFS"
CSM_HEADER = struct.Struct("<4sIIII")      # magic, version, flags, depot id, chunk count
CSM_RECORD = struct.Struct("<20sQII")      # sha1, csd offset, uncompressed size, stored size
FLAG_PLAIN = 2
FLAG_ENCRYPTED = 3

# ---------------------------------------------------------------- chunk store


class ChunkStore:
    def __init__(self, csm_path, csd_path=None):
        self.csm_path = csm_path
        self.csd_path = csd_path or os.path.splitext(csm_path)[0] + ".csd"
        with open(csm_path, "rb") as f:
            data = f.read()
        if len(data) < CSM_HEADER.size:
            raise ValueError(f"{csm_path}: too short for a .csm header")
        magic, self.version, self.flags, self.depot, count = CSM_HEADER.unpack_from(data)
        if magic != CSM_MAGIC:
            raise ValueError(f"{csm_path}: not a .csm file (magic {magic!r})")
        need = CSM_HEADER.size + count * CSM_RECORD.size
        if len(data) < need:
            raise ValueError(f"{csm_path}: header says {count} chunks but file is truncated")
        self.chunks = []  # (sha, offset, size_original, size_stored)
        for i in range(count):
            self.chunks.append(CSM_RECORD.unpack_from(data, CSM_HEADER.size + i * CSM_RECORD.size))
        self.by_sha = {c[0]: c for c in self.chunks}

    @property
    def encrypted(self):
        return self.flags == FLAG_ENCRYPTED

    def has_csd(self):
        return os.path.exists(self.csd_path)

    def read_stored(self, sha):
        _, off, _, stored = self.by_sha[sha]
        with open(self.csd_path, "rb") as f:
            f.seek(off)
            blob = f.read(stored)
        if len(blob) != stored:
            raise IOError(f"{self.csd_path}: short read at offset {off} (file truncated?)")
        return blob

    def read_chunk(self, sha, key=None):
        """Return the verified, decompressed bytes of one chunk."""
        _, _, size, _ = self.by_sha[sha]
        blob = self.read_stored(sha)
        if self.encrypted:
            if key is None:
                raise ValueError("this chunk store is encrypted; pass --key with the depot key")
            blob = aes_decrypt(blob, key)
        out = decompress(blob, size)
        if hashlib.sha1(out).digest() != sha:
            raise ValueError(f"chunk {sha.hex()}: SHA-1 mismatch after decompression")
        return out


# ---------------------------------------------------------------- crypto / compression


def aes_decrypt(blob, key):
    """Steam symmetric decrypt: AES-256-ECB(first 16 bytes) = IV, then AES-256-CBC + PKCS7."""
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
        from cryptography.hazmat.primitives import padding
    except ImportError:
        sys.exit("decrypting needs the 'cryptography' package: pip install cryptography")
    ecb = Cipher(algorithms.AES(key), modes.ECB()).decryptor()
    iv = ecb.update(blob[:16]) + ecb.finalize()
    cbc = Cipher(algorithms.AES(key), modes.CBC(iv)).decryptor()
    padded = cbc.update(blob[16:]) + cbc.finalize()
    unpad = padding.PKCS7(128).unpadder()
    return unpad.update(padded) + unpad.finalize()


def _zstd_decompress(data):
    try:
        from compression import zstd  # Python 3.14+
        d = zstd.ZstdDecompressor()
        return d.decompress(data)
    except ImportError:
        pass
    try:
        import zstandard
    except ImportError:
        sys.exit("VZstd chunk found; needs Python 3.14+ or: pip install zstandard")
    return zstandard.ZstdDecompressor().decompressobj().decompress(data)


def decompress(blob, size):
    if blob[:3] == b"VZa":
        # 'VZa' + u32 + 5 LZMA props + raw LZMA1 stream + u32 crc + u32 size + 'zv'
        props = blob[7:12]
        filt = lzma._decode_filter_properties(lzma.FILTER_LZMA1, props)
        out = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[filt]).decompress(blob[12:], size)
        return out[:size]
    if blob[:4] == b"VSZa":
        # 'VSZa' + u32 crc + zstd frame + footer
        return _zstd_decompress(blob[8:])[:size]
    if blob[:4] == b"PK\x03\x04":
        with zipfile.ZipFile(io.BytesIO(blob)) as z:
            return z.read(z.infolist()[0])[:size]
    if len(blob) == size:
        return blob  # stored uncompressed
    raise ValueError(f"unknown chunk encoding (starts {blob[:4].hex()})")


# ---------------------------------------------------------------- manifest

MANIFEST_PAYLOAD = 0x71F617D0
MANIFEST_METADATA = 0x1F4812BE
MANIFEST_SIGNATURE = 0x1B81B817
MANIFEST_END = 0x32C415AB
FILE_FLAG_DIRECTORY = 64


def _varint(buf, i):
    shift = val = 0
    while True:
        b = buf[i]
        i += 1
        val |= (b & 0x7F) << shift
        if b < 0x80:
            return val, i
        shift += 7


def pb_fields(buf):
    """Minimal protobuf reader: yields (field_number, value) pairs."""
    i = 0
    while i < len(buf):
        tag, i = _varint(buf, i)
        num, wt = tag >> 3, tag & 7
        if wt == 0:
            v, i = _varint(buf, i)
        elif wt == 1:
            v = struct.unpack_from("<Q", buf, i)[0]; i += 8
        elif wt == 2:
            n, i = _varint(buf, i)
            v = bytes(buf[i:i + n]); i += n
        elif wt == 5:
            v = struct.unpack_from("<I", buf, i)[0]; i += 4
        else:
            raise ValueError(f"unsupported protobuf wire type {wt}")
        yield num, v


class Manifest:
    def __init__(self, path, key=None):
        with open(path, "rb") as f:
            data = f.read()
        if data[:4] == b"PK\x03\x04":  # CDN form: zip with one member
            with zipfile.ZipFile(io.BytesIO(data)) as z:
                data = z.read(z.infolist()[0])
        self.depot = self.gid = self.created = None
        self.filenames_encrypted = False
        payload = None
        i = 0
        while i + 8 <= len(data):
            magic, n = struct.unpack_from("<II", data, i)
            if magic == MANIFEST_END:
                break
            body = data[i + 8:i + 8 + n]
            i += 8 + n
            if magic == MANIFEST_PAYLOAD:
                payload = body
            elif magic == MANIFEST_METADATA:
                for num, v in pb_fields(body):
                    if num == 1: self.depot = v
                    elif num == 2: self.gid = v
                    elif num == 3: self.created = v
                    elif num == 4: self.filenames_encrypted = bool(v)
            elif magic != MANIFEST_SIGNATURE:
                raise ValueError(f"{path}: unknown manifest section 0x{magic:08x}")
        if payload is None:
            raise ValueError(f"{path}: no file list found; is this a depot manifest?")
        self.files = []
        for num, v in pb_fields(payload):
            if num == 1:
                self.files.append(self._file(v))
        if self.filenames_encrypted:
            if key is None:
                raise ValueError("manifest file names are encrypted; pass --key with the depot key")
            for f in self.files:
                raw = aes_decrypt(base64.b64decode(f["name"]), key)
                f["name"] = raw.rstrip(b"\0").decode("utf-8", "replace")
        for f in self.files:
            f["name"] = f["name"].replace("\\", "/")

    @staticmethod
    def _file(buf):
        f = {"name": "", "size": 0, "flags": 0, "chunks": [], "link": None}
        for num, v in pb_fields(buf):
            if num == 1: f["name"] = v.decode("utf-8", "replace")
            elif num == 2: f["size"] = v
            elif num == 3: f["flags"] = v
            elif num == 6:
                c = {"sha": b"", "offset": 0, "size": 0}
                for cn, cv in pb_fields(v):
                    if cn == 1: c["sha"] = cv
                    elif cn == 3: c["offset"] = cv
                    elif cn == 4: c["size"] = cv
                f["chunks"].append(c)
            elif num == 7: f["link"] = v.decode("utf-8", "replace")
        return f


def safe_join(root, name):
    parts = [p for p in name.split("/") if p not in ("", ".")]
    if not parts or ".." in parts or ":" in parts[0]:
        raise ValueError(f"refusing unsafe path in manifest: {name!r}")
    return os.path.join(root, *parts)


# ---------------------------------------------------------------- commands


def parse_key(s):
    if s is None:
        return None
    key = bytes.fromhex(s.strip())
    if len(key) != 32:
        sys.exit("depot key must be 32 bytes (64 hex digits)")
    return key


def human(n):
    for unit in ("B", "KiB", "MiB", "GiB"):
        if n < 1024 or unit == "GiB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024


def cmd_info(a):
    s = ChunkStore(a.csm, a.csd)
    stored = sum(c[3] for c in s.chunks)
    orig = sum(c[2] for c in s.chunks)
    end = max((c[1] + c[3] for c in s.chunks), default=0)
    print(f"file          {s.csm_path}")
    print(f"depot         {s.depot}")
    print(f"version       {s.version}")
    print(f"flags         {s.flags} ({'encrypted, needs depot key' if s.encrypted else 'not encrypted' if s.flags == FLAG_PLAIN else 'unknown'})")
    print(f"chunks        {len(s.chunks)}")
    print(f"data stored   {human(stored)} in .csd (expected .csd size {end} bytes)")
    print(f"data original {human(orig)} after decompression")
    if s.has_csd():
        actual = os.path.getsize(s.csd_path)
        print(f".csd          {s.csd_path} ({actual} bytes{'' if actual >= end else ', TRUNCATED'})")
    else:
        print(f".csd          not found at {s.csd_path}")


def cmd_list(a):
    s = ChunkStore(a.csm, a.csd)
    sep = "," if a.csv else "  "
    print(sep.join(["sha1", "offset", "size", "stored"]))
    for sha, off, size, stored in s.chunks:
        print(sep.join([sha.hex(), str(off), str(size), str(stored)]))


def _iter_chunks(s, key, keep_going):
    for i, (sha, *_rest) in enumerate(s.chunks):
        try:
            yield i, sha, s.read_chunk(sha, key)
        except (ValueError, IOError, lzma.LZMAError, zipfile.BadZipFile, zlib.error) as e:
            if not keep_going:
                raise
            print(f"chunk {i} {sha.hex()}: {e}", file=sys.stderr)


def cmd_dump(a):
    s = ChunkStore(a.csm, a.csd)
    key = parse_key(a.key)
    os.makedirs(a.out, exist_ok=True)
    n = 0
    for i, sha, data in _iter_chunks(s, key, a.keep_going):
        with open(os.path.join(a.out, sha.hex()), "wb") as f:
            f.write(data)
        n += 1
        if n % 100 == 0:
            print(f"{n}/{len(s.chunks)} chunks", file=sys.stderr)
    print(f"wrote {n} verified chunks to {a.out}")


def cmd_concat(a):
    """No manifest: write chunks in .csd order. Steam usually writes them in file
    order, so this stream is a rough reconstruction you can carve or grep."""
    s = ChunkStore(a.csm, a.csd)
    key = parse_key(a.key)
    with open(a.out, "wb") as f:
        for i, sha, data in _iter_chunks(s, key, a.keep_going):
            f.write(data)
    print(f"wrote {a.out}")


def cmd_manifest(a):
    m = Manifest(a.manifest, parse_key(a.key))
    print(f"depot {m.depot}  manifest {m.gid}  files {len(m.files)}  encrypted names {m.filenames_encrypted}")
    for f in m.files:
        kind = "dir " if f["flags"] & FILE_FLAG_DIRECTORY else "link" if f["link"] else "file"
        print(f"{kind} {f['size']:>12}  {len(f['chunks']):>5} chunks  {f['name']}")


def cmd_extract(a):
    key = parse_key(a.key)
    stores = []
    for pattern in a.csm:
        for p in sorted(glob.glob(pattern)) or [pattern]:
            stores.append(ChunkStore(p))
    where = {}
    for s in stores:
        for sha in s.by_sha:
            where.setdefault(sha, s)
    m = Manifest(a.manifest, key)
    if m.depot is not None and stores and stores[0].depot != m.depot:
        print(f"warning: manifest is for depot {m.depot}, chunk store is depot {stores[0].depot}", file=sys.stderr)
    ok = missing = 0
    for f in m.files:
        path = safe_join(a.out, f["name"])
        if f["flags"] & FILE_FLAG_DIRECTORY:
            os.makedirs(path, exist_ok=True)
            continue
        if f["link"]:
            print(f"skip symlink {f['name']} -> {f['link']}")
            continue
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        lost = [c for c in f["chunks"] if c["sha"] not in where]
        if lost:
            print(f"MISSING {len(lost)} chunk(s): {f['name']}", file=sys.stderr)
            missing += 1
            if not a.partial:
                continue
        with open(path, "wb") as out:
            out.truncate(f["size"])
            for c in sorted(f["chunks"], key=lambda c: c["offset"]):
                s = where.get(c["sha"])
                if s is None:
                    continue
                out.seek(c["offset"])
                out.write(s.read_chunk(c["sha"], key))
        ok += 1
        print(f"{f['size']:>12}  {f['name']}")
    print(f"extracted {ok} files to {a.out}; {missing} file(s) had missing chunks")
    return 1 if missing else 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    def store_cmd(name, fn, help):
        sp = sub.add_parser(name, help=help)
        sp.add_argument("csm")
        sp.add_argument("--csd", help="data file (default: same name with .csd)")
        sp.set_defaults(fn=fn)
        return sp

    store_cmd("info", cmd_info, "summarise a .csm")
    store_cmd("list", cmd_list, "print the chunk table").add_argument("--csv", action="store_true")
    for name, fn, h in (("dump", cmd_dump, "write each verified chunk to OUT/<sha1>"),
                        ("concat", cmd_concat, "write all chunks in .csd order to one file")):
        sp = store_cmd(name, fn, h)
        sp.add_argument("--out", required=True)
        sp.add_argument("--key", help="depot key, 64 hex digits (only for encrypted stores)")
        sp.add_argument("--keep-going", action="store_true", help="skip bad chunks instead of stopping")

    sp = sub.add_parser("manifest", help="list files in a depot manifest")
    sp.add_argument("manifest")
    sp.add_argument("--key")
    sp.set_defaults(fn=cmd_manifest)

    sp = sub.add_parser("extract", help="rebuild files using a manifest")
    sp.add_argument("csm", nargs="+", help=".csm file(s); globs allowed, e.g. '2311_depotcache_*.csm'")
    sp.add_argument("--manifest", required=True)
    sp.add_argument("--out", required=True)
    sp.add_argument("--key")
    sp.add_argument("--partial", action="store_true", help="still write files that have missing chunks")
    sp.set_defaults(fn=cmd_extract)

    a = p.parse_args(argv)
    try:
        return a.fn(a) or 0
    except (ValueError, IOError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
