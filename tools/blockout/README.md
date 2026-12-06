# Blockout: the Shaike level maker

![Blockout](screenshot.jpg)

A one-file level blockout tool. Open `blockout.html` in any modern browser
(double-click it, no server or install needed) and block out a level in three moves:

| Key | Tool  | What it does |
|-----|-------|--------------|
| `1` | Room  | Drag a rectangle on the ground, a floor or a wall, move the mouse to set the depth, click. Carves open space. Drawn on a wall it digs a doorway or corridor; on a floor it digs a pit. |
| `2` | Block | Same move, but adds solid: pillars, ledges, platforms. `T` turns a block into stairs (16-unit steps), `R` turns them. |
| `3` | Thing | Pick a player start, light, monster or item, click a surface to drop it. |
| `Q` | Select | Click to pick, drag to move. Drag the round handles to push or pull any face. |

Also: `P` walks the level in first person (WASD, Space to jump, `N` noclip, Esc back),
`L` previews with your own lights and real shadows, `[` `]` change the grid,
`Ctrl+Z`/`Ctrl+Shift+Z` undo and redo, `Del`, `Ctrl+D`, `F` to frame, `H` for help.
The level autosaves in the browser; **Export → Save level** writes a `.blockout.json`
you can reopen or drop onto the window.

## How it works

Everything is an axis-aligned box. Rooms carve air, blocks add solid, and later
boxes win, so you can carve through a block or put a block inside a room. The
world is cut into cells along every box edge; the editor renders the faces
between air and solid (seen from outside you get a cut-away dollhouse view),
and a small occupancy volume drives the ambient occlusion and light shadows.
Because the solid is everything *around* the rooms, an exported map is always
sealed.

## Getting a level into the game

**Export → Quake pack** saves `<name>_quake.zip` with:

- `maps/<name>.map`: standard Quake .map. The worldspawn holds the solid cells
  that touch air, greedily merged into as few box brushes as possible. Things
  become entities (`info_player_start`, `light`, `monster_*`, `item_*`, ...).
- `maps/blockout.wad`: the five grid textures (`bo_floor`, `bo_wall`, `bo_ceil`,
  `bo_block`, `bo_blocktop`) in the Quake palette, referenced by the map's `wad` key.
- `maps/<name>.blockout.json`: the editable source.

The .map also opens in TrenchBroom for detailing. To compile it, install
[ericw-tools](https://github.com/ericwa/ericw-tools/releases) and run

```sh
tools/blockout/compile.sh untitled_quake.zip id1   # qbsp + vis + light -> id1/maps/untitled.bsp
```

then `map untitled` in the console. `check_map.py level.map blockout.wad`
checks a map without a compiler: closed box brushes, textures present in the
wad, and a flood-fill leak test from every entity.
