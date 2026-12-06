# qproxy: watch the Quake network protocol

qproxy sits between a Quake client and server, passes every UDP packet
through unchanged, and decodes the traffic in both directions. It keeps its
own copy of the entity state the server shares with the client and draws it
live in an X11 window. Each entity is animated from its model's real frames as
updates arrive, and the fields each update changed are highlighted. It can
also play a `.dem` file, so you can try it without a server.

![qproxy playing demo2](screenshot.png)

It understands NetQuake protocol 15, as used by the original game and the
demos, and the FitzQuake 666 and RMQ 999 extensions that this engine also
speaks.

## Build

```sh
cd tools/qproxy
make              # needs libX11 headers (libx11-dev)
make PIPEWIRE=1   # also plays the game's sounds (libpipewire-0.3-dev)
```

## Run

Play back a demo. The names `demo1`, `demo2` and `demo3` are read from the
paks in `src/ID1`:

```sh
./qproxy --demo demo1
./qproxy --demo path/to/recording.dem --speed 2 --loop
```

Proxy a real game. Start a server, run qproxy pointing at it, and connect the
client to qproxy instead of the server:

```sh
./qproxy --proxy 192.168.1.10:26000 --listen 26001
# then, in the Quake console:  connect <qproxy host>:26001
```

Without a window (`--nox`), qproxy prints the decoded log, then a table of
every entity with the message counts. Use `--trace 2` to log every entity
update with the fields it changed:

```sh
./qproxy --nox --demo demo3 --trace 2 | less
```

Options: `--basedir DIR` points at the folder with `pak0.pak` (by default it
searches `./id1`, `../../src/ID1` and `$QUAKE_BASEDIR`). `--noaudio` turns
sound off. `--audio-wav FILE` records the mixed sound to a WAV instead of
playing it. `--screenshot out.ppm --at 30` renders the demo at server time 30
and quits, with `--view`, `--zoom`, `--labels` and `--select` to set up the
picture.

## What the window shows

**Map (left).** The level's BSP edges, shaded by depth, from the top, front,
side or an angled view (`v`). On top of the level it draws:

- **Entities.** Each one is drawn from its model as a wireframe of the frame
  the server sent, rotated by its angles. Monsters, players and missiles use
  their `.mdl` files. Doors and lifts use their BSP submodels. Ammo boxes and
  health packs use their small `.bsp` files. The colour shows the kind:
  player, monster, item, missile, gib, brush, sprite.
- **Smooth motion.** Positions and angles are interpolated between the last
  two server frames, the same way the client does it (`CL_LerpPoint`).
  Animation frames are blended over 0.1 s.
- **Change rings.** A ring flashes around an entity when an update changes a
  field. Green means origin, blue means angles, magenta means frame, and
  yellow means model, skin, colormap, effects, alpha or scale. The model also
  flashes white on a frame change. With labels on (`l`), the changed field
  names are written beside the entity.
- **Trails.** A trail follows each entity's last 48 positions.
- **One-shot events.** Temp entities (explosions, gunshots, spikes,
  teleports, lightning beams), sounds (green ripples), particles and damage
  (a red line to the player).

**Panel (right)**

- **Header.** The map, protocol, server time, the view time and lerp factor,
  message and byte counts in both directions, and how many entities are live.
- **clientdata.** `svc_clientdata`: health, armor, ammo, weapon, view
  height, on ground, in water, velocity, items and punch angle. A value
  lights up when it changes. Below it is the client's last `clc_move`
  (angles, forward, side, up, buttons and impulse) when proxying.
- **Entity table.** Every entity in the last server message, or every known
  entity (`a`), with model, origin, angles, frame, skin, colormap, effects and
  update count. A cell lights up yellow when its value changes and fades over
  1.5 s. Bright text means the field was in the last update. Grey means it
  came from the baseline.
- **Log.** Server-to-client (`S>C`) and client-to-server (`C>S`) messages:
  prints, sounds, temp entities, string commands and signon steps.

Click an entity on the map or in the table to open its detail box. The box
shows the U_* bits of its last update, and baseline against current for every
field, each marked sent or baseline, changed or not.

Keys: `space` pause, `→` step one message, `+`/`-` speed, `r` restart,
mouse wheel zooms (or scrolls the table), drag pans, `c` follows the player
again, `v` changes the view, `[` `]` turn the angled view, `l` labels, `t`
trails, `s` static entities, `a` all entities, `d` prints the table to
stdout, `m` mute, `h` help, `q` quit.

## Sound

Built with `PIPEWIRE=1`, qproxy plays each `svc_sound` and the looping
ambient `svc_spawnstaticsound` sounds from the paks. It positions them in
stereo around the player the way `snd_dma.c` does. If no PipeWire server is
running, it carries on silently.

## How the proxy works

NetQuake connects in two steps. The client sends `CCREQ_CONNECT` to the
server's port (26000). The server answers `CCREP_ACCEPT` with a new port for
that client, and all game traffic then goes to that port. qproxy:

1. Listens on `--listen` (26001). A connect request from a client opens a
   session with two sockets: one facing the client and one facing the server.
   It forwards the request from the server-facing socket, because the server
   sends game data to whichever address the connect came from.
2. Rewrites the port in `CCREP_ACCEPT` to its own client-facing socket, so
   the client's game traffic comes back through qproxy.
3. Forwards every packet both ways unchanged, and decodes a copy. Reliable
   messages (`NETFLAG_DATA`) are rebuilt from their fragments in sequence
   order. Retransmissions are skipped, and a message is decoded once at
   `NETFLAG_EOM`. Unreliable datagrams are decoded directly, and stale ones
   are dropped the way the client drops them.

Server browser queries (`CCREQ_SERVER_INFO` and the like) pass through, and
their answers are logged. Up to 8 clients can connect through one qproxy. The
first one is the one shown.

## Files

| File | What it does |
|---|---|
| `proto.c` | Message reader and the `svc_*` / `clc_*` decoder. Keeps the entity state, baselines, statics, clientdata, events and log. It follows `src/cl_parse.c`, `cl_tent.c` and `sv_user.c`. |
| `main.c` | Command line, demo playback (paced like `CL_GetMessage`), the UDP proxy and the headless dump. |
| `view.c` | The Xlib window: projection, level, models, rings, events, panels and input. |
| `data.c` | `.pak` reader, plus BSP edges, MDL frames and WAV samples. This is a C port of the parts of `tools/quake_extract/quakex.py` that the viewer needs. |
| `audio.c` | Mixer with Quake-style stereo placement. Output goes to PipeWire or to a WAV. |
| `test/fake_netquake.py` | A stand-in server and client for testing the proxy without the game. |

## Testing

```sh
make
for d in demo1 demo2 demo3; do ./qproxy --nox --demo $d | tail -3; done

# proxy end to end: replay demo1 from a stand-in server, through qproxy, to a
# stand-in client, then check that qproxy decoded the same state
python3 test/fake_netquake.py extract ../../src/ID1/PAK0.PAK demo1.dem /tmp/demo1.dem
python3 test/fake_netquake.py server --port 26000 --demo /tmp/demo1.dem &
./qproxy --nox --proxy 127.0.0.1:26000 --listen 127.0.0.1:26001 > /tmp/proxy.txt &
python3 test/fake_netquake.py client --connect 127.0.0.1:26001
kill %2
diff <(sed -n '/^map/,$p' /tmp/proxy.txt) <(./qproxy --nox --demo /tmp/demo1.dem | sed -n '/^map/,$p')
```

The only difference should be the client message count on the second line.
