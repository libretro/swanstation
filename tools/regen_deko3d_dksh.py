#!/usr/bin/env python3
# Regenerate the embedded deko3d shader blobs (DKSH) from the GLSL sources
# in data/shaders/deko3d/.
#
# The core build never runs a shader compiler: it only sees the .inc files
# this script writes: src/common/deko3d/embedded_dksh/ for the Switch, and
# embedded_dksh2/ for the Switch 2, whose GPU runs other code. Run it after
# editing a source there and commit the sources and the .inc files together.
#
# Usage:
#     python3 tools/regen_deko3d_dksh.py [--uam PATH] [--uam2 PATH]
#
# uam is devkitPro's deko3d shader compiler (github.com/devkitPro/uam, or
# $DEVKITPRO/tools/bin/uam), and uam2 the Switch 2's
# (github.com/ouncebrew/uam2). They take no -D options, so each variant is
# compiled from a copy of its source with the variant's #defines placed
# after the #version line.
#
# The order of the shaders here is the order of the ids in
# src/common/deko3d/embedded_shaders.h; change both together.

import argparse
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
GLSL_DIR = REPO_ROOT / "data" / "shaders" / "deko3d"
INC_DIRS = [REPO_ROOT / "src" / "common" / "deko3d" / name for name in ("embedded_dksh", "embedded_dksh2")]

DKSH_MAGIC = 0x48534B44

# The texture filters, in GPUTextureFilter order: (name, source, defines).
FILTERS = [
    ("nearest", "batch_textured_nearest.frag.glsl", []),
    ("bilinear", "batch_textured_bilinear.frag.glsl", []),
    ("bilinear_binalpha", "batch_textured_bilinear.frag.glsl", ["FILTER_BINALPHA"]),
    ("jinc2", "batch_textured_jinc2.frag.glsl", []),
    ("jinc2_binalpha", "batch_textured_jinc2.frag.glsl", ["FILTER_BINALPHA"]),
    ("xbr", "batch_textured_xbr.frag.glsl", []),
    ("xbr_binalpha", "batch_textured_xbr.frag.glsl", ["FILTER_BINALPHA"]),
]

# How the texture page is read: (name, defines).
PALETTES = [
    ("pal4", ["TEXMODE_PALETTE4"]),
    ("pal8", ["TEXMODE_PALETTE8"]),
    ("direct", []),
]

RAW = [("mod", []), ("raw", ["TEXMODE_RAW"])]
PERSP = [("persp", []), ("noperp", ["NOPERSP"])]


def shader_list():
    """(name, stage, source, defines) for every shader, in id order."""
    out = []
    for tex_name, tex_defs in (("untextured", []), ("textured", ["TEXTURED"])):
        for persp_name, persp_defs in PERSP:
            out.append(("batch_vs_%s_%s" % (tex_name, persp_name), "vert",
                        "batch.vert.glsl", tex_defs + persp_defs))
    out.append(("screen_quad_vs", "vert", "screen_quad.vert.glsl", []))
    for name in ("vram_fill", "vram_copy", "vram_write", "vram_readback",
                 "vram_update_depth", "box_downsample", "cursor"):
        out.append((name + "_fs", "frag", name + ".frag.glsl", []))
    out.append(("display_16_fs", "frag", "display.frag.glsl", []))
    out.append(("display_24_fs", "frag", "display.frag.glsl", ["DEPTH_24BIT"]))
    out.append(("display_24_smooth_fs", "frag", "display.frag.glsl",
                ["DEPTH_24BIT", "SMOOTH_CHROMA"]))
    for persp_name, persp_defs in PERSP:
        out.append(("batch_fs_untextured_%s" % persp_name, "frag",
                    "batch_untextured.frag.glsl", ["DUAL_SOURCE"] + persp_defs))
    for filter_name, source, filter_defs in FILTERS:
        for pal_name, pal_defs in PALETTES:
            for raw_name, raw_defs in RAW:
                for persp_name, persp_defs in PERSP:
                    out.append((
                        "batch_fs_%s_%s_%s_%s" % (filter_name, pal_name, raw_name, persp_name),
                        "frag", source,
                        ["DUAL_SOURCE"] + filter_defs + pal_defs + raw_defs + persp_defs))
    return out


def compile_shader(uam, tmp_dir, name, stage, source, defines):
    lines = (GLSL_DIR / source).read_text().split("\n")
    if not lines[0].startswith("#version"):
        sys.exit("%s: the first line has to be #version" % source)
    text = "\n".join([lines[0]] + ["#define %s" % d for d in defines] + lines[1:])
    glsl_path = Path(tmp_dir) / (name + ".glsl")
    dksh_path = Path(tmp_dir) / (name + ".dksh")
    glsl_path.write_text(text)
    result = subprocess.run([uam, "-s", stage, "-o", str(dksh_path), str(glsl_path)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode != 0 or not dksh_path.exists():
        sys.exit("uam failed on %s (%s):\n%s" % (name, source, result.stdout))
    if result.stdout.strip():
        # Warnings matter here: uam reports integer divisions it turns
        # into floating point ones this way.
        sys.exit("uam warned on %s (%s):\n%s" % (name, source, result.stdout))
    blob = dksh_path.read_bytes()
    if len(blob) < 24 or len(blob) % 4:
        sys.exit("%s: not a DKSH file" % name)
    magic, _, control_sz, code_sz = struct.unpack_from("<4I", blob)
    if magic != DKSH_MAGIC or control_sz + code_sz != len(blob):
        sys.exit("%s: not a DKSH file" % name)
    return blob


def write_inc(inc_dir, name, source, defines, blob):
    words = struct.unpack("<%dI" % (len(blob) // 4), blob)
    out = []
    out.append("/* Generated by tools/regen_deko3d_dksh.py from")
    out.append(" * data/shaders/deko3d/%s%s." % (
        source, (" with " + " ".join(defines)) if defines else ""))
    out.append(" * Do not edit; change the GLSL and run the script again. */")
    out.append("static const uint32_t dksh_%s[%d] = {" % (name, len(words)))
    for i in range(0, len(words), 8):
        out.append("  " + ", ".join("0x%08xu" % w for w in words[i:i + 8]) + ",")
    out[-1] = out[-1].rstrip(",")
    out.append("};")
    (inc_dir / (name + ".inc")).write_text("\n".join(out) + "\n")


def write_table(inc_dir, shaders):
    out = []
    out.append("/* Generated by tools/regen_deko3d_dksh.py. Do not edit.")
    out.append(" * Every embedded shader, in the order of the ids in")
    out.append(" * embedded_shaders.h. */")
    for name, _, _, _ in shaders:
        out.append('#include "%s.inc"' % name)
    out.append("")
    out.append("const struct dk3d_dksh_blob dk3d_dksh_table[%d] = {" % len(shaders))
    for name, _, _, _ in shaders:
        out.append("  {dksh_%s, sizeof(dksh_%s)}," % (name, name))
    out[-1] = out[-1].rstrip(",")
    out.append("};")
    (inc_dir / "table.inc").write_text("\n".join(out) + "\n")


def generate(uam, inc_dir):
    shaders = shader_list()
    # Everything compiled before anything there is replaced.
    with tempfile.TemporaryDirectory() as tmp_dir:
        blobs = [compile_shader(uam, tmp_dir, *shader) for shader in shaders]
    inc_dir.mkdir(parents=True, exist_ok=True)
    for stale in inc_dir.glob("*.inc"):
        stale.unlink()
    for (name, stage, source, defines), blob in zip(shaders, blobs):
        write_inc(inc_dir, name, source, defines, blob)
    write_table(inc_dir, shaders)
    print("%s: %d shaders, %d bytes of DKSH" % (inc_dir.name, len(shaders), sum(map(len, blobs))))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    tools = os.path.join(os.environ.get("DEVKITPRO", "/opt/devkitpro"), "tools", "bin")
    parser.add_argument("--uam", default=os.path.join(tools, "uam"), help="path to the uam binary")
    parser.add_argument("--uam2", default=os.path.join(tools, "uam2"), help="path to the uam2 binary")
    args = parser.parse_args()
    # Both or neither: the two sets are always of the same sources.
    for uam in (args.uam, args.uam2):
        if not os.access(uam, os.X_OK):
            sys.exit("no compiler at %s (pass --uam and --uam2, or set DEVKITPRO)" % uam)
    for uam, inc_dir in zip((args.uam, args.uam2), INC_DIRS):
        generate(uam, inc_dir)


if __name__ == "__main__":
    main()
