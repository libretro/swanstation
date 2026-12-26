#!/usr/bin/env python3
"""air_native.py: the Metal renderer's shaders as this machine's code, for
mtlsim (mtlsim.h).

   air_native.py <out directory> <directory of .metallib files>

Reads the libraries as the core hands them to Metal (tools/regen_metal_air.py
--unpack), takes each apart as Metal would (the container, the hash of the
bitcode in it), has llvm-dis read the AIR and writes, for each function,

   <name>.ll      the AIR as it is, with what it calls of Metal's defined
                  and a way in for mtlsim: sim_<name>(in, resources, out)
   air_native.c   what each function takes and gives, from the AIR's own
                  metadata, and which library it came in

clang then compiles both. Anything in the AIR this does not know fails
here, so mtlsim never guesses. Needs llvm-dis of an LLVM that still reads
bitcode of LLVM 3.5, as 18 does.
"""

import hashlib
import os
import re
import struct
import subprocess
import sys


def fail(why):
    sys.exit("air_native.py: " + why)


def tags(data):
    """A run of the container's tags: name, 16-bit length, data"""
    at, out = 0, {}
    while data[at:at + 4] != b"ENDT":
        name = data[at:at + 4]
        size = struct.unpack_from("<H", data, at + 4)[0]
        out[name] = data[at + 6:at + 6 + size]
        at += 6 + size
        if at >= len(data):
            fail("a tag list with no end")
    return out


def take_apart(lib, path):
    """(name, stage, bitcode) of the one function"""
    if lib[:4] != b"MTLB":
        fail(path + ": not a Metal library")
    size, entries, entries_size, public, public_size, private, private_size, \
        code, code_size = struct.unpack_from("<9Q", lib, 16)
    if size != len(lib) or code + code_size != size:
        fail(path + ": the library's sizes do not add up")
    count = struct.unpack_from("<I", lib, entries)[0]
    if count != 1:
        fail(path + ": more than one function")
    length = struct.unpack_from("<I", lib, entries + 4)[0]
    entry  = tags(lib[entries + 8:entries + 4 + length])
    offsets = struct.unpack("<3Q", entry[b"OFFT"])
    if b"MDSZ" not in entry:
        fail(path + ": no size of the bitcode (MDSZ)")
    length  = struct.unpack("<Q", entry[b"MDSZ"])[0]
    bitcode = lib[code + offsets[2]:code + offsets[2] + length]
    if code + offsets[2] + length > size:
        fail(path + ": the bitcode runs past the library")
    if hashlib.sha256(bitcode).digest() != entry[b"HASH"]:
        fail(path + ": the bitcode is not what its hash says")
    return entry[b"NAME"].rstrip(b"\0").decode(), entry[b"TYPE"][0], bitcode


def split_args(text):
    """Top-level commas of an argument or operand list"""
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch in "<({[":
            depth += 1
        elif ch in ">)}]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def comps(kind):
    m = re.match(r"<(\d) x (float|i32)>", kind)
    return int(m.group(1)) if m else 1


def integer(kind):
    return "MTLSIM_INTEGER" if "i32" in kind else "0"


def define_air(name, result, args):
    """What a function of Metal's does, for the ones the shaders call"""
    names = ["%%a%d" % i for i in range(len(args))]
    head  = "define internal %s @%s(%s) {\n" % (
        result, name, ", ".join("%s %s" % a for a in zip(args, names)))
    m = re.match(r"air\.dot\.v(\d)f32$", name)
    if m:
        n, body, total = int(m.group(1)), "", None
        for i in range(n):
            body += "  %%x%d = extractelement %s %%a0, i32 %d\n" % (i, args[0], i)
            body += "  %%y%d = extractelement %s %%a1, i32 %d\n" % (i, args[1], i)
            body += "  %%m%d = fmul float %%x%d, %%y%d\n" % (i, i, i)
            if total is None:
                total = "%m0"
            else:
                body += "  %%s%d = fadd float %s, %%m%d\n" % (i, total, i)
                total = "%%s%d" % i
        return head + body + "  ret float %s\n}\n" % total
    if re.match(r"air\.mix\.(v\d)?f32$", name):
        return head + ("  %%d = fsub %s %%a1, %%a0\n  %%m = fmul %s %%d, %%a2\n"
                       "  %%r = fadd %s %%a0, %%m\n  ret %s %%r\n}\n"
                       % (result, result, result, result))
    m = re.match(r"air\.fast_(sqrt|sin|log2|floor|rint)\.((v\d)?f32)$", name)
    if m:
        llvm = "llvm.%s.%s" % (m.group(1), m.group(2))
        return (head + "  %%r = call %s @%s(%s)\n  ret %s %%r\n}\n"
                % (result, llvm, ", ".join("%s %s" % a for a in zip(args, names)),
                   result)
                + "declare %s @%s(%s)\n" % (result, llvm, ", ".join(args)))
    m = re.match(r"air\.convert\.([fsu])\.(?:v\d)?[fi]32\.([fsu])\.(?:v\d)?[fi]32$", name)
    if m and "f" in m.groups() and m.group(1) != m.group(2):
        how = {"fs": "sitofp", "fu": "uitofp", "sf": "fptosi", "uf": "fptoui"}[m.group(1) + m.group(2)]
        return head + "  %%r = %s %s %%a0 to %s\n  ret %s %%r\n}\n" % (how, args[0], result, result)
    if name == "air.sample_texture_2d.v4f32":
        # texture, sampler, where, an offset?, the offset, a level?, level
        # or bias
        return head + (
            "  %o = alloca [4 x float], align 16\n"
            "  %u = extractelement <2 x float> %a2, i32 0\n"
            "  %v = extractelement <2 x float> %a2, i32 1\n"
            "  %l = zext i1 %a5 to i32\n"
            "  call void @mtlsim_sample(ptr %a0, ptr %a1, float %u, float %v, i32 %l, float %a6, ptr %o)\n"
            "  %r = load <4 x float>, ptr %o, align 4\n  ret <4 x float> %r\n}\n")
    if name in ("air.read_texture_2d.v4f32", "air.read_texture_2d_ms.v4f32"):
        which = "i32 0, i32 %a2" if "_ms" in name else "i32 %a2, i32 0"
        return head + (
            "  %o = alloca [4 x float], align 16\n"
            "  %x = extractelement <2 x i32> %a1, i32 0\n"
            "  %y = extractelement <2 x i32> %a1, i32 1\n"
            "  call void @mtlsim_read(ptr %a0, i32 %x, i32 %y, " + which + ", ptr %o)\n"
            "  %r = load <4 x float>, ptr %o, align 4\n  ret <4 x float> %r\n}\n")
    if name == "air.discard_fragment":
        return head + "  call void @mtlsim_discard()\n  ret void\n}\n"
    fail("the shaders call %s, which mtlsim does not have" % name)


def native(name, stage, bitcode, out):
    text = subprocess.run([os.environ.get("LLVM_DIS", "llvm-dis"), "-o", "-"], input=bitcode,
                          stdout=subprocess.PIPE, check=True).stdout.decode()
    nodes = dict(re.findall(r"^(!\d+) = !\{(.*)\}$", text, re.M))
    named = dict(re.findall(r"^(!air\.\w+) = !\{(.*)\}$", text, re.M))
    root  = named.get("!air.fragment" if stage else "!air.vertex")
    if not root:
        fail(name + ": no entry point of its stage")
    fn, outs, ins = split_args(nodes[root])
    version = [int(n) for n in re.findall(r"i32 (\d+)", nodes[named["!air.version"]])]
    if not fn.endswith("@" + name):
        fail(name + ": the entry point is not the function the library names")
    define = re.search(r"^define (.*) @%s\((.*)\) (#\d+ )?\{$" % re.escape(name),
                       text, re.M)
    result = define.group(1)
    whole  = not result.startswith("<{")
    kinds  = [re.match(r"(<\d x \w+>|float|i32|ptr)", a).group(1)
              for a in split_args(define.group(2))]

    def strings(node):
        return re.findall(r'!"([^"]*)"', node)

    def ints(node):
        return [int(i) for i in re.findall(r"i32 (-?\d+)", node)]

    table_args, load, call = [], [], []
    nin = nptr = 0
    for i, ref in enumerate(split_args(nodes[ins])):
        node, kind, words = nodes[ref], kinds[i], strings(nodes[ref])
        what = words[0]
        if kind == "ptr":
            load.append("  %%p%d = getelementptr ptr, ptr %%res, i32 %d\n"
                        "  %%a%d = load ptr, ptr %%p%d\n" % (i, nptr, i, i))
            nptr += 1
        else:
            load.append("  %%p%d = getelementptr [4 x float], ptr %%in, i32 %d\n"
                        "  %%a%d = load %s, ptr %%p%d, align 4\n"
                        % (i, nin, i, kind, i))
            nin += 1
        call.append("%s %%a%d" % (kind, i))
        if what == "air.vertex_input":
            table_args.append(("MTLSIM_VERTEX_INPUT", ints(node)[1], comps(kind), integer(kind), 0, ""))
        elif what == "air.fragment_input":
            how = [flag for word, flag in (
                ("air.flat", "MTLSIM_FLAT"), ("air.centroid", "MTLSIM_AT_CENTROID"),
                ("air.sample", "MTLSIM_AT_SAMPLE"), ("air.no_perspective", "MTLSIM_NO_PERSPECTIVE"))
                if word in words]
            if "air.flat" not in words and not (
                    set(words) & {"air.center", "air.centroid", "air.sample"}
                    and set(words) & {"air.perspective", "air.no_perspective"}):
                fail("%s: how %s is interpolated is not said" % (name, words[-1]))
            table_args.append(("MTLSIM_VARYING", 0, comps(kind), " | ".join([integer(kind)] + how), 0, words[-1]))
        elif what == "air.position":
            table_args.append(("MTLSIM_POSITION", 0, 4, 0, 0, ""))
        elif what == "air.vertex_id":
            table_args.append(("MTLSIM_VERTEX_ID", 0, 1, 0, 0, ""))
        elif what == "air.sample_id":
            table_args.append(("MTLSIM_SAMPLE_ID", 0, 1, 0, 0, ""))
        elif what == "air.buffer":
            if "air.buffer_size" in words:
                table_args.append(("MTLSIM_BUFFER", ints(node)[2], 0, 0, ints(node)[1], ""))
            else:
                table_args.append(("MTLSIM_BUFFER", ints(node)[1], 0, 0, 4, ""))
        elif what == "air.texture":
            table_args.append(("MTLSIM_TEXTURE", ints(node)[1], 0,
                               "MTLSIM_MULTISAMPLED" if "texture2d_ms<float, read>" in words else 0, 0, ""))
        elif what == "air.sampler":
            table_args.append(("MTLSIM_SAMPLER", ints(node)[1], 0, 0, 0, ""))
        else:
            fail("%s: an argument that is %s" % (name, what))

    table_outs, store = [], []
    out_kinds = [result] if whole else split_args(result[2:-2].strip())
    for i, ref in enumerate(split_args(nodes[outs])):
        words = strings(nodes[ref])
        if words[0] == "air.position":
            table_outs.append(("MTLSIM_POSITION", 0, 4, 0, 0, ""))
        elif words[0] == "air.vertex_output":
            table_outs.append(("MTLSIM_VARYING", 0, comps(out_kinds[i]), integer(out_kinds[i]), 0, words[-1]))
        elif words[0] == "air.render_target":
            # the first colour, and which of the two that blend it is
            # (in AIR before 2.0 Metal takes no notice of that)
            place = ints(nodes[ref])[:1 if version < [2] else 2] + [0]
            if place[0]:
                fail(name + ": more than one colour attachment")
            table_outs.append(("MTLSIM_TARGET", place[1], 4, 0, 0, ""))
        elif words[:3] == ["air.depth", "air.depth_qualifier", "air.any"]:
            table_outs.append(("MTLSIM_DEPTH", 0, 1, 0, 0, ""))
        else:
            fail("%s: a result that is %s" % (name, words[0]))
        value = "%r"
        if not whole:
            store.append("  %%r%d = extractvalue %s %%r, %d\n" % (i, result, i))
            value = "%%r%d" % i
        store.append("  %%o%d = getelementptr [4 x float], ptr %%out, i32 %d\n"
                     "  store %s %s, ptr %%o%d, align 4\n"
                     % (i, i, out_kinds[i], value, i))

    # the AIR, for this machine: no triple, no address spaces, and what it
    # declares of Metal's defined
    body = []
    for line in text.split("\n"):
        if line.startswith(("target ", "attributes ", "source_filename")):
            continue
        m = re.match(r"declare (.*) @(air\.[\w.]+)\((.*)\)", line)
        if m:
            types = [re.sub(r" (nocapture|readonly)", "", a)
                     for a in split_args(re.sub(r" addrspace\(\d\)", "", m.group(3)))]
            body.append(define_air(m.group(2), m.group(1), types))
            continue
        line = re.sub(r" addrspace\(\d\)", "", line)
        line = re.sub(r"\) #\d+( \{)?$", lambda g: ")" + (g.group(1) or ""), line)
        body.append(line)
    body.append("declare void @mtlsim_sample(ptr, ptr, float, float, i32, float, ptr)\n"
                "declare void @mtlsim_read(ptr, i32, i32, i32, i32, ptr)\n"
                "declare void @mtlsim_discard()\n")
    body.append("define void @sim_%s(ptr %%in, ptr %%res, ptr %%out) {\n%s"
                "  %%r = call %s @%s(%s)\n%s  ret void\n}\n"
                % (name, "".join(load), result, name, ", ".join(call),
                   "".join(store)))
    with open(os.path.join(out, name + ".ll"), "w") as f:
        f.write("\n".join(body))
    return table_args, table_outs


def main():
    if len(sys.argv) != 3:
        fail("usage: air_native.py <out directory> <directory of libraries>")
    out   = sys.argv[1]
    table = ['/* made by air_native.py */', '#include "mtlsim.h"', ""]
    rows  = []
    files = sorted(f for f in os.listdir(sys.argv[2]) if f.endswith(".metallib"))
    if not files:
        fail("no libraries in " + sys.argv[2])
    for path in files:
        with open(os.path.join(sys.argv[2], path), "rb") as f:
            lib = f.read()
        name, stage, bitcode = take_apart(lib, path)
        args, outs = native(name, stage, bitcode, out)
        fnv = 2166136261
        for b in lib:
            fnv = ((fnv ^ b) * 16777619) & 0xffffffff
        def rows_of(items):
            return ",\n".join('   { %s, %d, %d, %s, %d, "%s" }' % i for i in items) or "   { 0 }"
        table += ["void sim_%s(const float *in, void *const *res, float *out);" % name,
                  "static const mtlsim_arg_t %s_args[] = {\n%s\n};" % (name, rows_of(args)),
                  "static const mtlsim_arg_t %s_outs[] = {\n%s\n};" % (name, rows_of(outs))]
        rows.append('   { "%s", %d, %du, 0x%08xu, sim_%s, %s_args, %s_outs, %d, %d }'
                    % (name, stage, len(lib), fnv, name, name, name, len(args), len(outs)))
    table += ["const mtlsim_function_t mtlsim_functions[] = {\n%s\n};" % ",\n".join(rows),
              "const unsigned mtlsim_num_functions = %d;" % len(rows), ""]
    with open(os.path.join(out, "air_native.c"), "w") as f:
        f.write("\n".join(table))


main()
