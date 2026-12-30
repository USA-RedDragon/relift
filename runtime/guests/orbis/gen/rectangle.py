"""Rebuild the fixed rectangle stage and its two test shaders with glslang."""

import struct
import subprocess
import tempfile
from pathlib import Path


def compile_stage(source, output, dual=False):
    flags = ["-DDUAL=1"] if dual else []
    subprocess.run(["glslangValidator", "-V", "-Os", *flags, source, "-o", output], check=True)
    subprocess.run(["spirv-val", output], check=True)
    data = output.read_bytes()
    words = struct.unpack(f"<{len(data) // 4}I", data)
    name = "blend_frag" if source.stem == "blend" else "rect_" + source.suffix[1:]
    if source.stem == "tag":
        name = "tag_frag"
    if dual:
        source = source.with_stem("dual")
    if source.stem == "dual":
        name = "dual_" + source.suffix[1:]
    with Path(str(source) + ".inc").open("w", encoding="ascii", newline="\n") as stream:
        print("static const uint32_t " + name + "[] = {", file=stream)
        literals = [f"0x{w:08X}u" for w in words]
        if name == "rect_geom":
            inputs = set()
            locations = {}
            i = 5
            while i < len(words):
                size, opcode = divmod(words[i], 65536)
                if opcode == 59 and words[i + 3] == 1:
                    inputs.add(words[i + 2])
                if opcode == 71 and words[i + 2] == 30:
                    locations[words[i + 1]] = i + 3
                i += size
            index, = (locations[key] for key in inputs if key in locations)
            assert words[index] == 0
            literals[index] = "RECT_INPUT_LOCATION"
        for i in range(0, len(words), 8):
            print("    " + ", ".join(literals[i:i + 8]) + ",", file=stream)
        print("};", file=stream)


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory() as tmp:
        compile_stage(root / "rectangle.geom", Path(tmp) / "dual.spv", dual=True)
        for stage in ("rectangle.geom", "tests/rectangle.vert", "tests/rectangle.frag", "tests/blend.frag",
                      "tests/dual.vert", "tests/dual.frag", "tests/tag.frag"):
            compile_stage(root / stage, Path(tmp) / "stage.spv")
