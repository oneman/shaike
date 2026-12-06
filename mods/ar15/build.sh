#!/bin/sh
# Build the AR-15 mod's progs.dat with gmqcc.
#
#   sh mods/ar15/build.sh            # uses gmqcc from PATH, or builds a pinned copy
#   GMQCC=/path/to/gmqcc sh mods/ar15/build.sh
#
# Output: mods/ar15/progs.dat. Copy the mods/ar15 folder next to id1 and run
# the game with -game ar15.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
GMQCC_REPO=https://github.com/graphitemaster/gmqcc
GMQCC_REV=888ad563c7ff825ef049105adc9142e46a7cfb83

if [ -z "${GMQCC:-}" ]; then
	if command -v gmqcc >/dev/null 2>&1; then
		GMQCC=$(command -v gmqcc)
	else
		tooldir="$here/.gmqcc"
		if [ ! -x "$tooldir/gmqcc" ]; then
			rm -rf "$tooldir"
			git init -q "$tooldir"
			git -C "$tooldir" fetch -q --depth 1 "$GMQCC_REPO" "$GMQCC_REV"
			git -C "$tooldir" checkout -q FETCH_HEAD
			make -C "$tooldir" gmqcc
		fi
		GMQCC="$tooldir/gmqcc"
	fi
fi

cd "$here/qc"
"$GMQCC" -std=qcc
ls -l "$here/progs.dat"
