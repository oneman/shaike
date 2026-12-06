# AR-15 mod

A game variant where every weapon except the rocket launcher is an AR-15
style rifle that fires nails. The base game (`id1`) is untouched; this is a
separate game directory picked with `-game ar15`.

## The rifles

| Key | Replaces | Rifle | Fire mode | Nails per shot | Damage | Rate |
|-----|----------|-------|-----------|----------------|--------|------|
| 1 | Axe | AR Pistol | Semi-auto | free | 10 | 0.30 s |
| 2 | Shotgun | AR-15 Carbine | Semi-auto | 1 | 15 | 0.15 s |
| 3 | Double-barrelled Shotgun | AR-15 Burst Rifle | 3-round burst | 1 per round | 13 per round | 0.45 s per burst |
| 4 | Nailgun | AR-15 Full-Auto SBR | Full-auto | 1 | 9 | 0.09 s |
| 5 | Super Nailgun | AR-15 Heavy Barrel | Full-auto | 2 | 20 (big nail) | 0.12 s |
| 6 | Grenade Launcher | AR-15 DMR | Semi-auto, no spread | 3 | 50 (big nail) | 0.70 s |
| 7 | Rocket Launcher | Rocket Launcher | unchanged | rockets | | |
| 8 | Thunderbolt | AR-15 Flechette | Semi-auto, 6 nails in a cone | 4 | 6 x 8 | 0.60 s |

Semi-auto rifles fire once per trigger pull. Numbers live in `AR_Spec` in
`qc/ar15.qc`, one line per rifle, so tuning is a one-line change.

## Ammo

- All rifles share the nail pool. Rockets are only for the rocket launcher.
- Shell and cell boxes in maps turn into nail boxes. Rifle pickups give nails.
- Backpacks convert shells and cells to nails.
- You start with the carbine and 50 nails. The AR Pistol never runs dry, so
  it is the fallback when nails run out.

## Build and run

```sh
sh mods/ar15/build.sh          # makes mods/ar15/progs.dat (builds gmqcc if needed)
cp -r mods/ar15 <quake dir>/ar15
qrustyquake -game ar15
```

CI also builds it: the "AR-15 mod" workflow uploads an `ar15-mod` artifact
with the ready-to-use `ar15/` folder.

## Source

`qc/` starts from id Software's GPL QuakeC v1.01 source (from
id-Software/Quake-Tools, `qcc/v101qc`). The first commit that added it is
unmodified, so `git diff` against it shows every change the mod makes.
New code is in `ar15_defs.qc` and `ar15.qc`; edits to stock files are
marked with `AR-15` comments.

## Not done yet

- View models reuse the stock ones (pistol uses the shotgun model, the rifles
  use the nailgun models, the flechette uses the double-barrel). The HUD still
  shows the original weapon icons.
- No new sounds: light rifles use the nailgun sound, heavy ones the super
  nailgun sound.
