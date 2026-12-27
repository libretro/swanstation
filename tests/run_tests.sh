#!/bin/sh
# Regression tests that run the core headless with test ROMs in place of the BIOS.
#
# usage: tests/run_tests.sh core.so suite [args]
#   mdec                              MDEC decode, compared with tests/mdec_decode.expected
#                                     and, with the newer routines, tests/mdec_decode_new.expected
#   polyline                          long GPU poly-lines, compared with tests/gpu_polyline.expected,
#                                     and lines of every kind, with tests/vram_lines.expected
#   polygon                           random triangles, quads and rectangles in every texture,
#                                     shading, semi-transparency, dithering, mask and clipping
#                                     combination, compared with tests/gpu_polygon.expected,
#                                     and ones on top of themselves, with tests/vram_overlaps.expected,
#                                     and with their palette changed, with tests/vram_palettes.expected,
#                                     and over their own texture, with tests/vram_feedback.expected
#   regfuzz [first] [last] [frames]   register fuzzer, one run per seed (default 1 20 120)
#   statefuzz [first] [last] [iters]  corrupted save states loaded into a fuzzed system (default 1 3 150)
#   mdecstate                         MDEC states with table commands short of parameters, unknown
#                                     states and a block write-out with nothing scheduled must be
#                                     rejected, valid pending table commands loaded; all must save again
#   eventstate                        timing events already due or that would run with negative elapsed
#                                     time, and a GPU CRTC event postponed past a CPU slice or with
#                                     another period or interval, must be rejected; in-range ones and
#                                     real states loaded at the lowest and highest clocks; all must save
#   gpustate                          poly-lines in progress with no first vertex or whose saved command
#                                     is not a poly-line must be rejected, real ones loaded and their
#                                     terminator drawn; all must save
#   rollback                          every byte of the CPU section head set to 0xFF in turn and
#                                     loaded as a netplay rollback (no fallback copy); frames still run
#                                     after each rejected load
#   pad                               both ports polled continuously (DualShock, NeGcon Rumble); a
#                                     save/load/save round trip leaves the Pad section unchanged, and
#                                     a loaded state runs its next frame as the original run did; then
#                                     each byte of the DualShock's state is corrupted and loaded in turn
#   disk                              M3U entries swapped, removed and re-added through disk control,
#                                     an empty drive closed and that state loaded,
#                                     with a save state from before the swap loaded after it, and
#                                     path/label queries with missing, empty and short buffers
#   reload                            the core re-initialized under a new environment, with a
#                                     second logger and then none; no call reaches a replaced logger
#   chd                               sectors read through the CD-ROM controller from a cue sheet's
#                                     image and from a CHD of the same disc, compared with
#                                     tests/cd_read.expected
#   bus                               the memory control registers and what is next to them, a bus
#                                     error on an instruction, endless debug output, and RAM and its
#                                     mirrors in every width before and after a save state
#   cpu                               pseudo-random programs with every instruction, delay slot and
#                                     exception, and the GTE's commands: they come to the same in all
#                                     three execution modes, and while changing between them
#                                     (tests/cpu_ops.expected)
#   ram                               loads and stores from recompiled code to addresses that are
#                                     somewhere else each time, over code and with the cache
#                                     isolated: what they come to and how many cycles they take is
#                                     the same however RAM is reached (tests/ram_access.expected)
#   cheats                            the codes of tests/cheats.txt, compared with
#                                     tests/cheats.expected
#   exe                               PS-EXE and PSF programs, with libraries, longer than their file
#                                     and broken, against the words RAM must hold
#   openbios                          with the OpenBIOS the core brings: a program is started, and a
#                                     disc's is with and without its shell being skipped
#   cdcommands                        the CD-ROM's commands, their answers and interrupts, seeks, data
#                                     by register and by DMA, CD audio with reports and XA audio,
#                                     compared with tests/cd_commands.expected, read ahead by a
#                                     thread and without one; states of a drive that is busy with
#                                     no disc in it must be rejected
#   hash                              XXH3's 128-bit hash and XXH64 against known answers, one-shot
#                                     and streamed, with and without a seed; texture replacement
#                                     names, cache keys and game codes are made of them
#   cdformats                         one disc as cue/bin, mds/mdf, ecm, pbp (one and two discs), m3u,
#                                     an in-memory copy and under PPF patches of versions 1 to 3: every
#                                     sector, the table of contents, sub-channel Q with an SBI file and
#                                     files read through ISO 9660, with and without file mappings
#   dmashort                          a DMA transfer that asks MDEC out for more words than it has,
#                                     with the address stepping forwards and backwards: the words
#                                     it does not have leave RAM as it was
#   memcard                           a memory card formatted, written and read through the serial
#                                     protocol, saved to its file and opened again
#   controllers                       every type of controller sent the poll and configuration commands
#                                     with pseudo-random parameters and pseudo-random input held,
#                                     alone in a port and behind multitaps, buttons read one at a
#                                     time and as a mask, compared with tests/pad_commands_*.expected
#   spu                               transfers to and from SPU RAM through DMA and the data register,
#                                     with blocks longer than the queue and one stopped at its end
#   bitlayout                         every bit-field of the CPU, GTE and timer registers set alone, against
#                                     the mask it has on the console; build it with -DMSB_FIRST for
#                                     a big-endian host (CC and RUN choose the compiler and runner)
#   c89                               every source in src that is for the machine CC compiles for, read as
#                                     strict C89: what MSVC would not take is an error. The core is
#                                     not run. MinGW's CC looks at the Direct3D renderers too
#   image                             a PNG (RGBA and palette), a BMP, a run-length TGA and a JPEG
#                                     decoded with the decoders texture replacements are loaded
#                                     with, against the texels each must give
#   vulkan                            the Vulkan renderer's device negotiated as RetroArch does (v2,
#                                     made through the frontend's wrapper) and as a frontend without
#                                     v2 does (v1), then the renderer run on it as the opengl suite
#                                     does, both under the validation layer; needs a Vulkan driver,
#                                     e.g. lavapipe
#   d3d core.dll                      the Direct3D 11 and 12 renderers of a build for Windows, under
#                                     Wine: the same as opengl does, with core.so for what the
#                                     software renderer has; needs MinGW, Wine for 64-bit programs
#                                     and a display, e.g. from xvfb-run
#   deko3d                            the deko3d renderer's calls: memory refused at every point, the
#                                     size of its frames, and barriers between sampling an image and
#                                     rendering it; needs the directory of deko3d.h in DEKO3D_INCLUDE
#   display                           pictures with borders that move about, drawn into the core's own
#                                     buffer and into one the frontend lends: both must show the same
#   fields                            the lines of each field with and without interlacing, compared with
#                                     tests/field_lines.expected, with the dots of a line, and which lines
#                                     drawing leaves out with tests/field_skip.expected
#   display24                         a 24-bit picture shown from places where its lines run over the edge of
#                                     VRAM: it must look the same from all of them
#   vramwrite                         images written over pixels that the mask bit protects
#   runahead                          a console running ahead of its input reset while the input changes:
#                                     it must stay reset
#   gamesettings                      what games change of the settings, and that nothing of it is left
#                                     for the next one
#   gamecode                          the code and region of discs that name their program in different
#                                     ways or not at all, and a disc that needs an SBI file without one
#   clock                             timer interrupts every few ticks with the CPU slower and faster
#                                     than the console's: it must not stop
#   opengl                            the OpenGL renderer run on a desktop OpenGL context and on an
#                                     OpenGL ES 3 one, every entry point resolved through the
#                                     frontend, with no GL error after any frame, the context remade
#                                     part way and destroyed before or after the game, and pictures and
#                                     VRAM like the software renderer's; needs EGL and a driver that
#                                     makes a context with no display, e.g. Mesa
#   metal                             the Metal renderer on the stand-in for Metal in tests/metal, whose
#                                     build.sh makes the core this is run with and the hw_run beside
#                                     it (HW_RUN to name another): the pictures of
#                                     tests/metal/pictures.txt, against the software renderer's and,
#                                     with a Vulkan driver, e.g. lavapipe, the Vulkan renderer's; then
#                                     VRAM after fills, copies and writes, the context remade,
#                                     settings changed, states and runahead, a GPU far behind, and
#                                     Metal refusing each shader and pipeline state in turn, for which
#                                     the software renderer has to stand in.
#                                     METAL_KEEP names a directory for the programs and the pictures,
#                                     for tests/metal/mac_check.sh; METAL_ONLY picks pictures by name
#
# The Switch's memory for code (src/common/switch_host.c) is run
# on Linux by a core for 64-bit ARM made with tests/switch, whose system.c says
# what SWITCH_WAY and SWITCH_STATS do:
#   make -f Makefile.libretro CPU_ARCH=aarch64 CC=aarch64-linux-gnu-gcc \
#        SWITCH_HOST_TEST=1
#   CC=aarch64-linux-gnu-gcc FE_FASTMEM=LUT \
#        RUN="qemu-aarch64-static -cpu cortex-a72 -L /usr/aarch64-linux-gnu" \
#        tests/run_tests.sh swanstation_libretro.so bus
#
# UPDATE_EXPECTED=1 rewrites an expected file from the core under test.
# Needs clang, ld.lld and llvm-objcopy for the MIPS test ROMs, python3, and a
# host C compiler for the frontend. CC and FRONTEND_CFLAGS pick the host
# compiler and its flags (match the core's sanitizers), RUN what to run the
# frontend with if the core is for another processor; FE_CPU and FE_FASTMEM
# pick the core's CPU mode. A run fails on a nonzero exit, a sanitizer report
# or a hang (TIMEOUT seconds per run, default 300).
set -eu

CORE=$(readlink -f "$1")
SUITE=$2
shift 2

TESTS=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$(mktemp -d)}
CC=${CC:-cc}
CLANG=${CLANG:-clang}
LLD=${LLD:-ld.lld}
OBJCOPY=${OBJCOPY:-llvm-objcopy}
TIMEOUT=${TIMEOUT:-300}
export FE_CPU=${FE_CPU:-Recompiler}
export FE_FASTMEM=${FE_FASTMEM:-MMap}
export ASAN_OPTIONS=${ASAN_OPTIONS:-halt_on_error=1:detect_leaks=1}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}

mkdir -p "$WORK"

build_rom()
{
  name=$1
  flags="--target=mipsel-unknown-none -march=mips1 -mno-abicalls -fno-pic -G0 -O2 -ffreestanding -fno-builtin -nostdlib"
  # clang puts loads in the delay slots of branches to what uses them at once, where a MIPS I still has the old value
  flags="$flags -mllvm -disable-mips-delay-filler"
  for src in crt0.S "$name.c"; do
    if ! "$CLANG" $flags -c "$TESTS/guest/$src" -o "$WORK/${src%.*}.o" > "$WORK/cc.log" 2>&1; then
      cat "$WORK/cc.log"
      exit 1
    fi
    # clang calls MIPS I experimental; it is the console's CPU.
    grep -v "experimental" "$WORK/cc.log" || true
  done
  "$LLD" -T "$TESTS/guest/rom.ld" "$WORK/crt0.o" "$WORK/$name.o" -o "$WORK/$name.elf"
  "$OBJCOPY" -O binary -j .reset -j .magic -j .params -j .exc -j .text -j .rodata "$WORK/$name.elf" "$WORK/$name.rom"
}

build_frontend()
{
  "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$TESTS/../src/libretro" -I"$TESTS/../dep/libretro-common/include" \
    "$TESTS/harness/frontend.c" -o "$WORK/frontend" -ldl
}

# run_rom rom seed mode frames [content]: runs one ROM in its own BIOS directory; output in $WORK/run.log
run_rom()
{
  dir="$WORK/bios-$2"
  rm -rf "$dir"
  mkdir -p "$dir"
  python3 "$TESTS/guest/mkrom.py" "$WORK/$1.rom" "$dir/bios.bin" "$2" "$3"
  rc=0
  FE_DIR="$dir" timeout "$TIMEOUT" ${RUN:-} "$WORK/frontend" "$CORE" "$4" ${5:-} > "$WORK/run.log" 2>&1 || rc=$?
  rm -rf "$dir"
  if [ $rc -ne 0 ] || grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer|WARNING: ThreadSanitizer" "$WORK/run.log"; then
    [ $rc -eq 124 ] && echo "timed out after $TIMEOUT s"
    cat "$WORK/run.log"
    return 1
  fi
  return 0
}

# run_golden rom frames dump_words cases [pairs=N]
run_golden()
{
  build_rom "$1"
  if ! RAMDUMP=0:$3 run_rom "$1" 1 0 "$2" ${CONTENT:-}; then
    echo "$1: run failed"
    exit 1
  fi
  python3 "$TESTS/check_expected.py" "$WORK/run.log" "$TESTS/${EXPECTED:-$1}.expected" "$4" ${5:-} ||
    [ "${UPDATE_EXPECTED:-0}" = 1 ]
}

[ "$SUITE" = c89 ] || build_frontend

# The hardware renderer against the software one, on a driver that draws on the CPU:
# run_hardware OpenGL|Vulkan|D3D11|D3D12 gl|gles|vulkan|d3d11|d3d12
run_hardware() {
  renderer=$1
  api=$2
  dir="$WORK/bios-gl"
  rm -rf "$dir"
  mkdir -p "$dir"
  python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_display.rom" "$dir/bios.bin" 1 0
  if ! GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 300 \
    swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
    swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1 ||
    grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
    cat "$WORK/run.log"
    echo "$SUITE: $api failed"
    exit 1
  fi
  grep "^gl_run:" "$WORK/run.log"

  # A picture with uneven borders is where the software renderer has it. These are from before the context
  # is made anew, which takes a frame that is not looked at.
  build_rom display_range
  want=$(FE_BOX=1 run_rom display_range 1 0 160 "$WORK/disc.cue" && grep "^box:" "$WORK/run.log" | head -n 12)
  python3 "$TESTS/guest/mkrom.py" "$WORK/display_range.rom" "$dir/bios.bin" 1 0
  GLR_BOX=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 160 \
    swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
    swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1 || true
  have=$(grep "^box:" "$WORK/run.log" | head -n 12)
  if [ -z "$want" ] || [ "$have" != "$want" ]; then
    cat "$WORK/run.log"
    echo "$SUITE: $api, the software renderer has the pictures at:"
    echo "$want"
    exit 1
  fi

  # The same 24-bit picture from each place in VRAM, as in display24.
  build_rom display_24bit
  for mode in 0 1 2 3 4; do
    python3 "$TESTS/guest/mkrom.py" "$WORK/display_24bit.rom" "$dir/bios.bin" 1 "$mode"
    if ! GLR_PICTURE=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 90 \
      swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
      swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1; then
      cat "$WORK/run.log"
      echo "$SUITE: $api, 24-bit place $mode failed"
      exit 1
    fi
    picture=$(grep "^picture:" "$WORK/run.log")
    [ "$mode" = 0 ] && want=$picture
    if [ "$picture" != "$want" ]; then
      echo "$SUITE: $api, 24-bit place 0: $want, place $mode: $picture"
      exit 1
    fi
  done

  # What is in VRAM after fills, copies and writes is what the software renderer has there.
  build_rom vram_ops
  for case in "1 0 1" "2 0 2" "3 0 3" "1 1 1" "1 2 2" "3 3 1" "4 3 2" "1 4 1" "2 4 2" "1 5 1" "2 5 1" "1 6 1" "2 6 1" "1 7 1" "2 7 1" "3 7 1" "1 8 1" "2 8 1" "1 9 1" "2 9 1" "1 10 2" "2 10 3" "3 10 4" "1 11 1" "2 11 1" "1 14 1" "2 14 2"; do
    set -- $case
    want=$(RAMDUMP=0:26 run_rom vram_ops "$1" "$2" 260 "$WORK/disc.cue" && grep "^0000" "$WORK/run.log")
    python3 "$TESTS/guest/mkrom.py" "$WORK/vram_ops.rom" "$dir/bios.bin" "$1" "$2"
    # There is no mask bit to check in PGXP's depth mode, so it runs what has none.
    pgxp_depth=false
    [ "$2" = 2 ] && pgxp_depth=true
    # What PGXP leaves where it is has the console's texels too.
    pgxp=$pgxp_depth
    [ "$1 $2" = "2 8" ] && pgxp=true
    GLR_RAMDUMP=26 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 260 \
      swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
      swanstation_CPU_FastmemMode="$FE_FASTMEM" swanstation_GPU_TrueColor=false \
      swanstation_GPU_ResolutionScale="$3" swanstation_GPU_PGXPEnable=$pgxp \
      swanstation_GPU_PGXPDepthBuffer=$pgxp_depth > "$WORK/run.log" 2>&1 || true
    have=$(grep "^0000" "$WORK/run.log") || true
    if ! echo "$want" | grep -q "^00000000 00c0ffee" || [ "$have" != "$want" ]; then
      cat "$WORK/run.log"
      echo "$SUITE: $api, seed $1, mode $2, scale $3: VRAM is not what the software renderer has:"
      echo "$want"
      exit 1
    fi
  done

  # A light gun's crosshair is there with the context made anew, too, also where it goes over the edges.
  python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_display.rom" "$dir/bios.bin" 1 0
  want=
  for gun in "" 0 -32000 32000; do
    if ! env ${gun:+GLR_GUN=$gun} GLR_PICTURE=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" \
      "$CORE" "$WORK/disc.cue" 40 swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
      swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1; then
      cat "$WORK/run.log"
      echo "$SUITE: $api, crosshair at $gun failed"
      exit 1
    fi
    picture=$(grep "^picture:" "$WORK/run.log")
    if [ -z "$gun" ]; then
      want=$picture
    elif [ "$picture" = "$want" ]; then
      echo "$SUITE: $api, there is no crosshair at $gun"
      exit 1
    fi
  done

  # Running each frame twice from a state changes nothing, whether VRAM is in it or stays in a texture.
  python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_display.rom" "$dir/bios.bin" 1 0
  want=
  for states in "" 1 2; do
    if ! env ${states:+GLR_STATES=$states} GLR_PICTURE=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" \
      "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 60 swanstation_GPU_Renderer=$renderer \
      swanstation_GPU_ResolutionScale=2 swanstation_CPU_ExecutionMode="$FE_CPU" \
      swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1; then
      cat "$WORK/run.log"
      echo "$SUITE: $api, states $states failed"
      exit 1
    fi
    picture=$(grep "^picture:" "$WORK/run.log")
    [ -z "$states" ] && want=$picture
    if [ "$picture" != "$want" ]; then
      echo "$SUITE: $api, without states: $want, with $states: $picture"
      exit 1
    fi
  done

  # An option that changes on the way comes to the same picture as one that is there from the start.
  for case in "ResolutionScale 2 4 Disabled" "ResolutionScale 2 4 Box" "ResolutionScale 4 1 Box" \
    "ResolutionScale 4 2 Adaptive" \
    "DownsampleMode Disabled Box Disabled" "MSAA 1 4 Disabled" "TextureFilter Nearest Bilinear Disabled"; do
    set -- $case
    python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_display.rom" "$dir/bios.bin" 1 0
    want=
    for change in "" "60:swanstation_GPU_$1=$3"; do
      first=$3
      [ -n "$change" ] && first=$2
      if ! GLR_CHANGE=$change GLR_PICTURE=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" \
        "$WORK/disc.cue" 91 "swanstation_GPU_$1=$first" swanstation_GPU_Renderer=$renderer \
        swanstation_GPU_DownsampleMode="$4" swanstation_CPU_ExecutionMode="$FE_CPU" \
        swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1; then
        cat "$WORK/run.log"
        echo "$SUITE: $api, $1 $2 to $3 failed"
        exit 1
      fi
      picture=$(grep "^picture:" "$WORK/run.log")
      [ -z "$change" ] && want=$picture
      if [ "$picture" != "$want" ]; then
        echo "$SUITE: $api, $1 $2 to $3 with downsampling $4: $picture, and $want from the start"
        exit 1
      fi
    done
  done

  # Interlaced, a picture that is drawn larger and brought down again is where a native one is.
  build_rom gpu_readback
  python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_readback.rom" "$dir/bios.bin" 1 2
  want=
  for scale in 1 2; do
    GLR_BOX=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" "$WORK/disc.cue" 91 \
      swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
      swanstation_CPU_FastmemMode="$FE_FASTMEM" swanstation_GPU_DisableInterlacing=false \
      swanstation_GPU_ResolutionScale=$scale swanstation_GPU_DownsampleMode=Box > "$WORK/run.log" 2>&1 || true
    # Where it starts: the last line depends on the scale, as fields do.
    have=$(grep "^box:" "$WORK/run.log" | tail -n 1 | cut -d " " -f 2)
    [ $scale = 1 ] && want=$have
    if [ -z "$want" ] || [ "$have" != "$want" ]; then
      cat "$WORK/run.log"
      echo "$SUITE: $api, downsampled from $scale: $have, native: $want"
      exit 1
    fi
  done

  # What the software renderer kept alongside reads back has to be what is on screen, also after a
  # runahead went back to an earlier frame.
  build_rom gpu_readback
  for case in "0 true 0" "0 false 0" "1 true 2"; do
    set -- $case
    python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_readback.rom" "$dir/bios.bin" 1 "$1"
    for soft in false true; do
      if ! GLR_INPUT=$3 GLR_PICTURE=1 GLR_API=$api GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" \
        "$WORK/disc.cue" 91 swanstation_GPU_Renderer=$renderer swanstation_CPU_ExecutionMode="$FE_CPU" \
        swanstation_CPU_FastmemMode="$FE_FASTMEM" swanstation_GPU_DisableInterlacing="$2" \
        swanstation_Main_RunaheadFrameCount="$3" \
        swanstation_GPU_UseSoftwareRendererForReadbacks=$soft > "$WORK/run.log" 2>&1; then
        cat "$WORK/run.log"
        echo "$SUITE: $api, readback failed"
        exit 1
      fi
      picture=$(grep "^picture:" "$WORK/run.log")
      [ $soft = false ] && want=$picture
      if [ "$picture" != "$want" ]; then
        echo "$SUITE: $api, progressive $2, runahead $3: $want, with software readbacks $picture"
        exit 1
      fi
    done
  done
}

case "$SUITE" in
  mdec)
    run_golden mdec_decode 1500 160 20 pairs=16
    # The same streams through the newer decoding routines.
    FE_OLDMDEC=false EXPECTED=mdec_decode_new run_golden mdec_decode 1500 160 20 pairs=16
    ;;

  dmashort)
    run_golden dma_short 120 160 2 pairs=2
    ;;

  polyline)
    run_golden gpu_polyline 600 80 4
    # Lines and poly-lines of every kind among other commands; Beetle PSX's software renderer comes to the same.
    build_rom vram_ops
    if ! RAMDUMP=0:25 run_rom vram_ops 1 6 260 || ! grep "^0000" "$WORK/run.log" | cmp - "$TESTS/vram_lines.expected"; then
      cat "$WORK/run.log"
      echo "polyline: VRAM is not what it was"
      exit 1
    fi
    ;;

  polygon)
    run_golden gpu_polygon 2400 152 24
    # What is on top of itself, or starts from either of two corners, and palettes that change while they are in use;
    # Beetle PSX's software renderer comes to the same.
    build_rom vram_ops
    for case in "11 vram_overlaps" "12 vram_palettes" "13 vram_feedback"; do
      set -- $case
      if ! RAMDUMP=0:25 run_rom vram_ops 1 "$1" 260 || ! grep "^0000" "$WORK/run.log" | cmp - "$TESTS/$2.expected"; then
        cat "$WORK/run.log"
        echo "polygon: VRAM is not what it was"
        exit 1
      fi
    done
    ;;

  regfuzz)
    build_rom regfuzz
    python3 "$TESTS/make_disc.py" "$WORK"
    first=${1:-1}
    last=${2:-20}
    frames=${3:-120}
    seed=$first
    while [ "$seed" -le "$last" ]; do
      if ! run_rom regfuzz "$seed" 0xFFFFFFFF "$frames" "$WORK/disc.cue"; then
        echo "regfuzz: seed $seed failed"
        exit 1
      fi
      seed=$((seed + 1))
    done
    echo "regfuzz: seeds $first-$last passed"
    ;;

  statefuzz)
    build_rom regfuzz
    python3 "$TESTS/make_disc.py" "$WORK"
    first=${1:-1}
    last=${2:-3}
    iters=${3:-150}
    seed=$first
    while [ "$seed" -le "$last" ]; do
      if ! STATEFUZZ=$iters SEED=$seed run_rom regfuzz "$seed" 0xFFFFFFFF 120 "$WORK/disc.cue"; then
        echo "statefuzz: seed $seed failed"
        exit 1
      fi
      grep "state fuzz:" "$WORK/run.log"
      seed=$((seed + 1))
    done
    echo "statefuzz: seeds $first-$last passed"
    ;;

  mdecstate)
    build_rom mdec_state
    # MDEC section with both FIFOs empty: status (4), DMA in/out (1+1), FIFO sizes (4+4),
    # state (1) at 14, remaining halfwords (4) at 15. States: 2 WritingMacroblock,
    # 3 SetIqTable, 4 SetScaleTable, 5 NoCommand (last).
    for c in 3:32:loaded 3:64:loaded 4:64:loaded 3:0:rejected 3:2:rejected 3:66:rejected \
      4:0:rejected 4:32:rejected 2:0:rejected 6:0:rejected; do
      state=${c%%:*}
      rest=${c#*:}
      halfwords=${rest%%:*}
      expect=${rest#*:}
      patch=$(printf 'MDEC+14:%x,MDEC+15:%x,MDEC+16:0,MDEC+17:0,MDEC+18:0' "$state" "$halfwords")
      if ! STATEFUZZ=1 STATEFUZZ_PATCH="$patch" run_rom mdec_state 1 0 10; then
        echo "mdecstate: state $state, $halfwords halfwords failed"
        exit 1
      fi
      if ! grep -q "patched state $expect" "$WORK/run.log" || ! grep -q "patched state saved" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "mdecstate: state $state, $halfwords halfwords: expected $expect and saved"
        exit 1
      fi
    done
    echo "mdecstate: passed"
    ;;

  eventstate)
    build_rom mdec_state
    # Each event record is its name (u32 length, bytes) then downcount, time since
    # last run, period and interval, each a little-endian s32 at +0, +4, +8, +12.
    le32()
    {
      v=$(( $3 & 0xFFFFFFFF ))
      printf '%s+%d:%x,%s+%d:%x,%s+%d:%x,%s+%d:%x' "$1" "$2" $((v & 255)) "$1" $(($2 + 1)) $(((v >> 8) & 255)) \
        "$1" $(($2 + 2)) $(((v >> 16) & 255)) "$1" $(($2 + 3)) $(((v >> 24) & 255))
    }
    crtc="GPU CRTC Tick"
    spu="SPU Sample"
    for c in \
      "loaded 100 $(le32 "$crtc" 0 1),$(le32 "$crtc" 4 0)" \
      "loaded 50 $(le32 "$crtc" 0 1),$(le32 "$crtc" 4 0)" \
      "loaded 100 $(le32 "$spu" 0 1),$(le32 "$spu" 4 -1)" \
      "loaded 100 $(le32 "$spu" 0 3100000),$(le32 "$spu" 4 -3000000)" \
      "loaded 160 $(le32 "$spu" 0 5100000),$(le32 "$spu" 4 -5000000)" \
      "rejected 100 $(le32 "$spu" 0 5100000),$(le32 "$spu" 4 -5000000)" \
      "rejected 100 $(le32 "$spu" 0 0),$(le32 "$spu" 4 0)" \
      "rejected 100 $(le32 "$spu" 0 -1000),$(le32 "$spu" 4 2000)" \
      "rejected 100 $(le32 "$crtc" 0 -1000),$(le32 "$crtc" 4 2000)" \
      "rejected 100 $(le32 "$spu" 0 1),$(le32 "$spu" 4 -2)" \
      "rejected 100 $(le32 "$crtc" 0 0x3FFFFFFF)" \
      "rejected 160 $(le32 "$crtc" 0 0x3FFFFFFF)" \
      "rejected 100 $(le32 "$crtc" 4 0x3FFFFFFF)" \
      "rejected 100 $(le32 "$crtc" 8 2)" \
      "rejected 100 $(le32 "$crtc" 12 2)"; do
      expect=${c%% *}
      rest=${c#* }
      clock=${rest%% *}
      patch=${rest#* }
      if ! FE_OVERCLOCK=$clock STATEFUZZ=1 STATEFUZZ_PATCH="$patch" run_rom mdec_state 1 0 10; then
        echo "eventstate: $patch at $clock% failed"
        exit 1
      fi
      if ! grep -q "patched state $expect" "$WORK/run.log" || ! grep -q "patched state saved" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "eventstate: $patch at $clock%: expected $expect and saved"
        exit 1
      fi
    done
    # States saved at frame ends across a run at the lowest and highest clocks load again.
    build_rom gpu_polyline
    for clock in 50 160; do
      for frames in 1 17 60 121; do
        if ! FE_OVERCLOCK=$clock STATEFUZZ=0 run_rom gpu_polyline 1 0 $frames; then
          echo "eventstate: state saved after $frames frames at $clock% failed"
          exit 1
        fi
      done
    done
    echo "eventstate: passed"
    ;;

  gpustate)
    build_rom gpu_state
    # GPU section with an empty FIFO: blitter state (1) at 135, blit buffer length at 164, render
    # command after it (top byte at 175 when empty, 187 holding mode 1's three words). Bus+576 is
    # RAM[0x200], which makes the ROM write a terminator. States: 0 Idle, 3 DrawingPolyLine.
    go="Bus+576:1"
    for c in \
      "0 rejected GPU+135:3,GPU+175:48" \
      "0 rejected GPU+135:3,GPU+175:58" \
      "1 loaded -" \
      "1 loaded GPU+187:58" \
      "1 rejected GPU+135:0" \
      "1 rejected GPU+187:40" \
      "1 rejected GPU+187:50" \
      "1 rejected GPU+187:3e" \
      "1 rejected GPU+187:60" \
      "1 rejected GPU+187:28"; do
      mode=${c%% *}
      rest=${c#* }
      expect=${rest%% *}
      patch=${rest#* }
      [ "$patch" = "-" ] && patch=$go || patch="$patch,$go"
      if ! STATEFUZZ=1 STATEFUZZ_PATCH="$patch" run_rom gpu_state 1 "$mode" 10; then
        echo "gpustate: mode $mode, $patch failed"
        exit 1
      fi
      if ! grep -q "patched state $expect" "$WORK/run.log" || ! grep -q "patched state saved" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "gpustate: mode $mode, $patch: expected $expect and saved"
        exit 1
      fi
    done
    echo "gpustate: passed"
    ;;

  rollback)
    build_rom regfuzz
    python3 "$TESTS/make_disc.py" "$WORK"
    if ! FE_STATE_CONTEXT=rollback STATEFUZZ=1 STATEFUZZ_SWEEP=CPU:400 \
      run_rom regfuzz 1 0xFFFFFFFF 120 "$WORK/disc.cue"; then
      echo "rollback: failed"
      exit 1
    fi
    grep "state fuzz:" "$WORK/run.log"
    ;;

  pad)
    build_rom pad_poll
    python3 "$TESTS/make_disc.py" "$WORK"
    if ! PADTEST=1 run_rom pad_poll 1 0 30 "$WORK/disc.cue"; then
      echo "pad: failed"
      exit 1
    fi
    grep "pad test:" "$WORK/run.log"
    # Every byte of the DualShock's state set to 0xFF in turn, loaded as a rollback with frames run after each.
    if ! FE_PADS=1 FE_STATE_CONTEXT=rollback STATEFUZZ=1 STATEFUZZ_SWEEP=Controller:96 \
      run_rom pad_poll 1 0 30 "$WORK/disc.cue"; then
      echo "pad: controller sweep failed"
      exit 1
    fi
    grep "state fuzz:" "$WORK/run.log"
    ;;

  spu)
    run_golden spu_transfer 60 160 5
    run_golden spu_voice 300 160 12
    ;;

  controllers)
    # kind:devices:multitap mode
    for c in pads:0x101,0x105:Disabled joysticks:0x205,0x405:Disabled negcon:0x305,0x102:Disabled \
      guncon:0x104,0x104:Disabled multitap:0x105,0x405,0x205,0x101,0x305,0x105,0x102,0x101:BothPorts; do
      kind=${c%%:*}
      rest=${c#*:}
      mode=${rest#*:}
      export FE_DEVICES="${rest%%:*}" FE_INPUT=7
      export FE_OPTIONS="ControllerPorts_MultitapMode=$mode;Controller1_TwistResponse=quadratic;Controller1_AnalogDPadInDigitalMode=true"
      EXPECTED="pad_commands_$kind" run_golden pad_commands 400 160 16
      if [ "${UPDATE_EXPECTED:-0}" != 1 ]; then
        FE_BITMASKS=1 EXPECTED="pad_commands_$kind" run_golden pad_commands 400 160 16
      fi
    done
    ;;

  disk)
    build_rom gpu_polyline
    python3 "$TESTS/make_disc.py" "$WORK" disc1
    python3 "$TESTS/make_disc.py" "$WORK" disc2
    printf 'disc1.cue\ndisc2.cue\n' > "$WORK/discs.m3u"
    if ! DISKTEST="$WORK/disc2.cue" run_rom gpu_polyline 1 0 120 "$WORK/discs.m3u"; then
      echo "disk: failed"
      exit 1
    fi
    grep "disk test:" "$WORK/run.log"
    # The entry to start with is taken if its path is the one named, and the first one otherwise.
    for c in "1:$WORK/disc2.cue=1" "1:$WORK/other.cue=0" "1:=1" "7:$WORK/disc2.cue=0" "0:$WORK/disc1.cue=0"; do
      if ! FE_INITIAL="${c%=*}" run_rom gpu_polyline 1 0 10 "$WORK/discs.m3u" ||
        ! grep -q "^started with entry ${c##*=} of 2" "$WORK/run.log"; then
        grep "^started" "$WORK/run.log" || true
        echo "disk: starting with ${c%=*} failed"
        exit 1
      fi
    done
    ;;

  reload)
    build_rom gpu_polyline
    python3 "$TESTS/make_disc.py" "$WORK"
    if ! RELOADTEST=1 run_rom gpu_polyline 1 0 30 "$WORK/disc.cue"; then
      echo "reload: failed"
      exit 1
    fi
    grep "reload test:" "$WORK/run.log"
    ;;

  chd)
    build_rom cd_read
    python3 "$TESTS/make_disc.py" "$WORK"
    python3 "$TESTS/make_chd.py" "$WORK"
    for image in disc.cue disc.chd; do
      if ! RAMDUMP=0:96 run_rom cd_read 1 0 1500 "$WORK/$image"; then
        echo "chd: $image failed"
        exit 1
      fi
      python3 "$TESTS/check_expected.py" "$WORK/run.log" "$TESTS/cd_read.expected" 16
    done
    ;;

  bus)
    # Cached and mapped RAM views, and none.
    for m in LUT:Recompiler MMap:Recompiler Disabled:Interpreter; do
      FE_FASTMEM=${m%%:*} FE_CPU=${m#*:} FE_RESTORE=1 run_golden bus_access 200 200 5
      if ! grep -q "^00000300 00000000" "$WORK/run.log"; then
        grep "^00000300" "$WORK/run.log"
        echo "bus: with $m the mirrors of RAM differ from it"
        exit 1
      fi
    done
    ;;

  ram)
    for m in Disabled:false LUT:false MMap:false MMap:true; do
      echo "ram: ${m%%:*}, rewriting ${m#*:}"
      FE_FASTMEM=${m%%:*} FE_OPTIONS=CPU_FastmemRewrite=${m#*:} run_golden ram_access 300 200 4
    done
    ;;

  cpu)
    # The recompiler leaves out breakpoints, and what is written right ahead.
    for m in Interpreter:12 CachedInterpreter:12 Recompiler:10; do
      echo "cpu: ${m%%:*}"
      FE_CPU=${m%%:*} run_golden cpu_ops 1200 200 "${m#*:}"
    done
    echo "cpu: changing modes"
    FE_CPU_SWITCH=7 run_golden cpu_ops 1200 200 10
    ;;

  cheats)
    FE_CHEATS="$TESTS/cheats.txt" run_golden cheats 60 160 28
    ;;

  exe)
    build_rom cheats
    python3 "$TESTS/make_exe.py" "$WORK"
    for c in one.exe=0x10000:1:0:1536,0x11800:0:0:16 tail.exe=0x10000:1:0:1536,0x11800:0:0:16 \
      two.psf=0x10000:1:0:1536,0x11800:0:0:16 \
      main.psf=0x10000:3:0:2048,0x12000:2:0:2048,0x14000:0:0:16,0x18000:4:0:1024 \
      bad1.psf= bad2.psf= bad3.psf= bad4.psf=; do
      file=${c%%=*}
      want=${c#*=}
      rc=0
      RAMDUMP=0x10000:12288 run_rom cheats 1 0 20 "$WORK/$file" > /dev/null || rc=$?
      if [ -z "$want" ]; then
        # These must not load, and not crash either.
        if ! grep -q "^load failed" "$WORK/run.log" || grep -qE "runtime error|Sanitizer" "$WORK/run.log"; then
          cat "$WORK/run.log"
          echo "exe: $file: expected not to load"
          exit 1
        fi
      elif [ $rc -ne 0 ] || ! python3 "$TESTS/check_exe.py" "$WORK/run.log" $(echo "$want" | tr , ' '); then
        grep -v "^0" "$WORK/run.log" || true
        echo "exe: $file failed"
        exit 1
      fi
    done
    echo "exe: passed"
    ;;

  openbios)
    python3 "$TESTS/make_exe.py" "$WORK"
    python3 "$TESTS/make_iso.py" "$WORK" boot E \
      'BOOT=cdrom:\\PSX.EXE;1\r\nTCB=4\r\nEVENT=10\r\nSTACK=801FFF00\r\n' "$WORK/start.exe"
    mkdir -p "$WORK/no-bios"
    # content, whether the shell is skipped, frames, whether the program has started then
    for c in start.exe:false:60:00c0ffee boot.cue:true:300:00c0ffee boot.cue:false:300:00000000 \
      boot.cue:false:1000:00c0ffee; do
      content=${c%%:*} want=${c##*:}
      fast=${c#*:} fast=${fast%%:*}
      frames=${c%:*} frames=${frames##*:}
      if ! FE_DIR="$WORK/no-bios" FE_OPTIONS=BIOS_PatchFastBoot=$fast RAMDUMP=0x18000:3 timeout "$TIMEOUT" ${RUN:-} \
        "$WORK/frontend" "$CORE" "$frames" "$WORK/$content" > "$WORK/run.log" 2>&1 ||
        ! grep -q "^00018000 $want" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "openbios: $content, fast boot $fast, after $frames frames: expected $want"
        exit 1
      fi
      # Asked to count 312 with interrupts, the BIOS has the timer count lines (bit 8).
      if [ "$want" = 00c0ffee ] && ! grep -q "^00018008 .....[159d]5[89]" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "openbios: timer 1 does not count lines"
        exit 1
      fi
    done
    echo "openbios: passed"
    ;;

  cdcommands)
    python3 "$TESTS/make_disc.py" "$WORK" xadisc xa
    CONTENT="$WORK/xadisc.cue"
    run_golden cd_commands 6000 160 8
    if [ "${UPDATE_EXPECTED:-0}" != 1 ]; then
      FE_OPTIONS="CDROM_ReadaheadSectors=0" run_golden cd_commands 6000 160 8
    fi
    # A drive that reads, plays or seeks with no disc in it (the state is the fifth byte).
    for state in 3 4 7 8 d; do
      if ! STATEFUZZ=1 STATEFUZZ_PATCH="CDROM+4:$state" run_rom cd_commands 1 0 10 ||
        ! grep -q "patched state rejected" "$WORK/run.log" || ! grep -q "patched state saved" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "cdcommands: drive state $state with no disc: expected rejected and saved"
        exit 1
      fi
    done
    ;;

  hash)
    lrc="$TESTS/../dep/libretro-common"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$lrc/include" "$TESTS/harness/hash.c" "$lrc/encodings/encoding_xxh3.c" \
      "$lrc/encodings/encoding_xxh64.c" "$lrc/features/features_cpu.c" "$lrc/time/rtime.c" -o "$WORK/hash"
    if ! timeout "$TIMEOUT" "$WORK/hash" > "$WORK/run.log" 2>&1 ||
      grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
      cat "$WORK/run.log"
      echo "hash: failed"
      exit 1
    fi
    cat "$WORK/run.log"
    ;;

  c89)
    src="$TESTS/../src"
    skip='metal|deko3d'
    case $("$CC" -dumpmachine) in
      x86_64*mingw*) skip="$skip|_aarch" ;;
      x86_64*)       skip="$skip|_aarch|d3d" ;;
      aarch64*)      skip="$skip|_x64|_aarch32|d3d" ;;
      arm*)          skip="$skip|_x64|_aarch64|d3d" ;;
      *)             echo "c89: nothing is known about $("$CC" -dumpmachine)"; exit 1 ;;
    esac
    printf '%s\n' '#define GIT_VERSION ""' '#define GIT_HASH ""' '#define BUILD_DATE ""' > "$WORK/version.h"
    count=0
    failed=0
    for f in $(find "$src" -name '*.c' | grep -vE "$skip" | sort); do
      count=$((count + 1))
      # _GNU_SOURCE is for functions of the system, not for the language.
      if ! "$CC" ${FRONTEND_CFLAGS:-} -std=c89 -fsyntax-only -Werror=declaration-after-statement -Werror=vla \
        -Werror=implicit -D_GNU_SOURCE -D__LIBRETRO__ -DWITH_RECOMPILER -DWITH_MMAP_FASTMEM -DUSE_D3D12 -I"$src" -I"$WORK" \
        -isystem "$TESTS/../dep/libretro-common/include" -isystem "$TESTS/../dep/vulkan-headers/include" \
        -I"$TESTS/../dep/openbios" -idirafter "$TESTS/../dep/gl-headers/include" "$f" 2> "$WORK/cc.log"; then
        grep -E "error|from" "$WORK/cc.log" || cat "$WORK/cc.log"
        failed=$((failed + 1))
      fi
    done
    echo "c89: $count files, $failed failed"
    [ "$failed" -eq 0 ]
    ;;

  memcard)
    lrc="$TESTS/../dep/libretro-common"
    mkdir -p "$WORK/memcard"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -D__LIBRETRO__ -I"$lrc/include" -I"$TESTS/../src" \
      "$TESTS/harness/memory_card.c" "$TESTS/../src/core/memory_card.c" "$TESTS/../src/common/log.c" \
      "$TESTS/../src/common/state_wrapper.c" \
      "$lrc/streams/file_stream.c" "$lrc/vfs/vfs_implementation.c" "$lrc/encodings/encoding_utf.c" \
      "$lrc/file/file_path.c" "$lrc/file/file_path_io.c" "$lrc/compat/compat_strl.c" "$lrc/compat/fopen_utf8.c" \
      "$lrc/string/stdstring.c" "$lrc/string/rstrtod.c" "$lrc/time/rtime.c" -o "$WORK/memcard_test"
    if ! "$WORK/memcard_test" "$WORK/memcard" > "$WORK/run.log" 2>&1 ||
      grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
      cat "$WORK/run.log"
      echo "memcard: failed"
      exit 1
    fi
    cat "$WORK/run.log"
    ;;

  bitlayout)
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$TESTS/../dep/libretro-common/include" -I"$TESTS/../src" \
      "$TESTS/harness/bitlayout.c" -o "$WORK/bitlayout"
    if ! ${RUN:-} "$WORK/bitlayout"; then
      echo "bitlayout: failed"
      exit 1
    fi
    ;;

  cdformats)
    lrc="$TESTS/../dep/libretro-common"
    common="$TESTS/../src/common"
    mkdir -p "$WORK/cdformats"
    python3 "$TESTS/make_cd_formats.py" "$WORK/cdformats"
    # Built twice: reading through the VFS's file mappings, and with plain reads.
    for mmap in -DHAVE_MMAP -UHAVE_MMAP; do
      "$CC" -O1 -g ${FRONTEND_CFLAGS:-} $mmap -D__LIBRETRO__ -I"$lrc/include" "$TESTS/harness/cd_formats.c" \
        "$common/cd_image.c" "$common/cd_image_chd.c" "$common/cd_image_ecm.c" "$common/cd_image_pbp.c" "$common/cd_image_ppf.c" \
        "$common/iso_reader.c" "$common/libcrypt.c" "$common/log.c" "$lrc/streams/file_stream.c" "$lrc/vfs/vfs_implementation.c" \
        "$lrc/formats/data_transfer.c" "$lrc/encodings/encoding_deflate.c" "$lrc/encodings/encoding_crc32.c" \
        "$lrc/formats/chd/rchd.c" "$lrc/encodings/encoding_huffman.c" "$lrc/encodings/encoding_rzstd.c" \
        "$lrc/encodings/encoding_xxh64.c" "$lrc/formats/7z/r7z_lzma.c" "$lrc/formats/flac/rflac.c" \
        "$lrc/encodings/encoding_utf.c" "$lrc/features/features_cpu.c" "$lrc/file/file_path.c" \
        "$lrc/file/file_path_io.c" "$lrc/memmap/memmap.c" "$lrc/compat/compat_strl.c" "$lrc/compat/fopen_utf8.c" \
        "$lrc/string/stdstring.c" "$lrc/string/rstrtod.c" "$lrc/time/rtime.c" -o "$WORK/cd_formats"
      if ! timeout "$TIMEOUT" "$WORK/cd_formats" "$WORK/cdformats" > "$WORK/run.log" 2>&1 ||
        grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "cdformats: failed ($mmap)"
        exit 1
      fi
      cat "$WORK/run.log"
    done
    ;;

  gamesettings)
    lrc="$TESTS/../dep/libretro-common"
    src="$TESTS/../src"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$src" -I"$lrc/include" "$TESTS/harness/game_settings.c" \
      "$src/core/settings.c" "$src/libretro/libretro_game_settings.c" "$src/common/log.c" \
      "$lrc/compat/compat_strl.c" -o "$WORK/game_settings"
    timeout "$TIMEOUT" "$WORK/game_settings"
    ;;

  clock)
    build_rom timer_irq
    for percent in 10 50 75 100 150 1000; do
      if ! TIMEOUT=60 FE_OVERCLOCK=$percent RAMDUMP=0:1 run_rom timer_irq 1 0 60 ||
        grep -q "^00000000 00000000" "$WORK/run.log"; then
        echo "clock: at $percent% the CPU stopped"
        exit 1
      fi
    done
    echo "clock: passed"
    ;;

  gamecode)
    build_rom gpu_polyline
    while IFS='|' read -r license cnf want; do
      python3 "$TESTS/make_iso.py" "$WORK" iso "$license" "$cnf"
      if ! FE_GAME=1 run_rom gpu_polyline 1 0 3 "$WORK/iso.cue" ||
        ! grep -qxF "game: 'iso' $want" "$WORK/run.log"; then
        grep "^game:" "$WORK/run.log" || true
        echo "gamecode: '$cnf' ($license): expected $want"
        exit 1
      fi
    done << 'EOF'
U|BOOT = cdrom:\\TEST_123.45;1\r\nTCB = 4\r\n|'TEST-12345' NTSC
E|BOOT=cdrom:TEST_123.45;1|'TEST-12345' PAL
J|boot\t=\tcdrom:\\DIR\\TEST_123.45|'TEST-12345' NTSC
-|TCB = 4\nEVENT = 10\nBOOT = cdrom:\\SLES_999.99;1|'SLES-99999' PAL
-|BOOT = cdrom:\\sces_999.99;1\nBOOT = cdrom:\\SLUS_111.11;1|'SCES-99999' PAL
-|BOOT = cdrom:\\SLESX_999.99;1|'SLESX-99999' NTSC
-| = 4\nBOOT = cdrom:\\SLES_999.99;1\n|'SLES-99999' PAL
-|BOOT = cdrom:\\DIR\\;1|'HASH-F0C4F9BE7888FC38' NTSC
E||'HASH-F0C4F9BE7888FC38' PAL
U|-|'HASH-F0C4F9BE7888FC38' NTSC
EOF
    # This one is protected by its sub-channel: it only runs without one if the player says so.
    python3 "$TESTS/make_iso.py" "$WORK" iso E 'BOOT = cdrom:\\SLES_012.26;1'
    if run_rom gpu_polyline 1 0 3 "$WORK/iso.cue" > /dev/null || ! grep -q "^load failed" "$WORK/run.log" ||
      grep -qE "runtime error|Sanitizer" "$WORK/run.log"; then
      cat "$WORK/run.log"
      echo "gamecode: a disc without its SBI file was expected not to load"
      exit 1
    fi
    if ! FE_OPTIONS="CDROM_AllowBootingWithoutSBIFile=true" run_rom gpu_polyline 1 0 3 "$WORK/iso.cue"; then
      echo "gamecode: a disc without its SBI file did not load when told to"
      exit 1
    fi
    echo "gamecode: passed"
    ;;

  runahead)
    build_rom pad_poll
    for cpu in Recompiler Interpreter; do
      if ! FE_CPU=$cpu FE_PADS=1 FE_INPUT=3 FE_INPUT_VARY=1 FE_RESET=20 RAMDUMP=0:1 \
        FE_OPTIONS="Main_RunaheadFrameCount=2" run_rom pad_poll 1 0 200; then
        echo "runahead: failed"
        exit 1
      fi
      polls=$(sed -n "s/^00000000 //p" "$WORK/run.log")
      if [ $((0x$polls)) -eq 0 ] || [ $((0x$polls)) -gt ${RUNAHEAD_POLLS:-100} ]; then
        echo "runahead: $polls polls since the reset"
        exit 1
      fi
    done
    echo "runahead: passed"
    ;;

  display)
    build_rom display_range
    export FE_PICTURE=1 FE_OPTIONS="Display_CropMode=None"
    own=
    for t in true false; do
      if ! FE_GPUTHREAD=$t RAMDUMP=0:1 run_rom display_range 1 0 160 ||
        ! grep -q "^00000000 00c0ffee" "$WORK/run.log"; then
        echo "display: the core's own buffer failed"
        exit 1
      fi
      own=$(grep "^picture:" "$WORK/run.log")
      if ! FE_FRAMEBUFFER=1 FE_GPUTHREAD=$t run_rom display_range 1 0 160; then
        echo "display: the frontend's framebuffer failed"
        exit 1
      fi
      if [ "$own" != "$(grep "^picture:" "$WORK/run.log")" ]; then
        echo "display: own buffer: $own"
        echo "display: frontend's: $(grep "^picture:" "$WORK/run.log")"
        exit 1
      fi
    done
    echo "display: $own"
    ;;

  fields)
    run_golden field_lines 280 137 19
    FE_OPTIONS="GPU_DisableInterlacing=false" run_golden field_skip 150 137 6
    ;;

  display24)
    build_rom display_24bit
    export FE_PICTURE=1
    for mode in 0 1 2 3 4; do
      # Only what is shown at the end: how long it takes to draw depends on nothing here.
      if ! FE_PICTURE_LAST=1 RAMDUMP=0:1 run_rom display_24bit 1 "$mode" 60 ||
        ! grep -q "^00000000 00c0ffee" "$WORK/run.log"; then
        echo "display24: place $mode failed"
        exit 1
      fi
      picture=$(grep "^picture:" "$WORK/run.log")
      [ "$mode" = 0 ] && want=$picture
      if [ "$picture" != "$want" ]; then
        echo "display24: place 0: $want"
        echo "display24: place $mode: $picture"
        exit 1
      fi
    done
    echo "display24: $want"
    ;;

  vramwrite)
    build_rom vram_write
    for t in true false; do
      if ! FE_GPUTHREAD=$t RAMDUMP=0:3 run_rom vram_write 1 0 60 ||
        ! grep -q "^00000000 00c0ffee" "$WORK/run.log" || ! grep -q "^00000004 00000000" "$WORK/run.log"; then
        grep "^0000000" "$WORK/run.log" || true
        echo "vramwrite: failed"
        exit 1
      fi
    done
    echo "vramwrite: passed"
    ;;

  image)
    lrc="$TESTS/../dep/libretro-common"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -DHAVE_RPNG -DHAVE_RJPEG -DHAVE_RBMP -DHAVE_RTGA -I"$lrc/include" \
      "$TESTS/harness/image.c" "$lrc/formats/image_texture.c" "$lrc/formats/image_transfer.c" \
      "$lrc/formats/png/rpng.c" "$lrc/formats/png/rpng_apng.c" "$lrc/formats/jpeg/rjpeg.c" \
      "$lrc/formats/tga/rtga.c" "$lrc/formats/bmp/rbmp.c" "$lrc/formats/image/image_cms.c" \
      "$lrc/formats/data_transfer.c" "$lrc/streams/trans_stream.c" "$lrc/streams/trans_stream_deflate.c" \
      "$lrc/streams/trans_stream_pipe.c" "$lrc/encodings/encoding_deflate.c" "$lrc/encodings/encoding_crc32.c" \
      "$lrc/encodings/encoding_xxh64.c" "$lrc/features/features_cpu.c" "$lrc/memmap/memmap.c" \
      "$lrc/time/rtime.c" -o "$WORK/image" -lm
    if ! timeout "$TIMEOUT" "$WORK/image" > "$WORK/run.log" 2>&1 ||
      grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
      cat "$WORK/run.log"
      echo "image: failed"
      exit 1
    fi
    cat "$WORK/run.log"
    ;;

  vulkan)
    build_rom gpu_polyline
    python3 "$TESTS/make_disc.py" "$WORK"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$TESTS/../dep/libretro-common/include" -I"$TESTS/../dep/vulkan-headers/include" \
      "$TESTS/harness/vk_negotiate.c" -o "$WORK/vk_negotiate" -ldl
    # Each frontend: RetroArch's (negotiation v2: the device must be made through
    # its wrapper), and one that predates v2.
    for offer in 2 1; do
      dir="$WORK/bios-vk"
      rm -rf "$dir"
      mkdir -p "$dir"
      python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_polyline.rom" "$dir/bios.bin" 1 0
      expect=0
      [ "$offer" -ge 2 ] && expect=1
      if ! VKN_OFFER=$offer VKN_EXPECT_WRAPPER=$expect VKN_DIR="$dir" timeout "$TIMEOUT" "$WORK/vk_negotiate" "$CORE" "$WORK/disc.cue" \
        swanstation_GPU_Renderer=Vulkan swanstation_CPU_ExecutionMode="$FE_CPU" \
        swanstation_CPU_FastmemMode="$FE_FASTMEM" > "$WORK/run.log" 2>&1; then
        cat "$WORK/run.log"
        echo "vulkan: negotiation v$offer failed"
        exit 1
      fi
      cat "$WORK/run.log"
    done
    build_rom gpu_display
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -DGLR_WITH_VULKAN -I"$TESTS/../dep/libretro-common/include" \
      -I"$TESTS/../dep/vulkan-headers/include" "$TESTS/harness/gl_run.c" -o "$WORK/gl_run" -ldl -lEGL
    run_hardware Vulkan vulkan

    # Devices that lack something: what they do instead comes to the same picture.
    dir="$WORK/bios-gl"
    python3 "$TESTS/guest/mkrom.py" "$WORK/gpu_display.rom" "$dir/bios.bin" 1 0
    want=
    for lack in GLR_LACK=nothing GLR_NO_TBO=1 GLR_NO_DUAL=1 GLR_MEMORY=20 GLR_NO_VIEWS=1; do
      scale=2
      [ "$lack" = GLR_MEMORY=20 ] && scale=4
      if ! env $lack GLR_PICTURE=1 GLR_API=vulkan GLR_DIR="$dir" timeout "$TIMEOUT" "$WORK/gl_run" "$CORE" \
        "$WORK/disc.cue" 60 swanstation_GPU_Renderer=Vulkan swanstation_GPU_ResolutionScale=$scale \
        swanstation_CPU_ExecutionMode="$FE_CPU" swanstation_CPU_FastmemMode="$FE_FASTMEM" \
        > "$WORK/run.log" 2>&1; then
        cat "$WORK/run.log"
        echo "vulkan: $lack failed"
        exit 1
      fi
      picture=$(grep "^picture:" "$WORK/run.log")
      [ -z "$want" ] && want=$picture
      case $lack in
        # The memory is enough for 3x only, and the last one is the software renderer, so only the size is theirs.
        GLR_MEMORY=20 | GLR_NO_VIEWS=1) ;;
        *)
          if [ "$picture" != "$want" ]; then
            echo "vulkan: $lack: $picture, not $want"
            exit 1
          fi
          ;;
      esac
    done
    ;;

  d3d)
    [ -f "${1:-}" ] || { echo "usage: run_tests.sh core.so d3d core.dll"; exit 2; }
    build_rom gpu_display
    python3 "$TESTS/make_disc.py" "$WORK"
    x86_64-w64-mingw32-gcc -O1 -I"$TESTS/../dep/libretro-common/include" "$TESTS/harness/gl_run.c" \
      -o "$WORK/d3d_run.exe" -ld3d11 -ld3d12
    # In place of gl_run, with the library for Windows in place of the core. Wine gets no more of the environment
    # than it needs: with a large one it can fail to start.
    cat > "$WORK/gl_run" << EOF
#!/bin/sh
shift
exec env -i PATH="\$PATH" HOME="\$HOME" DISPLAY="\$DISPLAY" WINEPREFIX="$WORK/wine" WINEDEBUG=-all \\
  WINEDLLOVERRIDES="mscoree,mshtml=" \$(env | grep "^GLR_") wine "$WORK/d3d_run.exe" "Z:$(realpath "$1")" "\$@"
EOF
    chmod +x "$WORK/gl_run"
    run_hardware D3D11 d3d11
    run_hardware D3D12 d3d12
    ;;

  deko3d)
    "$CC" -O1 -g -Wall ${FRONTEND_CFLAGS:-} -isystem "$DEKO3D_INCLUDE" -I"$TESTS/../src" -I"$TESTS/../src/core" \
      -I"$TESTS/../dep/libretro-common/include" "$TESTS/harness/deko3d_calls.c" "$TESTS/../src/core/gpu_deko3d.c" \
      "$TESTS/../src/common/deko3d/embedded_shaders.c" -Wl,--wrap=memalign,--wrap=free -o "$WORK/deko3d_calls"
    "$WORK/deko3d_calls"
    ;;

  opengl)
    build_rom gpu_display
    python3 "$TESTS/make_disc.py" "$WORK"
    "$CC" -O1 -g ${FRONTEND_CFLAGS:-} -I"$TESTS/../dep/libretro-common/include" \
      "$TESTS/harness/gl_run.c" -o "$WORK/gl_run" -ldl -lEGL
    run_hardware OpenGL gl
    GLR_DESTROY_LAST=1
    export GLR_DESTROY_LAST
    run_hardware OpenGL gles
    ;;

  metal)
    python3 "$TESTS/../tools/regen_metal_air.py" --check
    HW_RUN=${HW_RUN:-$(dirname "$CORE")/hw_run}
    # hw api name frames [key=value ...]: one run, its picture in $WORK/name-api-frame.ppm
    hw()
    {
      api=$1
      run=$2
      frames=$3
      shift 3
      rc=0
      HWR_API=$api HWR_DIR="$WORK/bios-hw" HWR_OUT="$WORK/$run-$api" timeout "$TIMEOUT" "$HW_RUN" "$CORE" - \
        "$frames" swanstation_CPU_ExecutionMode=Interpreter "$@" > "$WORK/run.log" 2>&1 || rc=$?
      if [ $rc -ne 0 ] && [ $rc -ne 77 ] || grep -qE "runtime error|ERROR: (Address|Leak)Sanitizer" "$WORK/run.log"; then
        cat "$WORK/run.log"
        echo "metal: $run on $api failed"
        exit 1
      fi
      return $rc
    }
    bios()
    {
      [ "$WORK/$1.rom" -nt "$TESTS/guest/$1.c" ] || build_rom "$1"
      mkdir -p "$WORK/bios-hw"
      python3 "$TESTS/guest/mkrom.py" "$WORK/$1.rom" "$WORK/bios-hw/bios.bin" 1 "$2"
    }
    # with "NAME=value ..." command...: with these in its environment
    with()
    {
      environment=$1
      shift
      (
        export $environment
        "$@"
      )
    }
    vulkan=1
    failed=0
    while IFS='|' read -r shot guest mode frames far_vulkan far_software options; do
      case "$shot" in \#* | "") continue ;; esac
      shot=$(echo $shot) guest=$(echo $guest) mode=$(echo $mode) frames=$(echo $frames)
      far_vulkan=$(echo $far_vulkan) far_software=$(echo $far_software)
      [ -n "${METAL_ONLY:-}" ] && case " $METAL_ONLY " in *" $shot "*) ;; *) continue ;; esac
      set --
      for option in $(echo "$options" | tr ';' ' '); do
        set -- "$@" "swanstation_$option"
      done
      bios "$guest" "$mode"
      with HWR_HOLD=1 hw metal "$shot" "$frames" swanstation_GPU_Renderer=Auto "$@"
      grep -qE ": [1-9][0-9]* hardware frames, 0 software frames" "$WORK/run.log" && ! grep -qE "falling back|Metal refused" "$WORK/run.log" || {
        cat "$WORK/run.log"
        echo "metal: $shot did not run on it"
        exit 1
      }
      drawn="$WORK/$shot-metal-$((frames - 1)).ppm"
      if [ -n "${METAL_KEEP:-}" ]; then
        mkdir -p "$METAL_KEEP"
        cp "$drawn" "$METAL_KEEP/$shot.ppm"
        cp "$WORK/bios-hw/bios.bin" "$METAL_KEEP/$guest-$mode.bin"
      fi
      said=
      if [ "$far_software" != - ]; then
        hw software "$shot" "$frames" swanstation_GPU_Renderer=Software "$@"
        near=$(python3 "$TESTS/compare_pictures.py" "$WORK/$shot-software-$((frames - 1)).ppm" "$drawn" \
          "$far_software" 2>&1) || failed=1
        said="software: $near; "
      fi
      if [ $vulkan = 1 ] && [ "$far_vulkan" != - ]; then
        if hw vulkan "$shot" "$frames" swanstation_GPU_Renderer=Auto "$@"; then
          near=$(python3 "$TESTS/compare_pictures.py" "$WORK/$shot-vulkan-$((frames - 1)).ppm" "$drawn" \
            "$far_vulkan" 2>&1) || failed=1
          said="${said}Vulkan: $near"
        else
          vulkan=0
          echo "metal: no Vulkan device to compare with"
        fi
      fi
      echo "metal: $shot: ${said:-drawn}"
    done < "$TESTS/metal/pictures.txt"
    [ $failed = 0 ] || exit 1

    # What is in VRAM after fills, copies and writes is what the software renderer has there.
    for case in "1 0 1" "2 0 2" "3 0 3" "1 1 1" "3 3 1" "1 4 1" "2 4 2" "1 5 1" "2 5 1" "1 6 1" "2 6 1" "1 7 1" "2 7 1" "3 7 1" "1 8 1" "2 8 1" "1 9 1" "2 9 1" "1 10 2" "2 10 3" "3 10 4" "1 11 1" "2 11 1" "1 14 1" "2 14 2"; do
      set -- $case
      [ "$WORK/vram_ops.rom" -nt "$TESTS/guest/vram_ops.c" ] || build_rom vram_ops
      mkdir -p "$WORK/bios-hw"
      python3 "$TESTS/guest/mkrom.py" "$WORK/vram_ops.rom" "$WORK/bios-hw/bios.bin" "$1" "$2"
      want=
      for renderer in Software Metal; do
        api=$(echo $renderer | tr SM sm)
        with HWR_RAMDUMP=26 hw $api ops 9000 swanstation_GPU_Renderer=$renderer swanstation_GPU_TrueColor=false \
          swanstation_GPU_ResolutionScale="$3"
        have=$(grep "^0000" "$WORK/run.log")
        [ $renderer = Software ] && want=$have
      done
      if ! echo "$want" | grep -q "^00000000 00c0ffee" || [ "$have" != "$want" ]; then
        echo "metal: seed $1, mode $2, scale $3: VRAM is not what the software renderer has"
        exit 1
      fi
    done

    # What must not change the picture, with every rule held to along the way.
    # (It is drawn once, and is there from frame 4 on: what is drawn at another
    # scale or with another filter is another picture.)
    bios gpu_scene 0
    hw metal still 12 swanstation_GPU_Renderer=Metal
    still="$WORK/still-metal-11.ppm"
    for case in "HWR_REMAKE=6" "HWR_REMAKE=6 HWR_UNLOAD_FIRST=1" "HWR_STATE=6" "HWR_LAG=9" "HWR_LAG=0" \
      "HWR_OPTIONS=5:swanstation_GPU_ResolutionScale=2;8:swanstation_GPU_ResolutionScale=1" \
      "HWR_OPTIONS=5:swanstation_GPU_MSAA=4-ssaa;6:swanstation_GPU_TextureFilter=xBR;8:swanstation_GPU_MSAA=1;9:swanstation_GPU_TextureFilter=Nearest" \
      "HWR_OPTIONS=5:swanstation_GPU_PGXPEnable=true;6:swanstation_GPU_PGXPDepthBuffer=true;8:swanstation_GPU_PGXPEnable=false"; do
      with "$case HWR_HOLD=1" hw metal case 12 swanstation_GPU_Renderer=Metal
      if ! near=$(python3 "$TESTS/compare_pictures.py" "$still" "$WORK/case-metal-11.ppm" 0.02); then
        echo "metal: with $case the picture is another: $near"
        exit 1
      fi
    done
    bios gpu_display 0
    hw metal busy 40 swanstation_GPU_Renderer=Metal
    hw metal busy 40 swanstation_GPU_Renderer=Metal swanstation_Main_RunaheadFrameCount=2
    hw metal busy 40 swanstation_GPU_Renderer=Metal swanstation_GPU_UseSoftwareRendererForReadbacks=true
    if grep -q " 0 waits by the core;" "$WORK/run.log"; then :; else
      cat "$WORK/run.log"
      echo "metal: with software readbacks something waited for the GPU"
      exit 1
    fi
    with HWR_GUN=1 hw metal busy 40 swanstation_GPU_Renderer=Metal

    # Metal refuses to blend by a second colour, or is one that has no AIR 2.0, which the shaders with two are: Metal
    # draws all the same, in more passes, and at one sample a pixel what it draws is what it drew
    for case in "ONE_COLOUR 0 Nearest" "OLD 0 Nearest" "OLD 1 Nearest" "OLD 3 Nearest" "OLD 0 BilinearBinAlpha" \
      "OLD 0 JINC2BinAlpha" "OLD 0 xBRBinAlpha"; do
      set -- $case
      bios gpu_scene "$2"
      with HWR_HOLD=1 hw metal two 16 swanstation_GPU_Renderer=Metal swanstation_GPU_TextureFilter="$3"
      with "HWR_HOLD=1 HWR_$1=1" hw metal one 16 swanstation_GPU_Renderer=Metal swanstation_GPU_TextureFilter="$3"
      grep -q "second colour, trying without" "$WORK/run.log" && ! grep -q "falling back" "$WORK/run.log" || {
        cat "$WORK/run.log"
        echo "metal: without a second colour it did not run on Metal"
        exit 1
      }
      if ! near=$(python3 "$TESTS/compare_pictures.py" "$WORK/two-metal-15.ppm" "$WORK/one-metal-15.ppm" 0.05 2>&1); then
        echo "metal: $case: without a second colour the picture is another: $near"
        exit 1
      fi
      echo "metal: $case, without a second colour: $near"
    done
    # (a filter that needs it, and the interpolations of several samples)
    for samples in 4 4-ssaa; do
      with "HWR_HOLD=1 HWR_OLD=1" hw metal one 12 swanstation_GPU_Renderer=Metal \
        swanstation_GPU_TextureFilter=xBR swanstation_GPU_MSAA=$samples swanstation_GPU_ResolutionScale=2
      ! grep -q "falling back" "$WORK/run.log" || { cat "$WORK/run.log"; exit 1; }
    done

    # Metal refuses the n-th thing it is asked for: the software renderer goes on, or Metal when asked again.
    bios gpu_scene 0
    hw software still 12 swanstation_GPU_Renderer=Software
    n=1
    while with HWR_REFUSE=$n hw metal refused 12 swanstation_GPU_Renderer=Metal &&
      grep -qE "falling back to software renderer|second colour, trying without" "$WORK/run.log"; do
      if grep -q "falling back" "$WORK/run.log"; then want=$WORK/still-software-11.ppm; far=0; else want=$still; far=0.05; fi
      python3 "$TESTS/compare_pictures.py" "$want" "$WORK/refused-metal-11.ppm" $far > /dev/null || {
        echo "metal: with request $n refused the picture is another"
        exit 1
      }
      n=$((n + ${METAL_REFUSE_STEP:-1}))
    done
    [ $n -gt 40 ] || {
      cat "$WORK/run.log"
      echo "metal: only $((n - 1)) requests were refused"
      exit 1
    }
    # No memory for the n-th buffer or texture: a smaller scale, the software
    # renderer or a frame less, but nothing broken
    m=1
    while [ $m -le 24 ]; do
      with HWR_NO_MEMORY=$m hw metal memory 12 swanstation_GPU_Renderer=Metal swanstation_GPU_ResolutionScale=2 \
        swanstation_GPU_DownsampleMode=Adaptive
      m=$((m + ${METAL_REFUSE_STEP:-1}))
    done
    echo "metal: passed ($((n - 1)) requests refused)"
    ;;

  *)
    echo "unknown suite $SUITE"
    exit 1
    ;;
esac
