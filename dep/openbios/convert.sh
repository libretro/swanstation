#!/usr/bin/env sh
# Writes openbios.bin.h from openbios.bin: the image as one zstd frame
# (pack.c), which the core decodes into the BIOS.
#   sh dep/openbios/convert.sh [openbios.bin.h]
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
LRC="$DIR/../libretro-common"
OUT="${1:-$DIR/openbios.bin.h}"
TOOL="$(mktemp -d)/pack"
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -Werror -O2 \
   -I"$LRC/include" -o "$TOOL" "$DIR/pack.c" \
   "$LRC/encodings/encoding_rzstd.c" "$LRC/encodings/encoding_xxh64.c"
"$TOOL" "$DIR/openbios.bin" "$OUT"
rm "$TOOL"
rmdir "$(dirname "$TOOL")"
