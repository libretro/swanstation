#!/bin/sh
# The Metal renderer on a Mac's GPU, against the pictures of the stand-in:
#
#   sh tests/metal/mac_check.sh <core> <directory>
#
# The directory is what METAL_KEEP=<directory> tests/run_tests.sh core metal
# left on Linux: the test programs, which a Mac's compiler does not make, and
# the pictures. Each is drawn again here, under Metal's API validation. Exits
# 77 when there is no Metal device.
set -u
[ $# -eq 2 ] || { sed -n '2,10p' "$0"; exit 2; }
core=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
dir=$(cd "$2" && pwd)
tests=$(cd "$(dirname "$0")/.." && pwd)
work=${WORK:-$(mktemp -d)}
export MTL_DEBUG_LAYER=1 HWR_API=metal HWR_HOLD=1

cc -O1 -DHWR_METAL -I"$tests/../dep/libretro-common/include" "$tests/harness/hw_run.c" -o "$work/hw_run" \
  -framework Metal -framework Foundation -lobjc || exit 1

failed=0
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
  # A GPU puts its edges and samples where it likes.
  if ! near=$(python3 "$tests/compare_pictures.py" "$dir/$name.ppm" "$work/$name-$((frames - 1)).ppm" "${NEAR:-1.5}" 2>&1); then
    failed=1
  fi
  echo "$name: $near"
  [ -n "${KEEP:-}" ] && mkdir -p "$KEEP" && cp "$work/$name-$((frames - 1)).ppm" "$KEEP/$name.ppm"
done < "$tests/metal/pictures.txt"
exit $failed
