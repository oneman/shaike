# Quake data extractor

`quakex.py` opens Quake's packed game data and turns everything inside into
files that ordinary tools can open: PNG images, OBJ 3D models, plain text and
WAV sound. It uses only the Python standard library.

```sh
# the original game data that's already in this repo
python3 tools/quake_extract/quakex.py src/ID1/PAK0.PAK src/ID1/PAK1.PAK --out quake_out

# or a whole Quake folder (finds pak0.pak, pak1.pak, *.pk3, *.kpf and loose files)
python3 tools/quake_extract/quakex.py "C:/Program Files (x86)/Steam/steamapps/common/Quake/id1" --out quake_out

# just see what's inside
python3 tools/quake_extract/quakex.py src/ID1/PAK0.PAK --list --out x
```

Options: `--all-frames` writes every animation frame of each model, not only
the first. `--raw-only` unpacks without converting. `--palette FILE` supplies
`palette.lmp` when the sources don't include it, e.g. when you convert a mod's
pak by itself.

The output is a single folder tree. Every original file is kept, and each
converted version sits next to it.

## What the files are

**Containers.** You open these, then work with what's inside.

| File | What it is | What you get |
|------|------------|--------------|
| `.pak` | Quake's archive, like an uncompressed zip. `pak0.pak` is episode 1 (the shareware part). `pak1.pak` holds the rest of the game and overrides pak0. | Everything inside, unpacked |
| `.pk3`, `.kpf` | Renamed zip files. The 2021 re-release keeps extra content in `QuakeEX.kpf`. | Everything inside, unpacked |
| `.wad` (`gfx.wad`) | A small archive of HUD and menu graphics: status-bar numbers, weapon icons, the console font. | `gfx.wad_images/*.png` |

**The palette.** All Quake art uses 256 colors. Image files store a color
number (0 to 255) for each pixel, not an actual color. `gfx/palette.lmp` is
the table that maps those numbers to RGB, so every image depends on it. The
PNGs this tool writes are indexed, so the original color numbers are kept.
Color 255 means "see-through" in menu graphics, sprites, and fence textures
whose names start with `{`.

| File | What it is | Converted to |
|------|------------|--------------|
| `gfx/palette.lmp` | The 256 colors | `palette.png`, a 16×16 grid of swatches |
| `gfx/colormap.lmp` | A lookup table: each color at 64 brightness levels. The software renderer uses it for lighting. | `colormap.png` |
| `gfx/*.lmp` | One image each: menus, the console background, the intermission screen | `.png` |

**The world and things in it.**

| File | What it is | Converted to |
|------|------------|--------------|
| `maps/*.bsp` | A compiled level. It holds the level geometry, its wall textures, and precomputed lighting and visibility data, plus an "entities" text section listing every monster, item, light, door and spawn point. The `b_*.bsp` files are small brush models for ammo and health boxes. | `maps/<name>/<name>.obj` + `.mtl` + `textures/*.png`, and `entities.txt`. Doors, lifts and other moving parts are separate objects (`model_N`). |
| `progs/*.mdl` | A character or item model: a triangle mesh, one or more skins (textures), and animation as whole-mesh poses ("frames") such as `run1`…`run6`. There's no skeleton. | `progs/<name>/skin0.png`, the first frame as `<frame>.obj` (all frames with `--all-frames`), and `frames.txt` listing the animation frames |
| `progs/*.spr` | A sprite: flat images that always face the camera, such as explosions and flames | `progs/<name>/frame00.png`… |

**Game logic and everything else.**

| File | What it is | Converted to |
|------|------------|--------------|
| `progs.dat` | The game rules, written in QuakeC and compiled to bytecode: monsters, weapons, items, triggers. The engine runs it. | `progs.dat.txt` lists every entity field, function and global. The field list shows the per-entity state the server tracks. |
| `demo*.dem` | Recorded games. A demo is the stream of network messages the server sent to a client: entity updates, sounds, temporary effects. | Kept as-is |
| `sound/**/*.wav` | Sound effects | Already plain WAV files |
| `quake.rc`, `default.cfg` | Console scripts that run at startup and set the default key bindings | Already text |
| `end1.bin`, `end2.bin` | The DOS text screen shown when you quit | `.txt`, plus a color `.ans` you can view with `cat` in a terminal |
| `gfx/pop.lmp` | A marker the engine checks to tell the registered game from shareware | Kept as-is |

**Music** isn't in the paks. The original game played it as audio CD tracks.
Steam installs ship it as separate `.ogg` files in a `music` folder. Those
are already playable, and the tool copies them if you point it at the folder.

## Viewing the output

- **OBJ files** open in Blender (File › Import › Wavefront), MeshLab, Windows
  3D Viewer and most game engines. Keep the `.mtl` and `textures/` folder next
  to the `.obj` so the textures load. Sizes are in Quake units (about an inch
  each). The models are converted to Y-up, which most programs expect.
- Maps come out with their textures but without baked lighting, so they look
  evenly lit.
- Not converted yet: lightmaps, `.lit` colored-light files, and decoding
  demo network messages.

Tests: `python3 tools/quake_extract/test_quakex.py`. They also run a full
conversion of `src/ID1/PAK0.PAK` when that file is present.
