"""Tests for quakex.py.

Synthetic tests always run. If the repo's src/ID1/PAK0.PAK is present, the
whole pak is also converted and spot-checked.

Run: python3 tools/quake_extract/test_quakex.py
"""
import io, os, struct, sys, tempfile, unittest, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import quakex as qx

PAK0 = os.path.join(HERE, "..", "..", "src", "ID1", "PAK0.PAK")
PAL = bytes(range(256)) * 3


def make_pak(files):
    body, table = b"", b""
    for name, data in files.items():
        table += struct.pack("<56sii", name.encode(), 12 + len(body), len(data))
        body += data
    return struct.pack("<4sii", b"PACK", 12 + len(body), len(table)) + body + table


class Synthetic(unittest.TestCase):
    def test_pak_override_and_lmp(self):
        pic = struct.pack("<ii", 2, 2) + bytes([1, 2, 3, 255])
        with tempfile.TemporaryDirectory() as tmp:
            for n, files in (("pak0.pak", {"gfx/palette.lmp": PAL, "a.txt": b"old"}),
                             ("pak1.pak", {"a.txt": b"new", "gfx/x.lmp": pic})):
                with open(os.path.join(tmp, n), "wb") as f:
                    f.write(make_pak(files))
            out = os.path.join(tmp, "out")
            qx.run([tmp], out, quiet=True)
            with open(os.path.join(out, "a.txt"), "rb") as f:
                self.assertEqual(f.read(), b"new")
            with open(os.path.join(out, "gfx", "x.png"), "rb") as f:
                self.assertTrue(f.read().startswith(b"\x89PNG"))

    def test_zip_and_unsafe_paths(self):
        b = io.BytesIO()
        with zipfile.ZipFile(b, "w") as z:
            z.writestr("../evil.txt", "x")
        v = qx.VFS()
        v.mount_blob("evil.pk3", b.getvalue())
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                qx.write(tmp, "../evil.txt", b"x")

    def test_bad_pak_rejected(self):
        bad = struct.pack("<4sii", b"PACK", 12, 64) + b"\0" * 8
        with self.assertRaises(ValueError):
            list(qx.read_pak(bad))


@unittest.skipUnless(os.path.exists(PAK0), "src/ID1/PAK0.PAK not present")
class RealPak(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = cls.tmp.name
        cls.stats = qx.run([PAK0], cls.out, quiet=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def p(self, *parts):
        return os.path.join(self.out, *parts)

    def test_no_failures(self):
        self.assertEqual(self.stats["failed"], 0)

    def test_map(self):
        with open(self.p("maps", "e1m1", "e1m1.obj")) as f:
            obj = f.read()
        self.assertGreater(obj.count("\nf "), 1000)
        self.assertIn("info_player_start", open(self.p("maps", "e1m1", "entities.txt")).read())
        self.assertTrue(os.listdir(self.p("maps", "e1m1", "textures")))

    def test_model_sprite_images(self):
        self.assertTrue(os.path.exists(self.p("progs", "player", "skin0.png")))
        self.assertIn("axrun1", open(self.p("progs", "player", "frames.txt")).read())
        self.assertTrue(os.path.exists(self.p("progs", "s_explod", "frame00.png")))
        self.assertTrue(os.path.exists(self.p("gfx", "conback.png")))
        self.assertTrue(os.path.exists(self.p("gfx.wad_images", "conchars.png")))
        self.assertIn("modelindex", open(self.p("progs.dat.txt")).read())
        self.assertIn("QUAKE", open(self.p("end1.txt"), encoding="utf-8").read())


if __name__ == "__main__":
    unittest.main()
