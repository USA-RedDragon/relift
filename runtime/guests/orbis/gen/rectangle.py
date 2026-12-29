"""Rebuild the fixed rectangle stage and its two test shaders with glslang."""

import struct
import subprocess
import tempfile
from pathlib import Path


def compile_stage(source, output):
    subprocess.run(["glslangValidator", "-V", "-Os", source, "-o", output], check=True)
    subprocess.run(["spirv-val", output], check=True)
    data = output.read_bytes()
    words = struct.unpack(f"<{len(data) // 4}I", data)
    name = "blend_frag" if source.stem == "blend" else "rect_" + source.suffix[1:]
    with Path(str(source) + ".inc").open("w", encoding="ascii", newline="\n") as stream:
        print("static const uint32_t " + name + "[] = {", file=stream)
        for i in range(0, len(words), 8):
            print("    " + ", ".join(f"0x{w:08X}u" for w in words[i:i + 8]) + ",", file=stream)
        print("};", file=stream)


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory() as tmp:
        for stage in ("rectangle.geom", "tests/rectangle.vert", "tests/rectangle.frag", "tests/blend.frag"):
            compile_stage(root / stage, Path(tmp) / "stage.spv")
