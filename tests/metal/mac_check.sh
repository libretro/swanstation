#!/bin/sh
# The Metal renderer on a Mac's GPU, against the pictures of the stand-in:
#
#   sh tests/metal/mac_check.sh <core> <directory>
#
# The directory is what METAL_KEEP=<directory> tests/run_tests.sh core metal
# left on Linux: the test programs, which a Mac's compiler does not make, and
# the pictures. First each shader is given to Metal by itself (mac_shaders.c),
# then each picture is drawn again, under Metal's API validation; the core's
# falling back on its software renderer is a failure. Exits 77 when there is no
# Metal device.
set -u
[ $# -eq 2 ] || { sed -n '2,13p' "$0"; exit 2; }
core=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
dir=$(cd "$2" && pwd)
tests=$(cd "$(dirname "$0")/.." && pwd)
work=${WORK:-$(mktemp -d)}
export MTL_DEBUG_LAYER=1 HWR_API=metal HWR_HOLD=1

cc -O1 -DHWR_METAL -I"$tests/../dep/libretro-common/include" "$tests/harness/hw_run.c" -o "$work/hw_run" \
  -framework Metal -framework Foundation -lobjc || exit 1

failed=0
cc -O1 "$tests/metal/mac_shaders.c" -o "$work/mac_shaders" -framework Metal -framework Foundation -lobjc || exit 1
python3 "$tests/../tools/regen_metal_air.py" --unpack "$work/shaders" || exit 1
rc=0
"$work/mac_shaders" "$work/shaders" > "$work/shaders.log" 2>&1 || rc=$?
[ $rc -eq 77 ] && exit 77
cat "$work/shaders.log"
if [ $rc -ne 0 ]; then
  failed=1
  # each reason once, and last of all below, where an annotation has room for it
  refused=$(grep -E "^REFUSED|taken by" "$work/shaders.log" || tail -n 5 "$work/shaders.log")
fi

while IFS='|' read -r name guest mode frames vulkan software options; do
  case "$name" in \#* | "") continue ;; esac
  name=$(echo $name) guest=$(echo $guest) mode=$(echo $mode) frames=$(echo $frames)
  bios="$work/$name"
  mkdir -p "$bios"
  cp "$dir/$guest-$mode.bin" "$bios/bios.bin" || exit 1
  set --
  for option in $(echo "$options" | tr ';' ' '); do
    set -- "$@" "swanstation_$option"
  done
  rc=0
  HWR_DIR=$bios HWR_OUT=$work/$name "$work/hw_run" "$core" - "$frames" swanstation_GPU_Renderer=Auto \
    swanstation_CPU_ExecutionMode=Interpreter "$@" > "$work/run.log" 2>&1 || rc=$?
  [ $rc -eq 77 ] && exit 77
  if [ $rc -ne 0 ]; then
    echo "$name: exit $rc"
    grep -v "disk control" "$work/run.log" | tail -n 12
    failed=1
    continue
  fi
  if grep "second colour, trying without" "$work/run.log" > /dev/null; then
    echo "$name: drawn without a second colour"
    failed=1
  fi
  if grep "Metal refused the" "$work/run.log" > /dev/null; then
    echo "$name: drawn in software"
    grep -v "disk control" "$work/run.log" | tail -n 4
    failed=1
    continue
  fi
  # A GPU puts its edges and samples where it likes.
  if ! near=$(python3 "$tests/compare_pictures.py" "$dir/$name.ppm" "$work/$name-$((frames - 1)).ppm" "${NEAR:-1.5}" 2>&1); then
    failed=1
  fi
  echo "$name: $near"
  [ -n "${KEEP:-}" ] && mkdir -p "$KEEP" && cp "$work/$name-$((frames - 1)).ppm" "$KEEP/$name.ppm"
done < "$tests/metal/pictures.txt"
[ -n "${refused:-}" ] && printf '%s\n' "$refused"
# and which ways to ask for a level a Mac takes, where the one the shaders have is not
grep "^adaptive.*DIFFERENT" "$work/shaders.log" > /dev/null && grep "^adaptive, level\|^level" "$work/shaders.log" | cut -d'(' -f1
exit $failed
