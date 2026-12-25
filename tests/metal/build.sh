#!/bin/sh
# The core with its Metal renderer and tests/harness/hw_run.c for it on this
# machine, over the stand-in for Metal here (mtlsim.h):
#
#   sh tests/metal/build.sh <directory>
#
# The directory gets swanstation_metal.so and hw_run; tests/run_tests.sh runs
# them (metal). The shaders run as this machine's code, made of the AIR the
# core carries (air_native.py): that takes llvm-dis and clang of an LLVM that
# still reads bitcode of LLVM 3.5, as 18 does (CLANG, LLVM_DIS to name them).
# SANITIZE=address,undefined builds both with those. x86-64 only.
set -e
[ $# -eq 1 ] || { sed -n '2,13p' "$0"; exit 2; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
CLANG=${CLANG:-clang}
JOBS=${JOBS:-$(nproc)}
SAN=${SANITIZE:+-fsanitize=$SANITIZE -fno-sanitize-recover=undefined}

rm -rf "$out/libraries" "$out/native"
mkdir -p "$out/native"
python3 tools/regen_metal_air.py --unpack "$out/libraries"
python3 tests/metal/air_native.py "$out/native" "$out/libraries"
ls "$out/native" | sed -n 's/\.ll$//p' |
  xargs -P "$JOBS" -I{} "$CLANG" -O1 -w -c -x ir "$out/native/{}.ll" -o "$out/native/{}.o"
$CC -O2 -g $SAN -D_GNU_SOURCE -DHWR_METAL -DHWR_MTLSIM -DHWR_VULKAN -isystem tests/metal -Itests/metal \
  -Idep/libretro-common/include -Idep/vulkan-headers/include tests/harness/hw_run.c tests/metal/mtlsim.c \
  "$out/native/air_native.c" "$out"/native/*.o -rdynamic -ldl -lm -o "$out/hw_run"
rm -rf "$out/libraries" "$out/native"

# out of the tree, whose objects are another build's
src=$out/src
mkdir -p "$src"
cp -R Makefile.libretro link.T dep src "$src"/
find "$src" -name '*.o' -exec rm -f {} +
mkdir -p "$src/tests/metal"
cp -R tests/metal/objc tests/metal/TargetConditionals.h "$src/tests/metal"/
make -C "$src" -f Makefile.libretro -j"$JOBS" HAVE_METAL=1 METAL_HEADERS="$src/tests/metal" SANITIZER="$SANITIZE" \
  GIT_VERSION=metal > "$out/build.log" 2>&1 || { grep -E "error|undefined" "$out/build.log" | head -20; exit 1; }
mv "$src/swanstation_libretro.so" "$out/swanstation_metal.so"
rm -rf "$src"
