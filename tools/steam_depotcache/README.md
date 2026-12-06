# Steam depot cache extractor

`depotcache.py` reads the `<depot>_depotcache_<N>.csm` / `.csd` pairs that
Steam writes for game backups and retail discs, and rebuilds the game files.

## What the files are

| File | Contents |
|------|----------|
| `.csm` | Index. 20-byte header (`SCFS`, version 20, flags, depot id, chunk count), then one 36-byte record per chunk: SHA-1 (20), offset in `.csd` (u64), original size (u32), stored size (u32). |
| `.csd` | The chunk data, back to back. Each chunk is compressed (VZip/LZMA, VZstd or PKZip). Flags `3` means chunks are also AES-256 encrypted with the depot key; flags `2` means they are not. |
| `.manifest` | Not part of the backup. Lists every file, its size, and which chunks (by SHA-1) go at which offset. Found in `Steam/depotcache/<depot>_<manifestid>.manifest` on a machine with the game installed. `sku.sis` in the backup folder names the manifest id. |

The chunk store alone gives you verified, decompressed 1 MiB pieces, but not
file names or boundaries. Rebuilding named files needs the manifest.

## Usage

```sh
python3 depotcache.py info 2311_depotcache_1.csm
python3 depotcache.py list 2311_depotcache_1.csm --csv > chunks.csv

# with the manifest: rebuild the game tree (all _N parts at once)
python3 depotcache.py manifest 2311_<manifestid>.manifest
python3 depotcache.py extract '2311_depotcache_*.csm' --manifest 2311_<manifestid>.manifest --out quake/

# without a manifest: verified chunks, or one stream in .csd order
python3 depotcache.py dump   2311_depotcache_1.csm --out chunks/
python3 depotcache.py concat 2311_depotcache_1.csm --out depot2311.bin
```

Add `--key <64 hex digits>` only for encrypted stores (flags 3) or manifests
with encrypted file names. Every chunk is checked against its SHA-1.

Needs Python 3.8+. Optional: `cryptography` (encrypted stores / names),
`zstandard` or Python 3.14+ (VZstd chunks).

Tests: `python3 tools/steam_depotcache/test_depotcache.py`
