"""Round-trip test: build a fake depot (.csm/.csd + manifest) and extract it.

Run: python3 -I tools/steam_depotcache/test_depotcache.py
"""
import base64, hashlib, io, lzma, os, struct, sys, tempfile, unittest, zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import depotcache as dc

try:
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    from cryptography.hazmat.primitives import padding
    HAVE_CRYPTO = True
except ImportError:
    HAVE_CRYPTO = False

KEY = bytes(range(32))


def vzip(data):
    filt = {"id": lzma.FILTER_LZMA1, "dict_size": 1 << 20}
    props = lzma._encode_filter_properties(filt)
    body = lzma.compress(data, format=lzma.FORMAT_RAW, filters=[filt])
    return b"VZa" + b"\0" * 4 + props + body + struct.pack("<II", 0, len(data)) + b"zv"


def pkzip(data):
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("z", data)
    return b.getvalue()


def encrypt(data, key=KEY):
    iv = os.urandom(16)
    ecb = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
    p = padding.PKCS7(128).padder()
    padded = p.update(data) + p.finalize()
    cbc = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor()
    return ecb.update(iv) + ecb.finalize() + cbc.update(padded) + cbc.finalize()


def pb_varint(n):
    out = bytearray()
    while True:
        b = n & 0x7F; n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n: return bytes(out)


def pb(num, v):
    if isinstance(v, int):
        return pb_varint(num << 3) + pb_varint(v)
    return pb_varint(num << 3 | 2) + pb_varint(len(v)) + v


def build(tmp, encrypted):
    files = {
        "id1/pak0.pak": b"PACK" + os.urandom(3000) + b"A" * 300000,
        "id1/config.cfg": b"bind w +forward\n" * 50,
        "readme.txt": b"hello",
    }
    chunk_size = 100000
    csd, records, mapping = bytearray(), [], b""
    for i, (name, data) in enumerate(files.items()):
        fm = pb(1, name.replace("/", "\\").encode()) if not encrypted else \
            pb(1, base64.b64encode(encrypt(name.replace("/", "\\").encode() + b"\0")))
        fm += pb(2, len(data))
        for off in range(0, len(data), chunk_size):
            part = data[off:off + chunk_size]
            sha = hashlib.sha1(part).digest()
            blob = (vzip if (off // chunk_size + i) % 2 else pkzip)(part)
            if encrypted:
                blob = encrypt(blob)
            records.append((sha, len(csd), len(part), len(blob)))
            csd += blob
            fm += pb(6, pb(1, sha) + pb(3, off) + pb(4, len(part)))
        mapping += pb(1, fm)
    dirname = base64.b64encode(encrypt(b"id1\0")) if encrypted else b"id1"
    mapping += pb(1, pb(1, dirname) + pb(3, 64))
    base = os.path.join(tmp, "2311_depotcache_1")
    with open(base + ".csd", "wb") as f:
        f.write(csd)
    with open(base + ".csm", "wb") as f:
        f.write(dc.CSM_HEADER.pack(b"SCFS", 20, 3 if encrypted else 2, 2311, len(records)))
        for r in records:
            f.write(dc.CSM_RECORD.pack(*r))
    meta = pb(1, 2311) + pb(2, 1234) + pb(4, 1 if encrypted else 0)
    man = os.path.join(tmp, "2311_1234.manifest")
    with open(man, "wb") as f:
        f.write(struct.pack("<II", dc.MANIFEST_PAYLOAD, len(mapping)) + mapping)
        f.write(struct.pack("<II", dc.MANIFEST_METADATA, len(meta)) + meta)
        f.write(struct.pack("<II", dc.MANIFEST_END, 0))
    return base + ".csm", man, files


class RoundTrip(unittest.TestCase):
    def run_case(self, encrypted):
        with tempfile.TemporaryDirectory() as tmp:
            csm, man, files = build(tmp, encrypted)
            out = os.path.join(tmp, "out")
            args = ["extract", csm, "--manifest", man, "--out", out]
            if encrypted:
                args += ["--key", KEY.hex()]
            self.assertEqual(dc.main(args), 0)
            for name, data in files.items():
                with open(os.path.join(out, name), "rb") as f:
                    self.assertEqual(f.read(), data, name)
            self.assertEqual(dc.main(["dump", csm, "--out", os.path.join(tmp, "c")] +
                                     (["--key", KEY.hex()] if encrypted else [])), 0)

    def test_plain(self):
        self.run_case(False)

    @unittest.skipUnless(HAVE_CRYPTO, "cryptography not installed")
    def test_encrypted(self):
        self.run_case(True)

    def test_unsafe_path(self):
        with self.assertRaises(ValueError):
            dc.safe_join("/tmp/x", "../../etc/passwd")


if __name__ == "__main__":
    unittest.main()
