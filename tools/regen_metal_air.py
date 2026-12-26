#!/usr/bin/env python3
"""Regenerate the Metal renderer's shaders, src/common/metal/embedded_air.inc,
from the GLSL sources in data/shaders/deko3d/ and data/shaders/metal/.

    OPT=<opt of LLVM 3.5> python3 tools/regen_metal_air.py [--keep DIR]
    python3 tools/regen_metal_air.py --check
    python3 tools/regen_metal_air.py --unpack DIR

The core build never runs a shader compiler: it only sees the file this script
writes. Run it after editing a source, and commit the sources and the file
together. Needs glslangValidator, spirv-opt and the opt metal_air.py asks for.

--check compares the sources with those the file was made of, and needs none
of them. --unpack writes the libraries that are in the file to DIR, as the core
unpacks them (tests/metal/air_native.py). --keep writes the LLVM IR of each
shader and its libraries to DIR, to read.

The order of the shaders here is the order of the ids in
src/common/metal/embedded_shaders.h; change both together.
"""

import argparse
import hashlib
import lzma
import os
import re
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import metal_air

REPO_ROOT = Path(__file__).resolve().parent.parent
SHADERS   = REPO_ROOT / "data" / "shaders"
OUT       = REPO_ROOT / "src" / "common" / "metal" / "embedded_air.inc"
TARGETS   = ("ios", "macos")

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

RAW    = [("mod", []), ("raw", ["TEXMODE_RAW"])]
PERSP  = [("persp", []), ("noperp", ["NOPERSP"])]
# Where in a pixel a varying is taken: its middle, for one sample a pixel;
# inside the triangle, for several; at each sample, with a run for each.
INTERP = [("center", []), ("centroid", ["INTERP_CENTROID"]), ("sample", ["INTERP_SAMPLE"])]

# The texels of the VRAM a batch reads are asked for by their corner, where a
# division that is not exact ends up in the one before. The middle of the
# texel is the same one whatever the resolution scale.
TEXEL_CENTRE = [
    "#define texture(samp, coords) textureLod(samp, (coords) + "
    "vec2(0.5, 0.5) / vec2(uvec2(1024u, 512u) * u_resolution_scale), 0.0)"]


def groups():
    """[(group, [(name, stage, source, defines, lines)])], in id order. A
    group is unpacked at once: what a session uses is in two of them, and the
    shaders in one differ by little."""
    deko, metal = "deko3d/", "metal/"
    common = []
    # How a varying is interpolated is the fragment function's to say.
    for tex_name, tex_defs in (("untextured", []), ("textured", ["TEXTURED"])):
        common.append(("batch_vs_" + tex_name, "vert", deko + "batch.vert.glsl", tex_defs, []))
    for interp_name, interp in INTERP:
        for persp_name, persp in PERSP:
            common.append(("batch_fs_untextured_%s_%s" % (interp_name, persp_name), "frag",
                           deko + "batch_untextured.frag.glsl", ["DUAL_SOURCE"] + interp + persp, []))
    common.append(("screen_quad_vs", "vert", deko + "screen_quad.vert.glsl", [], []))
    for name in ("vram_fill", "vram_copy", "vram_write", "vram_readback",
                 "vram_update_depth", "box_downsample", "cursor"):
        common.append((name + "_fs", "frag", deko + name + ".frag.glsl", [], []))
    common.append(("display_16_fs", "frag", deko + "display.frag.glsl", [], []))
    common.append(("display_24_fs", "frag", deko + "display.frag.glsl", ["DEPTH_24BIT"], []))
    common.append(("display_24_smooth_fs", "frag", deko + "display.frag.glsl",
                   ["DEPTH_24BIT", "SMOOTH_CHROMA"], []))
    common.append(("vram_resolve_fs", "frag", metal + "vram_resolve.frag.glsl", [], []))
    common.append(("vram_update_depth_msaa_fs", "frag", metal + "vram_update_depth_msaa.frag.glsl", [], []))
    common.append(("adaptive_mip_first_fs", "frag", metal + "adaptive_mip.frag.glsl", ["FIRST_PASS"], []))
    common.append(("adaptive_mip_fs", "frag", metal + "adaptive_mip.frag.glsl", [], []))
    common.append(("adaptive_blur_fs", "frag", metal + "adaptive_blur.frag.glsl", [], []))
    common.append(("adaptive_composite_fs", "frag", metal + "adaptive_composite.frag.glsl", [], []))
    out = [("common", common)]

    def textured(prefix, dual, filter_name, source, filter_defs):
        group = []
        for interp_name, interp in INTERP:
            for persp_name, persp in PERSP:
                for pal_name, pal in PALETTES:
                    for raw_name, raw in RAW:
                        group.append((
                            "%s_%s_%s_%s_%s_%s" % (prefix, filter_name, interp_name, persp_name, pal_name, raw_name),
                            "frag", deko + source,
                            dual + interp + filter_defs + persp + pal + raw, TEXEL_CENTRE))
        return group

    for of in FILTERS:
        out.append(("batch_" + of[0], textured("batch_fs", ["DUAL_SOURCE"], *of)))

    # The same with the first colour alone, for a system that has no AIR 2.0
    # or a GPU that does not blend by a second colour: but for the filters
    # with edges to blend, which need that one.
    out.append(("one_colour", [
        ("batch_one_colour_fs_untextured_%s_%s" % (interp_name, persp_name), "frag",
         deko + "batch_untextured.frag.glsl", interp + persp, [])
        for interp_name, interp in INTERP for persp_name, persp in PERSP]))
    for of in FILTERS[::2]:
        out.append(("one_colour_" + of[0], textured("batch_one_colour_fs", [], *of)))
    return out


def sources_digest():
    """Of the sources and of what makes the file of them"""
    names  = sorted({shader[2] for _, group in groups() for shader in group})
    digest = hashlib.sha256()
    for path in [SHADERS / n for n in names] + [Path(metal_air.__file__), Path(__file__)]:
        digest.update(path.read_bytes().replace(b"\r\n", b"\n"))
    return digest.hexdigest()


def compile_shader(work, shader):
    name, stage, source, defines, extra = shader
    lines = (SHADERS / source).read_text().split("\n")
    if not lines[0].startswith("#version"):
        sys.exit("%s: the first line has to be #version" % source)
    glsl = Path(work) / (name + ".glsl")
    spv  = Path(work) / (name + ".spv")
    glsl.write_text("\n".join([lines[0]] + ["#define %s" % d for d in defines] + extra + lines[1:]))
    for command in (
            ["glslangValidator", "-G", "-S", stage, "-o", str(spv), str(glsl)],
            ["spirv-opt", "--merge-return", "--inline-entry-points-exhaustive",
             "--eliminate-dead-functions", str(spv), "-o", str(spv)]):
        done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if done.returncode:
            sys.exit("%s failed on %s:\n%s" % (command[0], name, done.stdout))
    return metal_air.libraries(name, spv.read_bytes())


def pack(data):
    """An LZMA stream as rlzma_dec_decode() takes it, after its properties"""
    raw = lzma.compress(data, format=lzma.FORMAT_ALONE, filters=[{
        "id": lzma.FILTER_LZMA1, "preset": 9 | lzma.PRESET_EXTREME,
        "dict_size": 1 << 22, "lc": 3, "lp": 0, "pb": 2}])
    return raw[:5], raw[13:]


def generate(keep):
    metal_air.check_opt()
    everything = groups()
    with tempfile.TemporaryDirectory() as work, ThreadPoolExecutor(os.cpu_count()) as pool:
        made = [list(pool.map(lambda s: compile_shader(work, s), group)) for _, group in everything]

    # A group has the libraries of iOS (and tvOS) and then those of macOS,
    # which are nearly the same: together they take little more than either.
    sizes, blocks, stream = {t: [] for t in TARGETS}, [], b""
    props = None
    for (group_name, group), libs in zip(everything, made):
        data  = [b"".join(lib[target][0] for lib in libs) for target in TARGETS]
        these, packed = pack(b"".join(data))
        if props not in (None, these):
            sys.exit("streams of other properties")
        props = these
        blocks.append((len(stream), len(packed), len(data[0]), len(data[1]), len(sizes["ios"])))
        for target in TARGETS:
            sizes[target] += [len(lib[target][0]) for lib in libs]
        stream += packed
        print("%-26s %3d shaders, %8d bytes, packed %7d" % (group_name, len(group), len(data[1]), len(packed)))
    print("%d shaders, %d bytes for iOS and tvOS, %d for macOS, packed %d for all of them" % (
        len(sizes["ios"]), sum(sizes["ios"]), sum(sizes["macos"]), len(stream)))
    stream += bytes(-len(stream) % 4)
    words = struct.unpack("<%dI" % (len(stream) // 4), stream)
    out = ["/* Generated by tools/regen_metal_air.py. Do not edit; change the GLSL in",
           " * data/shaders/deko3d/ or data/shaders/metal/ and run the script again.",
           " * sources-sha256: %s */" % sources_digest(),
           "static const uint8_t mtl_air_props[5] = {%s};" % ", ".join(map(str, props)),
           "static const uint32_t mtl_air_stream[%d] = {" % len(words)]
    for i in range(0, len(words), 10):
        out.append(" " + "".join(" 0x%08x," % w for w in words[i:i + 10]))
    out[-1] = out[-1].rstrip(",")
    out += ["};",
            "/* Where in the stream, how long there, how long the libraries of iOS and",
            " * those of macOS after them are, and the first shader. */",
            "static const struct mtl_air_group mtl_air_groups[%d] = {" % len(blocks),
            ",\n".join("  {%d, %d, {%d, %d}, %d}" % b for b in blocks),
            "};"]
    # TARGET_OS_IPHONE is tvOS as well
    for target, condition in (("ios", "#if TARGET_OS_IPHONE"), ("macos", "#else")):
        out += [condition, "static const uint32_t mtl_air_sizes[%d] = {" % len(sizes[target])]
        for i in range(0, len(sizes[target]), 16):
            out.append("  " + ", ".join(map(str, sizes[target][i:i + 16])) + ",")
        out[-1] = out[-1].rstrip(",")
        out.append("};")
    out += ["#endif",
            "static const char *const mtl_air_names[] = {",
            ",\n".join('  "%s"' % s[0] for _, group in everything for s in group),
            "};"]
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text("\n".join(out) + "\n")

    if keep:
        Path(keep).mkdir(parents=True, exist_ok=True)
        for (_, group), libs in zip(everything, made):
            for shader, lib in zip(group, libs):
                for target in TARGETS:
                    (Path(keep) / ("%s.%s.metallib" % (shader[0], target))).write_bytes(lib[target][0])
                    (Path(keep) / ("%s.%s.ll" % (shader[0], target))).write_text(lib[target][1])


def unpack(directory):
    """The macOS libraries, as the core has them"""
    text = OUT.read_text()
    text = text[:text.index("#if TARGET_OS_IPHONE")] + text[text.index("#else"):]
    def table(name):
        body = re.search(name + r"\[\d*\] = \{(.*?)\n?\};", text, re.S).group(1)
        return [int(v, 0) for v in re.findall(r"0x[0-9a-f]+|\d+", body)]
    props  = bytes(table("mtl_air_props"))
    words  = table("mtl_air_stream")
    stream = struct.pack("<%dI" % len(words), *words)
    sizes  = table("mtl_air_sizes")
    names  = re.findall(r'^  "(\w+)"', text[text.index("mtl_air_names"):], re.M)
    flat   = table("mtl_air_groups")
    rows   = [flat[i:i + 5] for i in range(0, len(flat), 5)]
    Path(directory).mkdir(parents=True, exist_ok=True)
    for i, (at, packed, ios, macos, first) in enumerate(rows):
        data = lzma.decompress(props + struct.pack("<Q", ios + macos) + stream[at:at + packed],
                               format=lzma.FORMAT_ALONE)[ios:]
        last = rows[i + 1][4] if i + 1 < len(rows) else len(sizes)
        for shader in range(first, last):
            (Path(directory) / (names[shader] + ".metallib")).write_bytes(data[:sizes[shader]])
            data = data[sizes[shader]:]
        if data:
            sys.exit("group %d is longer than its libraries" % i)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--keep", metavar="DIR")
    parser.add_argument("--unpack", metavar="DIR")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    if args.check:
        if "sources-sha256: " + sources_digest() not in OUT.read_text():
            sys.exit("%s was not made of the sources there are: run %s" % (
                OUT.relative_to(REPO_ROOT), "tools/regen_metal_air.py"))
        print("%s is up to date" % OUT.relative_to(REPO_ROOT))
    elif args.unpack:
        unpack(args.unpack)
    else:
        generate(args.keep)


if __name__ == "__main__":
    main()
