#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
${CC:-cc} -std=gnu11 -O1 -g -Wall -fno-omit-frame-pointer -fsanitize=address,undefined -DROOT='"root/"' -DNO_KERNEL \
    "$ROOT/src/bluetooth/btchip.c" -o "$WORK/btchip"
python3 "$ROOT/src/test/btchip.py" "$WORK/btchip" "$WORK"
