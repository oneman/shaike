# Floorplan: draw the map, get the level

![Floorplan](screenshot.jpg)

A second Shaike level maker, built the opposite way from [Blockout](../blockout/).
Blockout pushes boxes around in 3D. Floorplan is a fast top-down editor: you
draw room outlines at any angle like a floor plan, give each one a floor and
ceiling height (Doom-style sectors), and a live 3D view on the right shows the
level as you draw. Open `floorplan.html` in any modern browser; nothing to install.

| Key | Tool  | What it does |
|-----|-------|--------------|
| `D` | Draw  | Drag a rectangle, or click corner by corner and click the first corner (or `Enter`) to close. Draw inside a room to make a platform, pit, pool or pillar. |
| `V` | Edit  | Click a sector; `PgUp`/`PgDn` move its floor 8 units, with `Shift` its ceiling. Drag corners, walls or whole sectors; shared corners move together (`Alt` to pull one free). Double-click a wall to add a corner. |
| `T` | Thing | Drop a player start, monster, item or light; it lands on the floor under it. `R` turns it. |

In the 3D view, **drag a floor or ceiling up or down** to change its height,
right-drag to orbit, wheel to zoom. `P` walks the level (WASD, Space, `N` noclip).
`S` cuts the selected sector into 16-unit stairs (`Shift+S` climbs the other way),
`Ctrl+↑`/`Ctrl+↓` change which sector wins where two overlap, `[` `]` grid,
`F` frame, `Ctrl+Z` undo. The inspector sets light level, textures, open sky,
liquid (water, slime, lava) and depth. The level autosaves in the browser;
**Export → Save level** writes a `.floorplan.json` you can reopen or drop on the window.

## Auto: pick rooms, it makes them good

![Auto](auto.jpg)

Press `A`, click the rooms you want changed (`Shift` adds more, drag to pick
several, `Ctrl+A` picks every room), choose a style and press `G`:

| Style | What it builds |
|-------|----------------|
| Match | picks one of the styles below for each room, from its shape and size |
| Hall | pillar rows, raised side walkways, a coffered ceiling with a rug |
| Temple | colonnade, a stepped dais at one end, a tall nave |
| Industrial | slime trench with catwalks, machine blocks and ledges, a light panel |
| Cavern | rocks along the walls, floor bumps, stalactites, a lava pit |
| Courtyard | open sky, a fountain with a pool, planters with trees |

It also fixes the flow of everything it touched: stairs are cut into the lower
room wherever two connected rooms differ by more than a step, rooms too low to
stand in get headroom, big rooms get a pickup or two, and a player start is
added if there is none. Everything it adds is ordinary sectors you can keep
editing. Press `G` again for a different take, **Clear detail** to remove it,
and `Ctrl+Z` to undo. Detail never covers the things you placed yourself.

## How it works

A sector is a simple polygon. Where sectors overlap, the later one wins, so you
never have to cut holes by hand. On every change the editor cuts all outlines
(plus a frame around the level) against each other into a planar graph, walks its
faces, and gives each face the sector that owns it. Walls appear wherever two
neighbouring faces have different heights, or where a room meets the void.

## Getting a level into the game

**Export → Quake pack** saves `<name>_quake.zip` with:

- `maps/<name>.map`: standard Quake .map. Each face is triangulated and merged into
  convex pieces; every piece becomes a floor column (bottom of the world up to its
  floor) and a ceiling column (its ceiling up to the top), and the void around the
  rooms is filled solid, so the map is always sealed. Liquids are extra `*` brushes,
  sky sectors get `sky_fp` ceilings and a sun. Each sector's light level becomes
  real `light` entities (turn off **Auto lights** to place your own).
- `maps/floorplan.wad`: 8 procedural textures, 3 liquids and a sky, in the Quake
  palette. The 3D preview draws these same pixels with Quake's texture projection.
- `maps/<name>.floorplan.json`: the editable source.

Compile it with [ericw-tools](https://github.com/ericwa/ericw-tools/releases):

```sh
tools/floorplan/compile.sh untitled_quake.zip id1   # qbsp + vis + light -> id1/maps/untitled.bsp
```

`check_map.py level.map floorplan.wad` checks a map without a compiler: every
brush is a closed convex solid, no two brushes overlap, every texture is in the
wad, and a flood fill from outside never reaches an entity (no leaks). Needs numpy.
