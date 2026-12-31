"""Assemble descriptor-free diagnostic fragments with one tag per location."""

import pathlib
import struct
import subprocess
import sys


def fragment(n, flat):
    inputs = " ".join(f"%in{i}" for i in range(n))
    yield "OpCapability Shader"
    yield "OpMemoryModel Logical GLSL450"
    yield f'OpEntryPoint Fragment %main "main" %color {inputs}'
    yield "OpExecutionMode %main OriginUpperLeft"
    yield "OpDecorate %color Location 0"
    for i in range(n):
        yield f"OpDecorate %in{i} Location {i}"
        if flat:
            yield f"OpDecorate %in{i} Flat"
    yield """%void = OpTypeVoid
%fn = OpTypeFunction %void
%bool = OpTypeBool
%f = OpTypeFloat 32
%v = OpTypeVector %f 4
%b = OpTypeVector %bool 4
%input = OpTypePointer Input %v
%output = OpTypePointer Output %v
%color = OpVariable %output Output
%start = OpConstantTrue %bool
%a = OpConstant %f 0
%scale = OpConstant %f 0.001953125
%d = OpConstant %f 1
%bad = OpConstantComposite %v %d %a %d %d"""
    for i in range(n):
        yield f"%in{i} = OpVariable %input Input"
        for j in range(4 * i, 4 * i + 4):
            yield f"%tag{j} = OpConstant %f {j}"
    yield "%main = OpFunction %void None %fn"
    yield "%block = OpLabel"
    prev = "%start"
    for i in range(n):
        yield f"%p{i} = OpLoad %v %in{i}"
        if i == 0:
            yield "%x = OpCompositeExtract %f %p0 0"
        tags = range(4 * i, 4 * i + 4)
        for j in tags:
            yield f"%v{j} = OpFAdd %f %x %tag{j}"
        values = " ".join(f"%v{j}" for j in tags)
        yield f"%want{i} = OpCompositeConstruct %v {values}"
        yield f"%eq{i} = OpFOrdEqual %b %p{i} %want{i}"
        yield f"%same{i} = OpAll %bool %eq{i}"
        yield f"%ok{i} = OpLogicalAnd %bool {prev} %same{i}"
        prev = f"%ok{i}"
    yield "%red = OpFMul %f %x %scale"
    yield "%good = OpCompositeConstruct %v %red %d %a %d"
    yield f"%result = OpSelect %v {prev} %good %bad"
    yield "OpStore %color %result"
    yield "OpReturn"
    yield "OpFunctionEnd"


root = pathlib.Path(sys.argv[1])
with (root / "fragments.inc").open("w") as out:
    for count in (2, 9, 10, 31):
        for kind in ("flat", "smooth"):
            name = f"{kind}{count}"
            path = root / f"{name}.frag"
            subprocess.run(["spirv-as", "--target-env", "vulkan1.2", "-o", path, "-"],
                           input="\n".join(fragment(count, kind == "flat")), text=True, check=True)
            print(f"static const uint32_t frag_{name}[] = {{", file=out)
            for (word,) in struct.iter_unpack("<I", path.read_bytes()):
                print(f"0x{word:08x}u,", file=out)
            print("};", file=out)
