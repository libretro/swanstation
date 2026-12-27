#!/usr/bin/env python3
"""metal_air.py: a shader's SPIR-V as AIR, for tools/regen_metal_air.py.

There is no Metal source: the SPIR-V is translated to AIR, the Apple
Intermediate Representation, which is LLVM IR with functions and metadata of
Apple's, and that is put in the .metallib container Metal loads. A shader is
of the oldest Metal that has what it uses - 1.1 (macOS 10.11, iOS 9, tvOS 9),
or 1.2 (macOS 10.12, iOS 10, tvOS 10) with a second colour to blend by - and
a system takes the AIR of every Metal before its own.

The environment's OPT names the opt of LLVM 3.5: Apple's bitcode was of that
age then, and what a later LLVM writes such a system cannot read. From
https://github.com/llvm/llvm-project, tag llvmorg-3.5.2, with a compiler of
today:

   cmake llvm -DCMAKE_BUILD_TYPE=Release -DLLVM_TARGETS_TO_BUILD= \\
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \\
      -DCMAKE_CXX_FLAGS="-std=c++11 -w -fpermissive -include cstdint" \\
      -DCMAKE_CXX_FLAGS_RELEASE="-O0 -DNDEBUG"
   make opt

Not optimized: GCC 13 and clang 18 make of that source at -O2 an opt that no
longer folds constants (60.5 - 1280.0 stays an expression), and check_opt()
refuses one that does not.

The SPIR-V is glslang's for OpenGL (-G), and has to be one function
(spirv-opt --merge-return --inline-entry-points-exhaustive).

Where the shader's resources go in src/core/gpu_metal.c: the uniform block is
buffer 0 of a fragment function and buffer 1 of a vertex function, after the
vertices; the pixels of an upload are buffer 1 of a fragment function; a
texture and its sampler have the number of their binding.
"""

import hashlib
import os
import re
import struct
import subprocess
import sys

# Name, triples by Metal version, SDK version and the container's platform.
# Apple's compiler makes tvOS the same as iOS.
TARGETS = (
    ("ios",   {(1, 1): "air64-apple-ios9.0.0", (2, 0): "air64-apple-ios11.0.0"},
     (14, 2), 0x0001),
    ("macos", {(1, 1): "air64-apple-macosx10.11.0",
               (2, 0): "air64-apple-macosx10.13.0"}, (11, 1), 0x8001),
)

# The version of the AIR of each
AIR_VERSION = {(1, 1): (1, 8), (2, 0): (2, 0)}

BUFFER_INDEX = {"vertex": 1, "fragment": 0}
STORAGE_INDEX = 1

LAYOUT = ("e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64"
          "-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64"
          "-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256"
          "-v512:512:512-v1024:1024:1024-n8:16:32")

FUNCTION_ATTRS = (
    '"correctly-rounded-divide-sqrt-fp-math"="false" '
    '"disable-tail-calls"="false" "less-precise-fpmad"="false" '
    '"no-infs-fp-math"="true" "no-jump-tables"="false" '
    '"no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" '
    '"no-trapping-math"="true" "stack-protector-buffer-size"="8" '
    '"unsafe-fp-math"="true" "use-soft-float"="false"')

TEXTURE = "%struct._texture_2d_t addrspace(1)*"
SAMPLER = "%struct._sampler_t addrspace(2)*"
# texture, sampler, where, a flag Apple's compiler always sets, the offset,
# whether the last is a level and not a bias, the level or the bias, and what
# AIR 2.0 has behind it
SAMPLE  = ("<4 x float> @air.sample_texture_2d.v4f32(%s nocapture readonly%s, "
           "%s nocapture readonly%s, <2 x float>%s, i1%s, <2 x i32>%s, i1%s, "
           "float%s%s)")
TEXTURE_MS = "%struct._texture_2d_ms_t addrspace(1)*"
# texture, where, which sample
READ_MS = ("<4 x float> @air.read_texture_2d_ms.v4f32(%s nocapture readonly%s, "
           "<2 x i32>%s, i32%s)")
READ    = ("<4 x float> @air.read_texture_2d.v4f32(%s nocapture readonly%s, "
           "<2 x i32>%s, i32%s)")


def fail(why):
    sys.exit("metal_air.py: " + why)


def floatstr(value):
    return "0x%016X" % struct.unpack("<Q", struct.pack("<d", value))


# ---- SPIR-V, as much of it as the shaders have ---------------------------

class Type:
    def __init__(self, kind, elem=None, count=0, members=(), signed=False,
                 samples=False):
        self.kind    = kind      # void bool int float vector array struct ...
        self.elem    = elem
        self.count   = count     # a struct's is its id
        self.members = members
        self.signed  = signed    # of an int
        self.samples = samples   # of an image: it is a multisampled one

    def ir(self):
        if self.kind == "float":
            return "float"
        if self.kind == "int":
            return "i32"
        if self.kind == "bool":
            return "i1"
        if self.kind == "vector":
            return "<%d x %s>" % (self.count, self.elem.ir())
        if self.kind == "struct":
            return "%%b%d" % self.count
        fail("no type for " + self.kind)

    def msl(self):
        if self.kind == "vector":
            return self.elem.msl() + str(self.count)
        if self.kind == "int":
            return "int" if self.signed else "uint"
        return self.kind

    def size(self):
        """in a uniform block"""
        if self.kind == "vector":
            return 16 if self.count > 2 else 4 * self.count
        return 4

    def align(self):
        return self.size()

    def scalar(self):
        return self.elem if self.kind == "vector" else self

    def mangled(self):
        """as in the name Metal's compiler gives a varying"""
        one = {"float": "f", "int": "i"}[self.scalar().kind]
        if one == "i" and not self.scalar().signed:
            one = "j"
        return "Dv%d_%s" % (self.count, one) if self.kind == "vector" else one


class Shader:
    """One entry point in LLVM IR."""

    INPUT, OUTPUT, UNIFORM, FUNCTION, CONSTANT = 1, 3, 2, 7, 0
    POSITION, VERTEX_ID, FRAG_COORD, SAMPLE_ID, FRAG_DEPTH = 0, 5, 15, 18, 22
    NOPERSPECTIVE, FLAT, CENTROID, SAMPLE_RATE = 13, 14, 16, 17
    BUILTIN, BUFFER_BLOCK, LOCATION, INDEX, BINDING, OFFSET \
        = 11, 3, 30, 32, 33, 35

    def __init__(self, words, name):
        self.entry     = name
        self.names     = {}
        self.members   = {}
        self.decorate  = {}
        self.offsets   = {}
        self.types     = {}
        self.values    = {}      # id: (type, text), text a list for an array
        self.pointers  = {}      # id: (kind, type, text ...)
        self.variables = []
        self.truths    = {}      # id of a float: the bool it is 1 or 0 for
        self.used      = set()   # the variables something refers to
        self.locals    = []
        self.body      = []
        self.declares  = {}
        self.temps     = 0
        self.model     = None
        self.functions = 0
        self.parse(words)
        self.variables = [v for v in self.variables if v[0] in self.used]

    def language(self):
        """The Metal a shader is for: 1.1, and 2.0 with two colours to blend by.
        Metal 1.2 has those, but its AIR says it is 1.8, as 1.1's does, and in
        that Metal does not see which of the two a colour is: it refused each
        pipeline state that blends by the second. AIR 2.0 has always had it."""
        dual = any(self.decorate.get((v[0], self.INDEX)) for v in self.variables)
        return (2, 0) if dual else (1, 1)

    # -- emitting --

    def temp(self):
        self.temps += 1
        return "%%t%d" % self.temps

    def emit(self, text):
        self.body.append("  " + text)

    def value(self, text):
        name = self.temp()
        self.emit("%s = %s" % (name, text))
        return name

    def call(self, function, result, args):
        """args: (type, text)"""
        self.declares[function] = "declare %s @%s(%s) #1" % (
            result, function, ", ".join(a[0] for a in args))
        return self.value("call %s @%s(%s) #1" % (
            result, function, ", ".join("%s %s" % a for a in args)))

    def splat(self, kind, scalar):
        if kind.kind != "vector":
            return scalar
        one = self.value("insertelement %s undef, %s %s, i32 0"
                         % (kind.ir(), kind.elem.ir(), scalar))
        return self.value("shufflevector %s %s, %s undef, <%d x i32> "
                          "zeroinitializer"
                          % (kind.ir(), one, kind.ir(), kind.count))

    def op(self, name, kind, a, b):
        return self.value("%s fast %s %s, %s" % (name, kind.ir(), a, b))

    def choose(self, test, kind, a, b, yes, no):
        """yes where a `test` b, else no"""
        flags = "<%d x i1>" % kind.count if kind.kind == "vector" else "i1"
        which = self.value("%s %s %s, %s" % (test, kind.ir(), a, b))
        return self.value("select %s %s, %s %s, %s %s"
                          % (flags, which, kind.ir(), yes, kind.ir(), no))

    def pick(self, test, kind, a, b):
        """a where a `test` b, else b: what min and max are"""
        return self.choose(test, kind, a, b, a, b)

    def number(self, kind, value):
        text = floatstr(value)
        if kind.kind == "vector":
            return "<" + ", ".join(["float " + text] * kind.count) + ">"
        return text

    # -- reading --

    def parse(self, words):
        if words[0] != 0x07230203:
            fail("not SPIR-V")
        at = 5
        while at < len(words):
            count = words[at] >> 16
            self.instruction(words[at] & 0xffff, words[at + 1:at + count])
            at += count

    @staticmethod
    def string(words):
        data = struct.pack("<%dI" % len(words), *words)
        return data[:data.index(b"\0")].decode()

    def const(self, ident):
        if not re.match(r"-?\d+$", self.values[ident][1]):
            fail("%s: an index that is not a constant" % self.entry)
        return int(self.values[ident][1])

    def instruction(self, code, w):
        handler = getattr(self, "op_%d" % code, None)
        if handler:
            handler(w)
        # Capability, ExtInstImport, MemoryModel, ExecutionMode, Source,
        # SourceExtension, FunctionEnd, SelectionMerge, LoopMerge
        elif code not in (17, 11, 14, 16, 3, 4, 56, 247, 246):
            fail("%s: SPIR-V instruction %d is not translated" % (self.entry, code))

    def op_15(self, w):          # EntryPoint
        self.model = {0: "vertex", 4: "fragment"}[w[0]]

    def op_5(self, w):           # Name
        self.names[w[0]] = self.string(w[1:])

    def op_6(self, w):           # MemberName
        self.members[w[0], w[1]] = self.string(w[2:])

    def op_71(self, w):          # Decorate
        self.decorate[w[0], w[1]] = w[2] if len(w) > 2 else True

    def op_72(self, w):          # MemberDecorate
        if w[2] == self.OFFSET:
            self.offsets[w[0], w[1]] = w[3]
        if w[2] == self.BUILTIN and w[3] == self.POSITION:
            self.decorate[w[0], "position"] = w[1]

    def op_19(self, w):
        self.types[w[0]] = Type("void")

    def op_20(self, w):
        self.types[w[0]] = Type("bool")

    def op_21(self, w):
        self.types[w[0]] = Type("int", signed=bool(w[2]))

    def op_22(self, w):
        self.types[w[0]] = Type("float")

    def op_23(self, w):
        self.types[w[0]] = Type("vector", self.types[w[1]], w[2])

    def op_25(self, w):          # Image: sampled type, dim, depth, arrayed, MS
        if w[2] != 1 or w[4]:
            fail("an image other than a 2D one")
        self.types[w[0]] = Type("image", samples=bool(w[5]))

    def op_27(self, w):
        self.types[w[0]] = self.types[w[1]]

    def op_28(self, w):
        self.types[w[0]] = Type("array", self.types[w[1]], self.const(w[2]))

    def op_29(self, w):          # RuntimeArray
        self.types[w[0]] = Type("array", self.types[w[1]], 0)

    def op_30(self, w):
        self.types[w[0]] = Type("struct", None, w[0],
                                [self.types[t] for t in w[1:]])

    def op_32(self, w):
        self.types[w[0]] = Type("pointer", self.types[w[2]], w[1])

    def op_33(self, w):
        self.types[w[0]] = Type("function")

    def op_1(self, w):           # Undef
        self.values[w[1]] = (self.types[w[0]], "undef")

    def op_41(self, w):          # ConstantTrue
        self.values[w[1]] = (self.types[w[0]], "true")

    def op_42(self, w):          # ConstantFalse
        self.values[w[1]] = (self.types[w[0]], "false")

    def op_43(self, w):          # Constant
        kind = self.types[w[0]]
        text = str(w[2] - (1 << 32) if w[2] >> 31 else w[2]) \
            if kind.kind == "int" else floatstr(
                struct.unpack("<f", struct.pack("<I", w[2]))[0])
        self.values[w[1]] = (kind, text)

    def op_44(self, w):          # ConstantComposite
        kind  = self.types[w[0]]
        parts = [self.values[v][1] for v in w[2:]]
        self.values[w[1]] = (kind, parts if kind.kind == "array" else
            "<" + ", ".join("%s %s" % (kind.elem.ir(), p) for p in parts) + ">")

    # -- variables: each is memory, which LLVM then does away with --

    def op_54(self, w):          # Function
        self.functions += 1
        if self.functions > 1:
            fail("more than one function: inline the SPIR-V first")

    def op_59(self, w):          # Variable
        kind    = self.types[w[0]].elem
        ident   = w[1]
        storage = w[2]
        name    = self.names.get(ident, "v%d" % ident)
        if storage == self.FUNCTION:
            if kind.kind == "array":
                self.pointers[ident] = ("table", kind, None)
                return
            self.locals.append("  %%v%d = alloca %s, align 16"
                               % (ident, kind.ir()))
            self.pointers[ident] = ("slot", kind, "%%v%d" % ident)
            return
        self.variables.append((ident, storage, kind, name))
        if storage == self.OUTPUT and kind.kind == "struct":
            self.pointers[ident] = ("block", kind, "%%out%d" % ident)
        elif storage == self.OUTPUT:
            self.pointers[ident] = ("slot", kind, "%%out%d" % ident)
        elif storage == self.INPUT:
            self.pointers[ident] = ("slot", kind, "%%in%d" % ident)
        elif storage == self.CONSTANT:
            self.pointers[ident] = ("texture", kind, ident)
        elif self.decorate.get((kind.count, self.BUFFER_BLOCK)):
            self.pointers[ident] = ("storage", kind, "%%arg%d" % ident)
        else:
            self.pointers[ident] = ("buffer", kind, "%%arg%d" % ident)

    def index(self, ident):
        kind, text = self.values[ident]
        return "i32 " + text

    def op_65(self, w):          # AccessChain
        kind = self.types[w[0]].elem
        base = self.pointers[w[2]]
        self.used.add(w[2])
        if base[0] == "block":
            if [self.const(i) for i in w[3:]] \
                    != [self.decorate[base[1].count, "position"]]:
                fail("a built-in output other than the position")
            self.pointers[w[1]] = ("slot", kind, base[2])
            return
        if base[0] == "table":
            if len(w) == 4 and base[2]:
                self.pointers[w[1]] = ("entry", kind, base[2], self.text(w[3]))
                return
            # an array of variables: each is one of its own
            place = "%%v%d_%d" % (w[2], self.const(w[3]))
            if "  %s = alloca %s, align 16" % (place, base[1].elem.ir()) \
                    not in self.locals:
                self.locals.append("  %s = alloca %s, align 16"
                                   % (place, base[1].elem.ir()))
            self.pointers[w[1]] = ("slot", kind, place)
            if len(w) == 5:
                self.pointers[w[1]] = ("slot", kind, self.value(
                    "getelementptr inbounds %s* %s, i32 0, %s"
                    % (base[1].elem.ir(), place, self.index(w[4]))))
            return
        if base[0] == "storage":
            # the array is all there is in the block: its pointer is one to
            # the first of its elements
            if len(w) != 5 or self.const(w[3]) != 0:
                fail("a storage block of more than an array")
            self.pointers[w[1]] = ("buffer", kind, self.value(
                "getelementptr inbounds %s addrspace(1)* %s, %s"
                % (kind.ir(), base[2], self.index(w[4]))))
            return
        if base[0] not in ("slot", "buffer"):
            fail("an access chain into " + base[0])
        space = " addrspace(1)" if base[0] == "buffer" else ""
        place = self.value("getelementptr inbounds %s%s* %s, i32 0, %s" % (
            base[1].ir(), space, base[2],
            ", ".join(self.index(i) for i in w[3:])))
        self.pointers[w[1]] = (base[0], kind, place)

    def entry_of(self, values, index):
        """An element of a constant array of small integers. The array is
        packed, four bits for each, into words: no memory is needed."""
        numbers = [int(v) for v in values]
        if len(numbers) != 16 or min(numbers) < -8 or max(numbers) > 7:
            fail("a table other than 16 numbers of four bits")
        words = [sum((n & 15) << (4 * i) for i, n in enumerate(half))
                 for half in (numbers[:8], numbers[8:])]
        words = [v - (1 << 32) if v >> 31 else v for v in words]
        low   = self.value("icmp ult i32 %s, 8" % index)
        word  = self.value("select i1 %s, i32 %d, i32 %d" % (low, *words))
        shift = self.value("and i32 %s, 7" % index)
        shift = self.value("shl i32 %s, 2" % shift)
        shift = self.value("sub i32 28, %s" % shift)
        word  = self.value("shl i32 %s, %s" % (word, shift))
        return self.value("ashr i32 %s, 28" % word)

    def op_61(self, w):          # Load
        kind    = self.types[w[0]]
        pointer = self.pointers[w[2]]
        self.used.add(w[2])
        if pointer[0] == "texture":
            self.pointers[w[1]] = pointer
        elif pointer[0] == "entry":
            self.values[w[1]] = (kind, self.entry_of(pointer[2], pointer[3]))
        elif pointer[0] == "slot":
            self.values[w[1]] = (kind, self.value(
                "load %s* %s, align %d" % (kind.ir(), pointer[2],
                                           kind.align())))
        elif pointer[0] == "buffer":
            self.values[w[1]] = (kind, self.value(
                "load %s addrspace(1)* %s, align %d"
                % (kind.ir(), pointer[2], kind.align())))
        else:
            fail("a load from " + pointer[0])

    def op_62(self, w):          # Store
        pointer    = self.pointers[w[0]]
        kind, text = self.values[w[1]]
        self.used.add(w[0])
        if pointer[0] == "table":
            self.pointers[w[0]] = ("table", kind, text)
            return
        if pointer[0] != "slot":
            fail("a store to " + pointer[0])
        self.emit("store %s %s, %s* %s, align %d"
                  % (kind.ir(), text, kind.ir(), pointer[2], kind.align()))

    # -- values --

    def result(self, w, text):
        self.values[w[1]] = (self.types[w[0]], text)

    def text(self, ident):
        return self.values[ident][1]

    def binary(self, w, name):
        self.result(w, self.op(name, self.types[w[0]], self.text(w[2]),
                               self.text(w[3])))

    def whole(self, w, name):
        self.result(w, self.value("%s %s %s, %s" % (
            name, self.types[w[0]].ir(), self.text(w[2]), self.text(w[3]))))

    def compare(self, w, test):
        kind = self.values[w[2]][0]
        self.result(w, self.value("%s %s %s, %s" % (
            test, kind.ir(), self.text(w[2]), self.text(w[3]))))

    def convert(self, w, name):
        self.result(w, self.value("%s %s %s to %s" % (
            name, self.values[w[2]][0].ir(), self.text(w[2]),
            self.types[w[0]].ir())))

    def op_109(self, w):
        self.convert(w, "fptoui")

    def op_110(self, w):
        self.convert(w, "fptosi")

    def op_111(self, w):
        self.convert(w, "sitofp")

    def op_112(self, w):
        self.convert(w, "uitofp")

    def op_124(self, w):         # Bitcast
        kind, text = self.values[w[2]]
        if kind.ir() == self.types[w[0]].ir():
            self.result(w, text)     # an int is signed only in its uses
        else:
            self.convert(w, "bitcast")

    def op_127(self, w):         # FNegate
        kind = self.types[w[0]]
        self.result(w, self.op("fsub", kind, self.number(kind, -0.0),
                               self.text(w[2])))

    def op_142(self, w):         # VectorTimesScalar
        kind = self.types[w[0]]
        self.result(w, self.op("fmul", kind, self.text(w[2]),
                               self.splat(kind, self.text(w[3]))))

    def op_148(self, w):         # Dot
        kind = self.values[w[2]][0]
        self.result(w, self.call("air.dot.v%df32" % kind.count, "float",
            ((kind.ir(), self.text(w[2])), (kind.ir(), self.text(w[3])))))

    def flags(self, w, name):    # Any, All
        kind, text = self.values[w[2]]
        total      = None
        for i in range(kind.count):
            one   = self.value("extractelement %s %s, i32 %d"
                               % (kind.ir(), text, i))
            total = one if total is None else \
                self.value("%s i1 %s, %s" % (name, total, one))
        self.result(w, total)

    def op_154(self, w):
        self.flags(w, "or")

    def op_155(self, w):
        self.flags(w, "and")

    def op_168(self, w):         # LogicalNot
        kind = self.types[w[0]]
        ones = "true" if kind.kind == "bool" else \
            "<" + ", ".join(["i1 true"] * kind.count) + ">"
        self.result(w, self.value("xor %s %s, %s"
                                  % (kind.ir(), self.text(w[2]), ones)))

    def op_169(self, w):         # Select
        kind = self.types[w[0]]
        if kind.scalar().kind == "float" \
                and self.text(w[3]) == self.number(kind, 1.0) \
                and self.text(w[4]) == self.number(kind, 0.0):
            self.truths[w[1]] = w[2]
        self.result(w, self.value("select %s %s, %s %s, %s %s" % (
            self.values[w[2]][0].ir(), self.text(w[2]), kind.ir(),
            self.text(w[3]), kind.ir(), self.text(w[4]))))

    def op_79(self, w):          # VectorShuffle
        kind = self.values[w[2]][0]
        self.result(w, self.value("shufflevector %s %s, %s %s, <%d x i32> <%s>"
            % (kind.ir(), self.text(w[2]), kind.ir(), self.text(w[3]),
               len(w) - 4, ", ".join("i32 %d" % i for i in w[4:]))))

    def op_80(self, w):          # CompositeConstruct
        kind  = self.types[w[0]]
        whole = "undef"
        at    = 0
        for part in w[2:]:
            pkind, text = self.values[part]
            for i in range(pkind.count or 1):
                scalar = text
                if pkind.kind == "vector":
                    scalar = self.value("extractelement %s %s, i32 %d"
                                        % (pkind.ir(), text, i))
                whole = self.value("insertelement %s %s, %s %s, i32 %d"
                    % (kind.ir(), whole, kind.elem.ir(), scalar, at))
                at   += 1
        self.result(w, whole)

    def op_81(self, w):          # CompositeExtract
        kind, text = self.values[w[2]]
        if kind.kind != "vector" or len(w) != 4:
            fail("an extract from other than a vector")
        self.result(w, self.value("extractelement %s %s, i32 %d"
                                  % (kind.ir(), text, w[3])))

    def sample(self, w, level):
        ident = self.pointers[w[2]][2]
        self.decorate[ident, "sampler"] = True
        # (what is done with the texture, 0 for sampled: in AIR 2.0 alone)
        old  = self.language() < (2, 0)
        self.declares["air.sample_texture_2d.v4f32"] = "declare " \
            + SAMPLE % (TEXTURE, "", SAMPLER, "", "", "", "", "", "",
                        "" if old else ", i32") + " #2"
        self.result(w, self.value("call " + SAMPLE % (
            TEXTURE, " %%arg%d" % ident, SAMPLER, " %%samp%d" % ident,
            " " + self.text(w[3]), " true", " zeroinitializer",
            " true" if level else " false", " " + (level or floatstr(0.0)),
            "" if old else ", i32 0")
            + " #2"))

    def op_87(self, w):          # ImageSampleImplicitLod
        if len(w) > 4:
            fail("a sample with operands")
        self.sample(w, None)

    def op_88(self, w):          # ImageSampleExplicitLod
        if w[4] != 2 or len(w) != 6:
            fail("an explicit sample with other than a level")
        self.sample(w, self.text(w[5]))

    def op_100(self, w):         # Image: of a sampled one
        self.pointers[w[1]] = self.pointers[w[2]]

    def op_95(self, w):          # ImageFetch: with a level, or a sample
        _, kind, ident = self.pointers[w[2]]
        if len(w) != 6 or w[4] != (64 if kind.samples else 2):
            fail("a fetch with other than a level or a sample")
        if self.language() >= (2, 0):
            fail("a fetch in AIR 2.0, where it has an argument more")
        name, form, which = ("air.read_texture_2d_ms.v4f32", READ_MS,
                             TEXTURE_MS) if kind.samples else \
            ("air.read_texture_2d.v4f32", READ, TEXTURE)
        self.declares[name] = "declare " + form % (which, "", "", "") + " #2"
        self.result(w, self.value("call " + form % (
            which, " %%arg%d" % ident, " " + self.text(w[3]),
            " " + self.text(w[5])) + " #2"))

    def floor(self, kind, text):
        name = "air.fast_floor.%sf32" \
            % ("v%d" % kind.count if kind.kind == "vector" else "")
        return self.call(name, kind.ir(), ((kind.ir(), text),))

    def op_12(self, w):          # ExtInst
        kind = self.types[w[0]]
        ir   = kind.ir()
        code = w[3]
        args = [self.text(v) for v in w[4:]]
        tail = ("v%d" % kind.count if kind.kind == "vector" else "") + "f32"
        def one(name):
            return self.call("air.fast_%s.%s" % (name, tail), ir,
                             tuple((ir, a) for a in args))
        def clamp(value, low, high):
            return self.pick("fcmp olt", kind,
                             self.pick("fcmp ogt", kind, value, low), high)
        if code == 2:            # RoundEven
            text = one("rint")
        elif code == 4:          # FAbs
            text = self.choose("fcmp olt", kind, args[0],
                               self.number(kind, 0.0),
                               self.op("fsub", kind, self.number(kind, -0.0),
                                       args[0]), args[0])
        elif code == 6:          # FSign
            zero = self.number(kind, 0.0)
            text = self.choose("fcmp ogt", kind, args[0], zero,
                               self.number(kind, 1.0), self.choose(
                "fcmp olt", kind, args[0], zero, self.number(kind, -1.0),
                zero))
        elif code == 8:          # Floor
            text = one("floor")
        elif code == 10:         # Fract
            text = self.op("fsub", kind, args[0], self.floor(kind, args[0]))
        elif code == 13:         # Sin
            text = one("sin")
        elif code == 30:         # Log2
            text = one("log2")
        elif code == 31:         # Sqrt
            text = one("sqrt")
        elif code == 37:         # FMin
            text = self.pick("fcmp olt", kind, args[0], args[1])
        elif code == 38:         # UMin
            text = self.pick("icmp ult", kind, args[0], args[1])
        elif code == 40:         # FMax
            text = self.pick("fcmp ogt", kind, args[0], args[1])
        elif code == 42:         # SMax
            text = self.pick("icmp sgt", kind, args[0], args[1])
        elif code == 43:         # FClamp
            text = clamp(*args)
        elif code == 45:         # SClamp
            text = self.pick("icmp slt", kind, self.pick(
                "icmp sgt", kind, args[0], args[1]), args[2])
        elif code == 46 and w[6] in self.truths:
            # Of a truth made a number: one of the two, and not a sum with
            # nothing of the other, which may be nothing that can be summed
            which = self.truths[w[6]]
            text  = self.value("select %s %s, %s %s, %s %s" % (
                self.values[which][0].ir(), self.text(which), ir, args[1],
                ir, args[0]))
        elif code == 46:         # FMix
            text = self.call("air.mix." + tail, ir,
                             tuple((ir, a) for a in args))
        elif code == 48:         # Step: 0 below the edge, else 1
            text = self.choose("fcmp olt", kind, args[1], args[0],
                               self.number(kind, 0.0), self.number(kind, 1.0))
        elif code == 49:         # SmoothStep
            text = self.op("fdiv", kind,
                           self.op("fsub", kind, args[2], args[0]),
                           self.op("fsub", kind, args[1], args[0]))
            text = clamp(text, self.number(kind, 0.0), self.number(kind, 1.0))
            text = self.op("fmul", kind, self.op("fmul", kind, text, text),
                self.op("fsub", kind, self.number(kind, 3.0),
                        self.op("fmul", kind, self.number(kind, 2.0), text)))
        elif code == 66:         # Length
            vkind = self.values[w[4]][0]
            text  = args[0]
            text  = self.call("air.dot.v%df32" % vkind.count, "float",
                ((vkind.ir(), text), (vkind.ir(), text))) \
                if vkind.kind == "vector" else self.op("fmul", kind, text, text)
            text  = self.call("air.fast_sqrt.f32", "float",
                              (("float", text),))
        else:
            fail("extended instruction %d is not translated" % code)
        self.result(w, text)

    # -- flow --

    def op_248(self, w):         # Label
        self.body.append("b%d:" % w[0])

    def op_249(self, w):         # Branch
        self.emit("br label %%b%d" % w[0])

    def op_250(self, w):         # BranchConditional
        self.emit("br i1 %s, label %%b%d, label %%b%d"
                  % (self.text(w[0]), w[1], w[2]))

    def op_251(self, w):         # Switch
        self.emit("switch i32 %s, label %%b%d [ %s ]" % (
            self.text(w[0]), w[1], " ".join("i32 %d, label %%b%d" % p
                for p in zip(w[2::2], w[3::2]))))

    def op_245(self, w):         # Phi
        kind = self.types[w[0]]
        self.result(w, self.value("phi %s %s" % (kind.ir(), ", ".join(
            "[ %s, %%b%d ]" % (self.text(w[i]), w[i + 1])
            for i in range(2, len(w), 2)))))

    def op_252(self, w):         # Kill
        self.declares["air.discard_fragment"] = \
            "declare void @air.discard_fragment() #3"
        self.emit("call void @air.discard_fragment() #3")
        self.emit("ret RESULT zeroinitializer")

    def op_253(self, w):         # Return
        self.emit("br label %leave")

    # -- the module --

    def builtin(self, ident):
        return self.decorate.get((ident, self.BUILTIN))

    def interpolation(self, ident, kind):
        if self.decorate.get((ident, self.FLAT)):
            return '!"air.flat"'
        if kind.scalar().kind != "float":
            fail("a varying of integers that is not flat")
        return '!"air.%s", !"air.%s"' % (
            "sample" if self.decorate.get((ident, self.SAMPLE_RATE)) else
            "centroid" if self.decorate.get((ident, self.CENTROID)) else
            "center",
            "no_perspective" if self.decorate.get((ident, self.NOPERSPECTIVE))
            else "perspective")

    def arguments(self):
        """(IR type, name, metadata) in the order Metal's compiler has them:
        inputs, buffers, textures, samplers"""
        inputs, buffers, textures, samplers, structs = [], [], [], [], []
        def location(v):
            return self.decorate.get((v[0], self.LOCATION), 0)
        for v in sorted(self.variables, key=location):
            ident, storage, kind, name = v
            if storage != self.INPUT:
                continue
            tname = kind.msl()
            if self.builtin(ident) == self.VERTEX_ID:
                info, tname = '!"air.vertex_id"', "uint"
            elif self.builtin(ident) == self.SAMPLE_ID:
                info, tname = '!"air.sample_id"', "uint"
            elif self.builtin(ident) == self.FRAG_COORD:
                info  = '!"air.position", !"air.center", !"air.no_perspective"'
            elif self.builtin(ident) is not None:
                fail("built-in input %d" % self.builtin(ident))
            elif self.model == "vertex":
                info  = ('!"air.vertex_input", !"air.location_index", i32 %d, '
                         'i32 1' % location(v))
            else:
                info  = '!"air.fragment_input", !"generated(%d%s%s)", %s' % (
                    len(name), name, kind.mangled(),
                    self.interpolation(ident, kind))
            inputs.append((kind.ir(), "%%arg%d" % ident, info
                + ', !"air.arg_type_name", !"%s", !"air.arg_name", !"%s"'
                % (tname, name)))
        for ident, storage, kind, name in self.variables:
            binding = self.decorate.get((ident, self.BINDING))
            if storage == self.UNIFORM and \
                    self.decorate.get((kind.count, self.BUFFER_BLOCK)):
                elem = kind.members[0].elem
                buffers.append((
                    "%s addrspace(1)* nocapture readonly" % elem.ir(),
                    "%%arg%d" % ident,
                    '!"air.buffer", !"air.location_index", i32 %d, i32 1, '
                    '!"air.read", !"air.arg_type_size", i32 4, '
                    '!"air.arg_type_align_size", i32 4, '
                    '!"air.arg_type_name", !"%s", !"air.arg_name", !"%s"'
                    % (STORAGE_INDEX, elem.msl(),
                       self.members[kind.count, 0])))
            elif storage == self.UNIFORM:
                # LLVM lays the struct out as std140 does, which is held to
                fields = []
                size   = 0
                align  = 4
                for i, member in enumerate(kind.members):
                    offset = self.offsets[kind.count, i]
                    size   = (size + member.align() - 1) & -member.align()
                    if offset != size or (member.kind == "vector"
                                          and member.count == 3):
                        fail("a member of %s that is not where a struct has it"
                             % name)
                    size  += member.size()
                    align  = max(align, member.align())
                    fields.append('i32 %d, i32 %d, i32 0, !"%s", !"%s"'
                        % (offset, member.size(), member.msl(),
                           self.members[kind.count, i]))
                size = (size + align - 1) & -align
                structs.append("%%b%d = type { %s }" % (kind.count, ", ".join(
                    m.ir() for m in kind.members)))
                buffers.insert(0, (
                    "%%b%d addrspace(1)* nocapture readonly" % kind.count,
                    "%%arg%d" % ident,
                    '!"air.buffer", !"air.buffer_size", i32 %d, '
                    '!"air.location_index", i32 %d, i32 1, !"air.read", '
                    '!"air.struct_type_info", !{%s}, !"air.arg_type_size", '
                    'i32 %d, !"air.arg_type_align_size", i32 %d, '
                    '!"air.arg_type_name", !"%s", !"air.arg_name", !"%s"'
                    % (size, BUFFER_INDEX[self.model], ", ".join(fields),
                       size, align, self.names[kind.count],
                       name or "uniforms")))
            elif storage == self.CONSTANT:
                textures.append((
                    (TEXTURE_MS if kind.samples else TEXTURE)
                    + " nocapture readonly", "%%arg%d" % ident,
                    '!"air.texture", !"air.location_index", i32 %d, i32 1, '
                    '!"air.%s", !"air.arg_type_name", '
                    '!"texture2d%s<float, %s>", !"air.arg_name", !"%s"'
                    % (binding, "read" if kind.samples else "sample",
                       "_ms" if kind.samples else "",
                       "read" if kind.samples else "sample", name)))
                if self.decorate.get((ident, "sampler")):
                    samplers.append((SAMPLER + " nocapture readonly",
                        "%%samp%d" % ident,
                        '!"air.sampler", !"air.location_index", i32 %d, '
                        'i32 1, !"air.arg_type_name", !"sampler", '
                        '!"air.arg_name", !"%sSampler"' % (binding, name)))
        return inputs + buffers + textures + samplers, structs

    def outputs(self):
        """(type, id, metadata): the position first, or the colours and then
        the depth"""
        dual = self.language() >= (2, 0)
        out  = []
        for ident, storage, kind, name in self.variables:
            if storage != self.OUTPUT:
                continue
            if kind.kind == "struct":
                kind = kind.members[self.decorate[kind.count, "position"]]
                out.append((-1, kind, ident, '!"air.position", '
                    '!"air.arg_type_name", !"float4", !"air.arg_name", '
                    '!"position"'))
                continue
            if self.builtin(ident) == self.FRAG_DEPTH:
                out.append((99, kind, ident, '!"air.depth", '
                    '!"air.depth_qualifier", !"air.any", '
                    '!"air.arg_type_name", !"float", !"air.arg_name", '
                    '!"depth"'))
                continue
            location = self.decorate[ident, self.LOCATION]
            if self.model == "vertex":
                info = ('!"air.vertex_output", !"generated(%d%s%s)"'
                        % (len(name), name, kind.mangled()))
                info += (', !"air.arg_type_name", !"%s", !"air.arg_name", '
                         '!"%s"' % (kind.msl(), name))
            else:
                index = self.decorate.get((ident, self.INDEX), 0)
                info  = '!"air.render_target", i32 %d, ' % location
                if dual:
                    info += "i32 %d, " % index
                info += '!"air.arg_type_name", !"%s"' % kind.msl()
                location += index
            out.append((location, kind, ident, info))
        return [o[1:] for o in sorted(out, key=lambda o: o[0])]

    def attributes(self):
        """The vertex attributes: (name, location, type), for the container"""
        kinds = {"float": 3, "float2": 4, "float3": 5, "float4": 6, "uint": 33}
        if self.model != "vertex":
            return []
        return [(v[3], self.decorate[v[0], self.LOCATION], kinds[v[2].msl()])
                for v in sorted(self.variables, key=lambda v:
                                self.decorate.get((v[0], self.LOCATION), 0))
                if v[1] == self.INPUT and self.builtin(v[0]) is None]

    def module(self, triple, sdk):
        args, structs = self.arguments()
        outs          = self.outputs()
        first         = self.body.index(next(b for b in self.body
                                             if not b.startswith(" ")))
        whole         = self.model == "fragment" and len(outs) == 1
        result        = outs[0][0].ir() if whole \
            else "<{ " + ", ".join(o[0].ir() for o in outs) + " }>"
        text  = ['target datalayout = "%s"' % LAYOUT,
                 'target triple = "%s"' % triple, ""]
        text += structs
        text += ["%struct._texture_2d_t = type opaque",
                 "%struct._texture_2d_ms_t = type opaque",
                 "%struct._sampler_t = type opaque", "",
                 "define %s @%s(%s) #0 {" % (
                     result, self.entry,
                     ", ".join("%s %s" % a[:2] for a in args))]
        text += [self.body[first]]
        text += self.locals
        text += ["  %%out%d = alloca %s, align 16" % (o[1], o[0].ir())
                 for o in outs]
        for ident, storage, kind, name in self.variables:
            if storage == self.INPUT:
                text += ["  %%in%d = alloca %s, align 16" % (ident, kind.ir()),
                         "  store %s %%arg%d, %s* %%in%d, align %d" % (
                             kind.ir(), ident, kind.ir(), ident,
                             kind.align())]
        text += [b.replace("ret RESULT", "ret " + result)
                 for b in self.body[first + 1:]]
        text += ["leave:"]
        value = "undef"
        for i, o in enumerate(outs):
            text.append("  %%r%d = load %s* %%out%d, align %d"
                        % (i, o[0].ir(), o[1], o[0].align()))
            if not whole:
                text.append("  %%s%d = insertvalue %s %s, %s %%r%d, %d" % (
                    i, result, value, o[0].ir(), i, i))
                value = "%%s%d" % i
        text += ["  ret %s %s" % (result, "%r0" if whole else value), "}", ""]
        text += sorted(self.declares.values())
        text += ["",
            "attributes #0 = { %snounwind %s }" % (
                "noduplicate " if self.model == "fragment" else "",
                FUNCTION_ATTRS),
            "attributes #1 = { nounwind readnone }",
            "attributes #2 = { noduplicate nounwind readonly }",
            "attributes #3 = { noduplicate nounwind }", "",
            "!llvm.module.flags = !{!0, !1}",
            "!llvm.ident = !{!2}",
            "!air.version = !{!3}",
            "!air.language_version = !{!4}",
            "!air.compile_options = !{!5, !6, !7}",
            "!air.%s = !{!8}" % self.model,
            '!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 %d, i32 %d]}' % sdk,
            '!1 = !{i32 1, !"wchar_size", i32 4}',
            '!2 = !{!"libretro metal_air.py"}',
            "!3 = !{i32 %d, i32 %d, i32 0}" % AIR_VERSION[self.language()],
            '!4 = !{!"Metal", i32 %d, i32 %d, i32 0}' % self.language(),
            '!5 = !{!"air.compile.denorms_disable"}',
            '!6 = !{!"air.compile.fast_math_enable"}',
            '!7 = !{!"air.compile.framebuffer_fetch_disable"}',
            "!8 = !{%s (%s)* @%s, !9, !10}" % (result, ", ".join(
                a[0].split("*")[0] + "*" if "*" in a[0] else a[0]
                for a in args), self.entry),
            "!9 = !{%s}" % ", ".join("!{%s}" % o[2] for o in outs),
            "!10 = !{%s}" % ", ".join("!{i32 %d, %s}" % (i, a[2])
                                      for i, a in enumerate(args)), ""]
        # Metadata had a type then: each string and node is marked, but not
        # what the numbered and the named ones themselves are
        for i, line in enumerate(text):
            if not line.startswith("!"):
                continue
            name, value = line.split(" = ", 1)
            if name[1:].isdigit():
                value = re.sub(r'!(?=["{0-9])', "metadata !", value)
            text[i] = name + " = " + value
        return "\n".join(text)


def simple(code, how, name):
    setattr(Shader, "op_%d" % code, lambda self, w: getattr(self, how)(w, name))


for _code, _how, _name in (
        (129, "binary", "fadd"), (131, "binary", "fsub"),
        (133, "binary", "fmul"), (136, "binary", "fdiv"),
        (128, "whole", "add"), (130, "whole", "sub"), (132, "whole", "mul"),
        (134, "whole", "udiv"), (194, "whole", "lshr"),
        (195, "whole", "ashr"), (196, "whole", "shl"), (197, "whole", "or"),
        (199, "whole", "and"), (166, "whole", "or"), (167, "whole", "and"),
        (170, "compare", "icmp eq"), (171, "compare", "icmp ne"),
        (174, "compare", "icmp uge"), (176, "compare", "icmp ult"),
        (177, "compare", "icmp slt"), (180, "compare", "fcmp oeq"),
        (183, "compare", "fcmp une"), (184, "compare", "fcmp olt"),
        (186, "compare", "fcmp ogt"), (188, "compare", "fcmp ole"),
        (190, "compare", "fcmp oge")):
    simple(_code, _how, _name)


# ---- LLVM ----------------------------------------------------------------

PASSES = ("-sroa", "-instcombine", "-simplifycfg", "-gvn", "-instcombine",
          "-simplifycfg", "-dce")


def conversions(text):
    """An integer made a float, or a float an integer, is a call to a function
    of Metal's in the AIR of Apple's compiler, and never LLVM's instruction:
    air.convert.f.v2f32.u.v2i32. LLVM is let have its own up to here, as it
    works out those of constants."""
    kinds    = {"sitofp": ("f", "s"), "uitofp": ("f", "u"),
                "fptosi": ("s", "f"), "fptoui": ("u", "f")}
    declares = {}
    def short(kind):
        m = re.match(r"(?:<(\d) x )?(float|i32)>?$", kind)
        if not m:
            fail("a conversion of " + kind)
        return ("v" + m.group(1) if m.group(1) else "") \
            + {"float": "f32", "i32": "i32"}[m.group(2)]
    def call(m):
        to, of = kinds[m.group(2)]
        name   = "air.convert.%s.%s.%s.%s" % (to, short(m.group(5)), of,
                                              short(m.group(3)))
        declares[name] = "declare %s @%s(%s) nounwind readnone" % (
            m.group(5), name, m.group(3))
        return "%s = tail call %s @%s(%s %s) nounwind readnone" % (
            m.group(1), m.group(5), name, m.group(3), m.group(4))
    text = re.sub(r"^(  %\S+) = (sitofp|uitofp|fptosi|fptoui) "
                  r"(<\d x \w+>|\w+) (.+) to (<\d x \w+>|\w+)$", call, text,
                  flags=re.M)
    if re.search(r"\b(sitofp|uitofp|fptosi|fptoui)\b", text):
        fail("a conversion that is left\n" + text)
    return text + "\n" + "\n".join(sorted(declares.values())) + "\n"


def strip(opt, text):
    """Without the names of values, which are a third of what there is. LLVM's
    -strip takes those of types too, and they are given back: it is by its
    type's, struct._sampler_t, that Metal knows a sampler. One without is
    taken for a sampler with nothing set, nearest and of level 0."""
    define = re.compile(r"^%(\S+) = type (.*)$", re.M)
    named  = define.findall(text)
    text   = opt(text, "-S", "-strip").decode()
    bare   = define.findall(text)
    if [n for n, _ in bare] != [str(i) for i in range(len(named))] \
            or [re.sub(r"%[\w.]+", "%", b) for _, b in named] \
            != [re.sub(r"%[\w.]+", "%", b) for _, b in bare]:
        fail("other types without their names\n" + text)
    names = [n for n, _ in named]
    text  = define.sub(lambda m: "%%%s = type %s" % (names[int(m.group(1))],
                                                    m.group(2)), text)
    # (a type is what a pointer is made of, and no value is)
    return re.sub(r"%(\d+)(?= addrspace\(\d\)\*|\*)",
                  lambda m: "%" + names[int(m.group(1))], text)


def compile_module(text):
    """Bitcode and the text of what is in it"""
    def opt(source, *options):
        done = subprocess.run((os.environ["OPT"],) + options,
                              input=source.encode(), stdout=subprocess.PIPE)
        if done.returncode:
            fail("LLVM does not take\n" + source)
        return done.stdout
    printed = conversions(strip(opt, opt(text, "-S", *PASSES).decode()))
    code    = opt(printed)
    if "air.sampler" in printed and "%struct._sampler_t = type opaque" not in printed:
        fail("a sampler Metal does not know for one\n" + printed)
    if "@llvm." in printed or "alloca" in printed:
        fail("something LLVM's own is left\n" + printed)
    # For Apple's systems LLVM puts it in a wrapper of 16 byte units
    if code[:4] != b"\xde\xc0\x17\x0b" or len(code) % 16:
        fail("not wrapped bitcode")
    return code, printed


# ---- .metallib -----------------------------------------------------------

def tag(name, data):
    return name + struct.pack("<H", len(data)) + data


def sized(data, itself=0):
    return struct.pack("<I", len(data) + itself) + data


def metallib(functions, platform, language):
    """functions: (name, 0 for vertex or 1 for fragment, vertex attributes,
    bitcode). An entry has the tags Apple's metallib writes, in its order:
    MDSZ is the size of the function's bitcode."""
    entries = public = private = code = b""
    for name, stage, attributes, blob in functions:
        infos = b""
        if attributes:
            infos += tag(b"VATT", struct.pack("<H", len(attributes))
                + b"".join(a[0].encode() + b"\0"
                           + struct.pack("<H", a[1] | 0x8000)
                           for a in attributes))
            infos += tag(b"VATY", struct.pack("<H", len(attributes))
                + bytes(a[2] for a in attributes))
        entries += sized(tag(b"NAME", name.encode() + b"\0")
            + tag(b"TYPE", bytes([stage]))
            + tag(b"HASH", hashlib.sha256(blob).digest())
            + tag(b"MDSZ", struct.pack("<Q", len(blob)))
            + tag(b"OFFT", struct.pack("<3Q", len(public), len(private),
                                       len(code)))
            + tag(b"VERS", struct.pack("<4H", *AIR_VERSION[language], *language)) + b"ENDT", 4)
        public  += sized(infos + b"ENDT")
        private += sized(b"ENDT")
        code    += blob
    start    = 88
    at       = start + 4 + len(entries)
    private += bytes(-(at + len(public) + len(private)) % 16)
    places   = (start, len(entries), at, len(public), at + len(public),
                len(private), at + len(public) + len(private), len(code))
    size     = places[6] + places[7]
    return b"MTLB" + struct.pack("<3H2B2H", platform, 2, 2, 0, 0, 0, 0) \
        + struct.pack("<9Q", size, *places) \
        + struct.pack("<I", len(functions)) + entries + public + private + code


# ---- what the script uses ------------------------------------------------

def check_opt():
    """OPT is an opt that works; returns what it says it is"""
    if not os.environ.get("OPT"):
        fail("OPT has to name the opt of LLVM 3.5")
    probe = subprocess.run(
        (os.environ["OPT"], "-instcombine", "-S"), stdout=subprocess.PIPE,
        input=b"define float @f() {\n  %a = fsub float 60.5, 1280.0\n"
              b"  ret float %a\n}\n").stdout
    if b"ret float -1.219500e+03" not in probe:
        fail("this opt does not fold constants: build it without "
             "optimization, as said above")


def libraries(name, spirv):
    """{"ios": (library, its IR), "macos": ...} of a shader's SPIR-V"""
    shader = Shader(struct.unpack("<%dI" % (len(spirv) // 4), spirv), name)
    out    = {}
    for target, triples, sdk, platform in TARGETS:
        code, printed = compile_module(
            shader.module(triples[shader.language()], sdk))
        out[target] = (metallib(
            [(name, 0 if shader.model == "vertex" else 1, shader.attributes(),
              code)], platform, shader.language()), printed)
    return out
